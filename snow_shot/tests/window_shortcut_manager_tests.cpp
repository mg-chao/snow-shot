#include "snow_shot/presentation/windowcloseshortcut.h"
#include "snow_shot/presentation/cursormovementshortcuts.h"
#include "physical_key_test_support.h"
#include "shortcut_layout_test_support.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"

#include <QApplication>
#ifdef Q_OS_WIN
#include <QAbstractEventDispatcher>
#include <qt_windows.h>
#endif
#include <QDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QSpinBox>
#include <QPlainTextEdit>
#include <QTextBrowser>
#include <QTextEdit>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>

#include <cstdlib>
#include <iostream>
#include <utility>

namespace {
using snow_shot::presentation::WindowShortcutManager;
using snow_shot::shortcuts::resolveKeyEvent;
using snow_shot::shortcuts::resolveShortcut;

bool matches(const snow_shot::shortcuts::ShortcutBinding& binding, const QKeyEvent& event) {
    return resolveShortcut(binding).matches(resolveKeyEvent(event));
}

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void sharedShortcutDomainCanonicalizesIdentityAndDisplay() {
    namespace shortcut_domain = snow_shot::shortcuts;
    const std::pair<QString, QString> aliases[] = {
        {QStringLiteral(" control+c "), QStringLiteral("Ctrl+C")},
        {QStringLiteral("cTrL+c"), QStringLiteral("Ctrl+C")},
        {QStringLiteral("COMMAND+c"), QStringLiteral("Ctrl+C")},
        {QStringLiteral("cmd+c"), QStringLiteral("Ctrl+C")},
        {QStringLiteral("oPtIoN+a"), QStringLiteral("Alt+A")},
        {QStringLiteral("ALT+a"), QStringLiteral("Alt+A")},
        {QStringLiteral("sHiFt+a"), QStringLiteral("Shift+A")},
        {QStringLiteral("WINDOWS+a"), QStringLiteral("Meta+A")},
        {QStringLiteral("win+a"), QStringLiteral("Meta+A")},
        {QStringLiteral("SuPeR+a"), QStringLiteral("Meta+A")},
        {QStringLiteral("meta+a"), QStringLiteral("Meta+A")},
        {QStringLiteral("nUm+1"), QStringLiteral("Num+1")},
        {QStringLiteral("command+option+shift+a"), QStringLiteral("Ctrl+Alt+Shift+A")},
        {QStringLiteral("Ctrl++"), QStringLiteral("Ctrl++")},
        {QStringLiteral("Ctrl+Num+1"), QStringLiteral("Ctrl+Num+1")},
    };
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto& [input, expected] : aliases) {
            require(shortcut_domain::canonicalPortableText(input) == expected,
                    "modifier aliases must retain their meaning on first and repeated use");
        }
    }
    require(shortcut_domain::canonicalPortableText(QStringLiteral(" control+c ")) ==
                    QStringLiteral("Ctrl+C") &&
                shortcut_domain::canonicalPortableText(QStringLiteral("Command+C")) ==
                    QStringLiteral("Ctrl+C") &&
                shortcut_domain::canonicalPortableText(QStringLiteral("Ctrl++")) ==
                    QStringLiteral("Ctrl++") &&
                shortcut_domain::canonicalPortableText(QStringLiteral("Ctrl+K, Ctrl+C")).isEmpty(),
            "portable shortcuts must canonicalize to one stroke");
    require(shortcut_domain::canonicalPortableText(QStringLiteral("Shift")).isEmpty() &&
                shortcut_domain::canonicalPortableText(QStringLiteral("Shift"), true) ==
                    QStringLiteral("Shift"),
            "modifier-only Shift must remain an explicit per-scope policy");
    require(shortcut_domain::canonicalPortableText(QStringLiteral("Alt"), true).isEmpty() &&
                shortcut_domain::canonicalPortableText(QStringLiteral("Alt"), true, true) ==
                    QStringLiteral("Alt") &&
                shortcut_domain::effectiveIdentity(
                    shortcut_domain::bindingFromPortableText(QStringLiteral("Alt"), true, true),
                    shortcut_domain::ShortcutPolicy::Application)
                        .key == Qt::Key_Alt &&
                !shortcut_domain::formatShortcutDisplayText(
                     shortcut_domain::bindingFromPortableText(QStringLiteral("Alt"), true, true))
                     .isEmpty(),
            "modifier-only Alt must be accepted and displayed only under an explicit policy");
    require(
        shortcut_domain::canonicalPortableText(QStringLiteral("Ctrl")).isEmpty() &&
            !resolveShortcut(shortcut_domain::ShortcutBinding{QStringLiteral("Ctrl")}).valid() &&
            resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_Control)).valid(),
        "standalone Ctrl is a fixed command only");

#ifdef Q_OS_MACOS
    shortcut_domain::ShortcutBinding physical{QStringLiteral("Ctrl+A")};
    physical.physicalKeys.insert(shortcut_domain::ShortcutPlatform::MacOS, 8);
    const shortcut_domain::ShortcutBinding legacyC =
        shortcut_domain::bindingFromPortableText(QStringLiteral("Ctrl+C"));
    require(shortcut_domain::bindingsConflict(physical, legacyC,
                                              shortcut_domain::ShortcutPolicy::Native),
            "saved macOS physical metadata must override the portable character identity");
    require(shortcut_domain::ShortcutDisplayService::instance().modifierText(
                Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier) ==
                    QStringLiteral("⌃⌥⇧⌘") &&
                shortcut_domain::formatShortcutDisplayText(shortcut_domain::bindingFromPortableText(
                    QStringLiteral("Ctrl+F1"))) == QStringLiteral("⌘F1"),
            "macOS display must use native modifier glyphs and ordering");
    require(shortcut_domain::formatShortcutDisplayText(
                shortcut_domain::bindingFromPortableText(QStringLiteral("Num+1")))
                    .startsWith(QStringLiteral("Num")) &&
                shortcut_domain::formatShortcutDisplayText(
                    shortcut_domain::bindingFromPortableText(QStringLiteral("Num+1"))) !=
                    shortcut_domain::formatShortcutDisplayText(
                        shortcut_domain::bindingFromPortableText(QStringLiteral("1"))),
            "macOS display must preserve explicit keypad identity");

    bool valid = false;
    bool changed = false;
    const shortcut_domain::ShortcutBinding roundTripped = shortcut_domain::shortcutBindingFromJson(
        shortcut_domain::shortcutBindingToJson(physical), false, &valid, &changed);
    require(valid && !changed && roundTripped == physical,
            "structured shortcut JSON must preserve macOS physical metadata");
    const shortcut_domain::ShortcutBinding repaired = shortcut_domain::shortcutBindingFromJson(
        QJsonObject{{QStringLiteral("portable"), QStringLiteral("Ctrl+C")},
                    {QStringLiteral("physical_keys"), QJsonObject{{QStringLiteral("macos"), 128}}}},
        false, &valid, &changed);
    require(valid && changed && repaired.portableText == QStringLiteral("Ctrl+C") &&
                repaired.physicalKeys.isEmpty(),
            "invalid physical metadata must be dropped without losing its portable fallback");
#endif

    int refreshes = 0;
    auto& display = shortcut_domain::ShortcutDisplayService::instance();
    const QMetaObject::Connection connection =
        QObject::connect(&display, &shortcut_domain::ShortcutDisplayService::displayChanged,
                         &display, [&refreshes] { ++refreshes; });
    display.refresh();
    QObject::disconnect(connection);
    require(refreshes == 1, "a simulated layout change must publish exactly one refresh signal");
}

bool sendKey(QObject* receiver, QEvent::Type type, Qt::Key key,
             Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool autoRepeat = false) {
    PhysicalKeyEvent event(type, key, modifiers, QString(), autoRepeat);
    event.setAccepted(false);
    const bool filtered = QCoreApplication::sendEvent(receiver, &event);
    return filtered || event.isAccepted();
}

bool sendNativeKey(QObject* receiver, QEvent::Type type, Qt::Key logicalKey,
                   Qt::KeyboardModifiers modifiers, quint32 nativeVirtualKey,
                   bool autoRepeat = false) {
    PhysicalKeyEvent event(type, logicalKey, modifiers, nativeVirtualKey, nativeVirtualKey, 0,
                           QString(), autoRepeat);
    event.setAccepted(false);
    const bool filtered = QCoreApplication::sendEvent(receiver, &event);
    return filtered || event.isAccepted();
}

WindowShortcutManager::Binding binding(const QString& id, Qt::Key key, int priority,
                                       std::function<bool()> action) {
    WindowShortcutManager::Binding result;
    result.id = id;
    result.shortcuts = {resolveShortcut(QKeyCombination(Qt::NoModifier, key))};
    result.priority = priority;
    result.activate = [action = std::move(action)](const auto&) { return action(); };
    return result;
}

void applicationEnterIdentityAndDispatchAreUnified() {
    namespace domain = snow_shot::shortcuts;
    constexpr auto policy = domain::ShortcutPolicy::Application;
    for (const QString& prefix :
         {QString(), QStringLiteral("Ctrl+"), QStringLiteral("Alt+"), QStringLiteral("Shift+"),
          QStringLiteral("Meta+"), QStringLiteral("Ctrl+Alt+Shift+")}) {
        const domain::ShortcutBinding canonical{prefix + QStringLiteral("Enter")};
        const auto modifiers = domain::effectiveIdentity(canonical, policy).modifiers;
        for (const QString& alias : {QStringLiteral("Return"), QStringLiteral("Enter"),
                                     QStringLiteral("Num+Return"), QStringLiteral("Num+Enter")}) {
            const domain::ShortcutBinding legacy{prefix + alias};
            require(domain::canonicalBinding(legacy, false, false, policy) == canonical &&
                        domain::bindingsConflict(legacy, canonical, policy),
                    "application Enter aliases must canonicalize and conflict identically");
            for (const bool keypad : {false, true}) {
                const auto key = keypad ? Qt::Key_Enter : Qt::Key_Return;
                const auto eventModifiers =
                    modifiers | (keypad ? Qt::KeypadModifier : Qt::NoModifier);
                PhysicalKeyEvent press(QEvent::KeyPress, key, eventModifiers);
                PhysicalKeyEvent release(QEvent::KeyRelease, key, eventModifiers);
                const auto recorded = domain::recordApplicationShortcut(press);
                require(recorded.portableText == canonical.portableText &&
                            domain::bindingsConflict(recorded, canonical, policy) &&
                            matches(legacy, press) && domain::commandKey(press) == Qt::Key_Return &&
                            resolveShortcut(legacy).key == resolveKeyEvent(release).key &&
                            resolveKeyEvent(press).key == resolveShortcut(legacy).key,
                        "both physical Enter keys must record, match and release one identity");
            }
        }
    }
    const domain::ShortcutBinding enter{QStringLiteral("Enter")};
    for (const auto* alias : {"Return", "Enter", "Num+Return", "Num+Enter"}) {
        require(domain::formatShortcutDisplayText({QString::fromLatin1(alias)}, policy) ==
                    QStringLiteral("Enter"),
                "all application Enter spellings must use the Enter legend");
        const QString modifiedLabel = domain::formatShortcutDisplayText(
            {QStringLiteral("Ctrl+") + QString::fromLatin1(alias)}, policy);
#ifdef Q_OS_MACOS
        require(modifiedLabel == QStringLiteral("⌘Enter"),
                "macOS application Enter legends must retain native modifier glyphs");
#else
        require(modifiedLabel == QStringLiteral("Ctrl+Enter"),
                "application Enter legends must retain command modifiers");
#endif
    }
    PhysicalKeyEvent modified(QEvent::KeyPress, Qt::Key_Enter,
                              Qt::ControlModifier | Qt::KeypadModifier);
    require(!matches(enter, modified), "unifying Enter must not discard command modifiers");
    require(!domain::bindingsConflict({QStringLiteral("1")}, {QStringLiteral("Num+1")}, policy) &&
                !domain::bindingsConflict({QStringLiteral("Return")}, {QStringLiteral("Num+Enter")},
                                          domain::ShortcutPolicy::Native),
            "other keypad identities and native hotkey distinctions must remain intact");
    require(domain::canonicalPortableText(QStringLiteral("Num+Return")) ==
                QStringLiteral("Num+Return"),
            "native canonicalization must preserve the original Enter spelling and keypad flag");
#ifdef Q_OS_MACOS
    domain::ShortcutBinding savedKeypad{QStringLiteral("Num+Enter")};
    savedKeypad.physicalKeys.insert(domain::ShortcutPlatform::MacOS, 76);
    require(domain::canonicalBinding(savedKeypad, false, false, policy)
                    .physicalKeys.value(domain::ShortcutPlatform::MacOS) == 36,
            "saved macOS keypad Enter metadata must normalize to the shared physical identity");
    for (quint32 code : {36U, 76U}) {
        QKeyEvent native(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, 1, code, 0);
        require(matches(savedKeypad, native),
                "Enter must match both native codes even without a logical Qt key");
    }
    QKeyEvent synthetic(QEvent::KeyPress, Qt::Key_Enter, Qt::NoModifier);
    require(!matches(enter, synthetic),
            "macOS Enter commands must still require physical identity");
#endif

    for (const bool keypadBinding : {false, true}) {
        QWidget window;
        WindowShortcutManager manager;
        manager.addScopeWindow(&window);
        int presses = 0;
        int releases = 0;
        auto command = binding(QStringLiteral("enter"), Qt::Key_Return, 100, [&] {
            ++presses;
            return true;
        });
        command.shortcuts = {
            resolveShortcut(QKeyCombination(keypadBinding ? Qt::KeypadModifier : Qt::NoModifier,
                                            keypadBinding ? Qt::Key_Enter : Qt::Key_Return))};
        command.cancel = [] {};
        command.release = [&](const auto&) {
            ++releases;
            return true;
        };
        require(manager.addBinding(&window, std::move(command)) != 0,
                "Enter binding must register");
        for (const bool keypad : {false, true}) {
            const auto key = keypad ? Qt::Key_Enter : Qt::Key_Return;
            const auto modifiers = keypad ? Qt::KeypadModifier : Qt::NoModifier;
            require(sendKey(&window, QEvent::KeyPress, key, modifiers),
                    "either Enter key must activate an application binding");
            require(sendKey(&window, QEvent::KeyRelease, key, modifiers),
                    "either Enter key must release its active binding");
        }
        require(presses == 2 && releases == 2,
                "alternating Enter keys must activate and release exactly once per press");
    }
}

class LifetimeObservedWidget : public QWidget {
  public:
    using QWidget::QWidget;

    int destructionObserverCount() const {
        return receivers(SIGNAL(destroyed(QObject*)));
    }
};

void removedScopesReleaseTheirLifetimeObservers() {
    LifetimeObservedWidget window;
    QWidget child(&window);
    WindowShortcutManager manager;
    QObject unrelatedObserver;
    QObject::connect(&window, &QObject::destroyed, &unrelatedObserver, [] {});
    const int originalObservers = window.destructionObserverCount();
    for (int iteration = 0; iteration < 256; ++iteration) {
        manager.addScopeWindow(&child);
        require(window.destructionObserverCount() == originalObservers + 1,
                "an active scope must own exactly one destruction observer");
        manager.addScopeWindow(&window);
        require(window.destructionObserverCount() == originalObservers + 1,
                "adding the same root again must preserve one destruction observer");
        manager.removeScopeWindow(&child);
        require(window.destructionObserverCount() == originalObservers,
                "removing a reusable scope must release its destruction observer");
    }

    manager.addScopeWindow(&window);
    int activations = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("scope-reuse"), Qt::Key_K, 100,
                                                [&]() {
                                                    ++activations;
                                                    return true;
                                                })) != 0,
            "binding registration after repeated scope removal failed");
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_K) && activations == 1,
            "a reused scope must continue dispatching its shortcuts");
    sendKey(&child, QEvent::KeyRelease, Qt::Key_K);
    manager.removeScopeWindow(&window);
    sendKey(&child, QEvent::KeyPress, Qt::Key_K);
    require(activations == 1, "a removed scope must stop dispatching its shortcuts");
    sendKey(&child, QEvent::KeyRelease, Qt::Key_K);
}

void removedBindingsReleaseTheirLifetimeObservers() {
    LifetimeObservedWidget owner;
    WindowShortcutManager manager;
    QObject unrelatedObserver;
    int destroyed = 0;
    QObject::connect(&owner, &QObject::destroyed, &unrelatedObserver,
                     [&destroyed]() { ++destroyed; });
    const int originalObservers = owner.destructionObserverCount();
    for (int iteration = 0; iteration < 256; ++iteration) {
        const auto handle = manager.addBinding(
            &owner, binding(QStringLiteral("binding-reuse"), Qt::Key_K, 100, [] { return true; }));
        require(handle != 0 && owner.destructionObserverCount() == originalObservers + 1,
                "an active binding must own exactly one destruction observer");
        require(manager.removeBinding(handle), "registered binding removal failed");
        require(owner.destructionObserverCount() == originalObservers,
                "removing a binding must release only its own destruction observer");
        require(!manager.removeBinding(handle), "a removed binding must not remain registered");
    }

    auto destroyedOwner = std::make_unique<QObject>();
    const auto destroyedHandle =
        manager.addBinding(destroyedOwner.get(), binding(QStringLiteral("destroyed-owner"),
                                                         Qt::Key_K, 100, [] { return true; }));
    destroyedOwner.reset();
    require(!manager.removeBinding(destroyedHandle),
            "owner destruction must still unregister an active binding");
    require(destroyed == 0, "unregistering a binding must not destroy its owner");
}

void managerDestructionRetiresObserversBeforeItsState() {
    {
        auto manager = std::make_unique<WindowShortcutManager>();
        require(manager->addBinding(manager.get(), binding(QStringLiteral("self-owned"), Qt::Key_K,
                                                           100, [] { return true; })) != 0,
                "a manager may own its own shortcut binding");
        manager.reset();
    }

    auto window = std::make_unique<LifetimeObservedWidget>();
    auto owner = std::make_unique<QObject>();
    auto manager = std::make_unique<WindowShortcutManager>();
    manager->addScopeWindow(window.get());
    require(manager->addBinding(owner.get(), binding(QStringLiteral("external-owner"), Qt::Key_K,
                                                     100, [] { return true; })) != 0,
            "an external binding owner must be registered before manager destruction");
    QObject observer;
    int destructionCalls = 0;
    QObject::connect(manager.get(), &QObject::destroyed, &observer, [&] {
        ++destructionCalls;
        window.reset();
        owner.reset();
    });
    manager.reset();
    require(destructionCalls == 1 && !window && !owner,
            "manager destruction observers may destroy registered scopes and owners safely");
}

void localCommandsResolveOwnershipBeforeAvailability() {
    using Context = snow_shot::shortcuts::LocalShortcutContext;
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    auto context = Context::ScreenshotMoving;
    manager.setLocalShortcutContext(&window, [&] { return context; });
    int prints = 0;
    int arrows = 0;
    bool enabled = true;
    bool accepted = true;
    auto print = binding(QStringLiteral("print"), Qt::Key_F6, 500, [&] {
        ++prints;
        return true;
    });
    const auto* printAction = snow_shot::shortcuts::localShortcut(u"screenshot_shortcuts/print");
    print.autoRepeat = true;
    auto arrow = binding(QStringLiteral("arrow"), Qt::Key_F6, 1, [&] {
        ++arrows;
        return accepted;
    });
    const auto* arrowAction = snow_shot::shortcuts::localShortcut(u"drawing_shortcuts/arrow");
    arrow.canActivate = [&](const auto&) { return enabled; };
    require(
        !manager.addLocalBinding(&window, snow_shot::shortcuts::localShortcut(u"unknown"), print),
        "an unknown local action cannot bypass ownership as a window command");
    const auto printHandle = manager.addLocalBinding(&window, printAction, std::move(print));
    require(printHandle && manager.addLocalBinding(&window, arrowAction, std::move(arrow)),
            "register two commands with different owning contexts");
    const auto press = [&] { sendKey(&window, QEvent::KeyPress, Qt::Key_F6); };
    const auto release = [&] { sendKey(&window, QEvent::KeyRelease, Qt::Key_F6); };
    press();
    release();
    require(prints == 1 && arrows == 0, "Move mode gives the shortcut to Print");
    context = Context::ScreenshotEditing;
    enabled = false;
    press();
    release();
    require(prints == 1 && arrows == 0, "a disabled annotation still reserves its shortcut");
    enabled = true;
    accepted = false;
    press();
    release();
    require(prints == 1 && arrows == 1, "a declined annotation must not print");
    accepted = true;
    press();
    context = Context::ScreenshotMoving;
    sendKey(&window, QEvent::KeyPress, Qt::Key_F6, Qt::NoModifier, true);
    release();
    require(prints == 1 && arrows == 2, "a held key cannot change commands across contexts");
    press();
    release();
    require(prints == 2 && arrows == 2, "the next press follows the current context");

    require(manager.removeBinding(printHandle), "release the Print shortcut");
    window.show();
    context = Context::PinnedView;
    int closes = 0;
    auto close = binding(QStringLiteral("close"), Qt::Key_F6, 1, [&] {
        ++closes;
        return true;
    });
    const auto* closeAction =
        snow_shot::shortcuts::localShortcut(u"pin_to_screen_shortcuts/close_window");
    close.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    require(manager.addLocalBinding(&window, closeAction, std::move(close)),
            "register the release command");
    press();
    context = Context::PinnedEditing;
    release();
    require(closes == 0 && arrows == 2,
            "a pending release cannot close a pin or select a tool after entering edit mode");
    context = Context::PinnedView;
    press();
    release();
    require(closes == 1, "a fresh press and release in the same view must close the pin");
}

void priorityAndFallthroughAreDeterministic() {
    QWidget window;
    QWidget child(&window);
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int highCount = 0;
    int lowCount = 0;
    bool highEnabled = true;
    bool highHandles = true;
    auto high = binding(QStringLiteral("high"), Qt::Key_K, 200, [&]() {
        ++highCount;
        return highHandles;
    });
    high.canActivate = [&highEnabled](const auto&) { return highEnabled; };
    require(manager.addBinding(&window, std::move(high)) != 0,
            "high-priority binding registration failed");
    require(manager.addBinding(&window, binding(QStringLiteral("low"), Qt::Key_K, 100,
                                                [&]() {
                                                    ++lowCount;
                                                    return true;
                                                })) != 0,
            "low-priority binding registration failed");

    require(sendKey(&child, QEvent::ShortcutOverride, Qt::Key_K),
            "eligible shortcut must accept ShortcutOverride");
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_K) && highCount == 1 && lowCount == 0,
            "highest-priority eligible shortcut must win");

    highEnabled = false;
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_K) && highCount == 1 && lowCount == 1,
            "disabled high-priority shortcut must fall through");

    highEnabled = true;
    highHandles = false;
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_K) && highCount == 2 && lowCount == 2,
            "declining high-priority action must fall through");

    int firstEqualCount = 0;
    int secondEqualCount = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("equal-first"), Qt::Key_J, 150,
                                                [&]() {
                                                    ++firstEqualCount;
                                                    return false;
                                                })) != 0 &&
                manager.addBinding(&window, binding(QStringLiteral("equal-second"), Qt::Key_J, 150,
                                                    [&]() {
                                                        ++secondEqualCount;
                                                        return true;
                                                    })) != 0,
            "equal-priority binding registration failed");
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_J) && firstEqualCount == 1 &&
                secondEqualCount == 1,
            "equal-priority shortcuts must dispatch in registration order");
}

void heldActionsCancelInDispatchOrder() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    QList<Qt::Key> cancelled;
    const auto hold = [&](Qt::Key key, int priority) {
        auto item = binding(QStringLiteral("hold"), key, priority, [] { return true; });
        item.cancel = [&, key] { cancelled.append(key); };
        item.release = [](const auto&) { return true; };
        require(manager.addBinding(&window, std::move(item)) &&
                    sendKey(&window, QEvent::KeyPress, key),
                "arm a hold before rebuilding the binding index");
    };
    hold(Qt::Key_J, 100);
    hold(Qt::Key_L, 200);
    hold(Qt::Key_K, 200);
    const auto suspension = manager.suspendInput();
    require(cancelled == QList<Qt::Key>{Qt::Key_L, Qt::Key_K, Qt::Key_J},
            "cancellation follows priority and registration order after index rebuilds");
    manager.resumeInput(suspension);
    for (const auto key : cancelled)
        sendKey(&window, QEvent::KeyRelease, key);
}

void shiftedTabMatchesBacktabEvents() {
    const auto binding =
        snow_shot::shortcuts::bindingFromPortableText(QStringLiteral("Alt+Shift+Tab"));
    PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_Backtab, Qt::AltModifier | Qt::ShiftModifier);
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Backtab,
                             Qt::AltModifier | Qt::ShiftModifier);
    PhysicalKeyEvent plainTab(QEvent::KeyPress, Qt::Key_Tab, Qt::AltModifier);
    require(matches(binding, press) && resolveShortcut(binding).key == resolveKeyEvent(release).key,
            "Shift+Tab bindings must recognize Qt Backtab press and release events");
    require(!matches(binding, plainTab), "an unshifted Tab must not match a Shift+Tab binding");
}

void scopeRepeatUpdatesAndLifetimeAreEnforced() {
    QWidget scopedWindow;
    QWidget scopedChild(&scopedWindow);
    QWidget otherWindow;
    WindowShortcutManager manager;
    manager.addScopeWindow(&scopedWindow);

    auto* owner = new QObject(&manager);
    int count = 0;
    auto repeatBinding = binding(QStringLiteral("repeat"), Qt::Key_R, 100, [&]() {
        ++count;
        return true;
    });
    const auto handle = manager.addBinding(owner, std::move(repeatBinding));
    require(handle != 0, "repeat binding registration failed");
    sendKey(&otherWindow, QEvent::KeyPress, Qt::Key_R);
    require(count == 0, "shortcut must not escape its window scope");
    sendKey(&scopedChild, QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, true);
    require(count == 0, "auto-repeat must be disabled by default");

    auto enabledRepeatBinding = binding(QStringLiteral("enabled-repeat"), Qt::Key_U, 100, [&]() {
        ++count;
        return true;
    });
    enabledRepeatBinding.autoRepeat = true;
    require(manager.addBinding(owner, std::move(enabledRepeatBinding)) != 0,
            "enabled auto-repeat binding registration failed");
    require(sendKey(&scopedChild, QEvent::KeyPress, Qt::Key_U, Qt::NoModifier, true) && count == 1,
            "binding with auto-repeat enabled must handle repeated key presses");

    require(manager.setShortcuts(handle, {QStringLiteral("T")}), "binding update failed");
    sendKey(&scopedChild, QEvent::KeyPress, Qt::Key_R);
    require(count == 1, "replaced shortcut must stop matching its old key");
    require(sendKey(&scopedChild, QEvent::KeyPress, Qt::Key_T) && count == 2,
            "updated shortcut must match immediately");

    delete owner;
    sendKey(&scopedChild, QEvent::KeyPress, Qt::Key_T);
    require(count == 2, "destroying an owner must unregister its shortcuts");
}

void bindingsCanExplicitlyHandleTransientToolWindows() {
    QWidget scopedWindow;
    QWidget transientToolWindow;
    WindowShortcutManager manager;
    manager.addScopeWindow(&scopedWindow);

    int scopedCount = 0;
    require(manager.addBinding(&scopedWindow, binding(QStringLiteral("scoped"), Qt::Key_K, 200,
                                                      [&scopedCount]() {
                                                          ++scopedCount;
                                                          return true;
                                                      })) != 0,
            "ordinary scoped binding registration failed");

    bool modalInteractionActive = false;
    int modalCount = 0;
    auto modal = binding(QStringLiteral("modal"), Qt::Key_K, 100, [&modalCount]() {
        ++modalCount;
        return true;
    });
    modal.canActivateOutsideScope = [&modalInteractionActive](const auto&) {
        return modalInteractionActive;
    };
    require(manager.addBinding(&scopedWindow, std::move(modal)) != 0,
            "modal binding registration failed");

    sendKey(&transientToolWindow, QEvent::KeyPress, Qt::Key_K);
    require(scopedCount == 0 && modalCount == 0,
            "inactive modal binding escaped normal shortcut scope");

    modalInteractionActive = true;
    require(sendKey(&transientToolWindow, QEvent::ShortcutOverride, Qt::Key_K) &&
                sendKey(&transientToolWindow, QEvent::KeyPress, Qt::Key_K) && scopedCount == 0 &&
                modalCount == 1,
            "active modal binding did not handle its transient tool window");

    require(sendKey(&scopedWindow, QEvent::KeyPress, Qt::Key_K) && scopedCount == 1 &&
                modalCount == 1,
            "out-of-scope eligibility changed normal priority dispatch");
}

void textGuardsLeaveInputUntouched() {
    QWidget window;
    QLineEdit editor(&window);
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int count = 0;
    auto guarded = binding(QStringLiteral("guarded"), Qt::Key_A, 100, [&]() {
        ++count;
        return true;
    });
    guarded.canActivate = [](const WindowShortcutManager::ActivationContext& context) {
        return qobject_cast<QLineEdit*>(context.focusWidget) == nullptr;
    };
    require(manager.addBinding(&window, std::move(guarded)) != 0,
            "guarded binding registration failed");

    window.show();
    editor.setFocus();
    QCoreApplication::processEvents();
    sendKey(&editor, QEvent::ShortcutOverride, Qt::Key_A);
    sendKey(&editor, QEvent::KeyPress, Qt::Key_A);
    require(count == 0, "text guard must prevent shortcut activation");
}

void readOnlyTextSurfacesRemainCommandRoutable() {
    QWidget window;
    QSpinBox numericInput(&window);
    require(WindowShortcutManager::focusAcceptsTextInput(&numericInput),
            "a numeric editor owning focus must suppress window shortcuts");
    numericInput.setReadOnly(true);
    require(!WindowShortcutManager::focusAcceptsTextInput(&numericInput),
            "a read-only numeric editor must remain command-routable");
    QLineEdit lineEdit(&window);
    QTextEdit textEdit(&window);
    QWidget textEditChild(&textEdit);
    QPlainTextEdit plainTextEdit(&window);
    QTextBrowser browser(&window);
    QWidget browserChild(&browser);

    require(WindowShortcutManager::focusAcceptsTextInput(&lineEdit),
            "an editable line edit must suppress window shortcuts");
    lineEdit.setReadOnly(true);
    require(!WindowShortcutManager::focusAcceptsTextInput(&lineEdit),
            "a read-only line edit must remain eligible for window shortcuts");

    require(WindowShortcutManager::focusAcceptsTextInput(&textEdit),
            "an editable text edit must suppress window shortcuts");
    require(WindowShortcutManager::focusAcceptsTextInput(&textEditChild),
            "a child inside an editable text edit must suppress window shortcuts");
    textEdit.setReadOnly(true);
    require(!WindowShortcutManager::focusAcceptsTextInput(&textEdit),
            "a read-only text edit must remain eligible for window shortcuts");
    require(!WindowShortcutManager::focusAcceptsTextInput(&textEditChild),
            "a child inside a read-only text edit must remain command-routable");

    require(WindowShortcutManager::focusAcceptsTextInput(&plainTextEdit),
            "an editable plain text edit must suppress window shortcuts");
    plainTextEdit.setReadOnly(true);
    require(!WindowShortcutManager::focusAcceptsTextInput(&plainTextEdit),
            "a read-only plain text edit must remain eligible for window shortcuts");

    require(!WindowShortcutManager::focusAcceptsTextInput(&browser),
            "a read-only text browser must remain eligible for window shortcuts");
    require(!WindowShortcutManager::focusAcceptsTextInput(&browserChild),
            "focus inside a read-only result surface must remain command-routable");
}

void textEditorAllowsOnlyNonEditingShortcuts() {
    const auto allows = [](Qt::Key key, Qt::KeyboardModifiers modifiers, const QString& text = {}) {
        return WindowShortcutManager::shortcutPreservesTextEditing(
            PhysicalKeyEvent(QEvent::KeyPress, key, modifiers, text));
    };
    require(allows(Qt::Key_F8, Qt::NoModifier) &&
                allows(Qt::Key_Y, Qt::ControlModifier | Qt::ShiftModifier),
            "function keys and unused modifier chords may invoke editor commands");
    require(!allows(Qt::Key_D, Qt::ShiftModifier, QStringLiteral("D")) &&
                !allows(Qt::Key_Q, Qt::ControlModifier | Qt::AltModifier, QStringLiteral("@")) &&
                !allows(Qt::Key_Left, Qt::ControlModifier),
            "typing, including AltGr, and navigation stay with the editor");
    for (const auto standard : {QKeySequence::Cut, QKeySequence::Copy, QKeySequence::Paste,
                                QKeySequence::SelectAll, QKeySequence::Undo, QKeySequence::Redo}) {
        for (const auto& sequence : QKeySequence::keyBindings(standard)) {
            if (sequence.count() == 1) {
                const auto key = sequence[0];
                require(!allows(key.key(), key.keyboardModifiers()),
                        "standard commands stay with the editor");
            }
        }
    }
}

void dispatchSurvivesBindingRemovalFromCallbacks() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int lowCount = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("removal-low"), Qt::Key_X, 100,
                                                [&]() {
                                                    ++lowCount;
                                                    return true;
                                                })) != 0,
            "low-priority removal binding registration failed");

    QObject* transientOwner = new QObject;
    require(manager.addBinding(transientOwner,
                               binding(QStringLiteral("removal-high"), Qt::Key_X, 200,
                                       [&transientOwner]() {
                                           QObject* owner = std::exchange(transientOwner, nullptr);
                                           delete owner;
                                           return false;
                                       })) != 0,
            "self-removing binding registration failed");

    require(sendKey(&window, QEvent::KeyPress, Qt::Key_X) && lowCount == 1 &&
                transientOwner == nullptr,
            "removing a binding from its callback must safely fall through");
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_X) && lowCount == 2,
            "removed binding must stay unregistered on later dispatches");
}

void shortcutEligibilityCanDestroyTheManager() {
    for (const auto type : {QEvent::ShortcutOverride, QEvent::KeyPress}) {
        QWidget window;
        auto manager = std::make_unique<WindowShortcutManager>();
        manager->addScopeWindow(&window);
        auto item = binding(QStringLiteral("self-closing"), Qt::Key_X, 100, [] {
            require(false, "a destroyed manager must not dispatch the command");
            return true;
        });
        item.canActivate = [&](const auto& context) {
            if (context.event->type() == type)
                manager.reset();
            return true;
        };
        require(manager->addBinding(&window, std::move(item)) != 0,
                "register self-closing command");
        sendKey(&window, type, Qt::Key_X);
        require(!manager, "eligibility may close a window during override or press");
    }
}

void canvasFocusAdoptsOnlyConfiguredHeldKeys() {
    QWidget window;
    QWidget outside;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int presses = 0;
    int releases = 0;
    int cancellations = 0;
    auto hold = binding(QStringLiteral("external-move"), Qt::Key_K, 100, [&] {
        ++presses;
        return true;
    });
    hold.shortcuts = {resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_K))};
    hold.allowedAdditionalModifiers = Qt::AltModifier;
    hold.cancel = [&] { ++cancellations; };
    hold.release = [&](const auto&) {
        ++releases;
        return true;
    };
    const auto handle = manager.addBinding(&window, std::move(hold));
    const auto down = [](auto key) {
        return key == resolveShortcut(QKeyCombination(Qt::Key_K)).key;
    };
    manager.reconcileHeldBinding(handle, &outside, Qt::ControlModifier, Qt::NoModifier, down);
    manager.reconcileHeldBinding(handle, &window, Qt::NoModifier, Qt::NoModifier, down);
    manager.reconcileHeldBinding(handle, &window, Qt::ControlModifier, Qt::NoModifier,
                                 [](const auto&) { return false; });
    require(!presses, "focus reconciliation must respect scope, chord and physical state");
    const auto chord = Qt::ControlModifier | Qt::AltModifier;
    manager.reconcileHeldBinding(handle, &window, chord, Qt::NoModifier, down);
    manager.reconcileHeldBinding(handle, &window, chord, Qt::NoModifier, down);
    sendKey(&window, QEvent::KeyPress, Qt::Key_K, chord);
    require(presses == 1 && sendKey(&outside, QEvent::KeyRelease, Qt::Key_K) && releases == 1,
            "an adopted hold must ignore duplicate presses and release by trigger key");
    manager.reconcileHeldBinding(handle, &window, chord, Qt::NoModifier, down);
    auto suspension = manager.suspendInput();
    manager.reconcileHeldBinding(handle, &window, chord, Qt::NoModifier, down);
    require(presses == 2 && cancellations == 1,
            "interrupted holds must cancel and respect suspension");
    manager.resumeInput(suspension);
    auto ratio = binding(QStringLiteral("external-ratio"), Qt::Key_Shift, 100, [&] {
        ++presses;
        return true;
    });
    ratio.shortcuts = {resolveShortcut(QKeyCombination(Qt::ShiftModifier, Qt::Key_Shift))};
    ratio.cancel = [] {};
    ratio.release = [&](const auto&) {
        ++releases;
        return true;
    };
    const auto shift = manager.addBinding(&window, std::move(ratio));
    manager.reconcileHeldBinding(shift, &window, Qt::ShiftModifier, Qt::ShiftModifier);
    require(presses == 2,
            "the original Shift mouse chord must not implicitly constrain a selection");
    manager.reconcileHeldBinding(shift, &window, Qt::ShiftModifier, Qt::NoModifier);
    require(presses == 3 && sendKey(&window, QEvent::KeyRelease, Qt::Key_Shift) && releases == 2,
            "a separately held Shift must constrain until its physical release");
}

void adoptedKeypadHoldReleasesOnlyAtItsPosition() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int presses = 0;
    int releases = 0;
    auto hold = binding(QStringLiteral("keypad-hold"), Qt::Key_8, 100, [&] {
        ++presses;
        return true;
    });
    const auto keypad = resolveShortcut(QKeyCombination(Qt::KeypadModifier, Qt::Key_8));
    hold.shortcuts = {keypad};
    hold.cancel = [] {};
    hold.release = [&](const auto&) {
        ++releases;
        return true;
    };
    const auto handle = manager.addBinding(&window, std::move(hold));
    const auto reconcile = [&](auto heldKey) {
        manager.reconcileHeldBinding(handle, &window, Qt::NoModifier, Qt::NoModifier,
                                     [heldKey](auto key) { return key == heldKey; });
    };
    reconcile(resolveShortcut(QKeyCombination(Qt::Key_Up)).key);
    require(presses == 0, "Up cannot activate a keypad 8 hold at focus handoff");
    reconcile(keypad.key);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Up);
    require(presses == 1 && releases == 0, "Up cannot end an adopted keypad 8 hold");
    require(sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_Up, Qt::KeypadModifier,
                          static_cast<quint32>(keypad.key)) &&
                releases == 1,
            "the original position ends the hold even if Num Lock changed");
}

void heldBindingsReleaseByTriggerKey() {
    QWidget window;
    QWidget otherWindow;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int activationCount = 0;
    int releaseCount = 0;
    WindowShortcutManager::Binding held;
    held.id = QStringLiteral("held-chord");
    held.shortcuts = {
        resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_Space)),
    };
    held.activate = [&activationCount](const auto&) {
        ++activationCount;
        return true;
    };
    held.cancel = [] {};
    held.release = [&releaseCount](const auto&) {
        ++releaseCount;
        return true;
    };
    require(manager.addBinding(&window, std::move(held)) != 0, "held chord registration failed");

    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier) &&
                activationCount == 1,
            "modified held shortcut did not activate");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Space, Qt::ControlModifier, true);
    require(releaseCount == 0, "an auto-repeat release must not end a physically held shortcut");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
    require(releaseCount == 0,
            "releasing a chord modifier must not impersonate the physical trigger release");
    require(sendKey(&otherWindow, QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier) &&
                releaseCount == 1,
            "held shortcut did not release after modifier order and focus changed");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    require(releaseCount == 1, "a repeated key release invoked the held callback twice");

    int declinedReleaseCount = 0;
    auto declined =
        binding(QStringLiteral("declined-held"), Qt::Key_D, 100, []() { return false; });
    declined.cancel = [] {};
    declined.release = [&declinedReleaseCount](const auto&) {
        ++declinedReleaseCount;
        return true;
    };
    require(manager.addBinding(&window, std::move(declined)) != 0,
            "declined held binding registration failed");
    sendKey(&window, QEvent::KeyPress, Qt::Key_D);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_D);
    require(declinedReleaseCount == 0,
            "a binding that declined activation must not receive a release");

    int destroyedReleaseCount = 0;
    auto* owner = new QObject;
    auto destroyed =
        binding(QStringLiteral("destroyed-held"), Qt::Key_L, 100, []() { return true; });
    destroyed.cancel = [] {};
    destroyed.release = [&destroyedReleaseCount](const auto&) {
        ++destroyedReleaseCount;
        return true;
    };
    require(manager.addBinding(owner, std::move(destroyed)) != 0,
            "temporary held binding registration failed");
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_L),
            "temporary held binding did not activate");
    delete owner;
    sendKey(&window, QEvent::KeyRelease, Qt::Key_L);
    require(destroyedReleaseCount == 0,
            "destroying a held binding owner must discard its pending release");
}

void heldModifierParsingAndAdditionalModifiersAreScoped() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int shiftPressCount = 0;
    int shiftReleaseCount = 0;
    WindowShortcutManager::Binding shiftBinding;
    shiftBinding.id = QStringLiteral("bare-shift");
    shiftBinding.shortcuts = snow_shot::shortcuts::resolveShortcuts(
        snow_shot::shortcuts::bindingsFromPortableText({QStringLiteral("Shift")}, true));
    shiftBinding.activate = [&shiftPressCount](const auto&) {
        ++shiftPressCount;
        return true;
    };
    shiftBinding.cancel = [] {};
    shiftBinding.release = [&shiftReleaseCount](const auto&) {
        ++shiftReleaseCount;
        return true;
    };
    require(manager.addBinding(&window, std::move(shiftBinding)) != 0,
            "bare Shift binding registration failed");
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Shift, Qt::NoModifier) &&
                shiftPressCount == 1,
            "bare Shift key press was not dispatched when Qt omitted its modifier state");
    require(sendKey(&window, QEvent::KeyRelease, Qt::Key_Shift, Qt::NoModifier) &&
                shiftReleaseCount == 1,
            "bare Shift key release was not dispatched after Qt cleared its modifier flag");

    int moveCount = 0;
    auto move = binding(QStringLiteral("shift-compatible-space"), Qt::Key_Space, 100, [&]() {
        ++moveCount;
        return true;
    });
    move.allowedAdditionalModifiers = Qt::ShiftModifier;
    require(manager.addBinding(&window, std::move(move)) != 0,
            "Shift-compatible Space binding registration failed");
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ShiftModifier) && moveCount == 1,
            "Shift followed by Space did not activate the contextual held shortcut");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier);
    require(moveCount == 1, "a contextual binding accepted an undeclared additional modifier");

    int exactCount = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("exact-key"), Qt::Key_K, 100,
                                                [&]() {
                                                    ++exactCount;
                                                    return true;
                                                })) != 0,
            "exact binding registration failed");
    sendKey(&window, QEvent::KeyPress, Qt::Key_K, Qt::ShiftModifier);
    require(exactCount == 0, "ordinary bare shortcuts must retain exact modifier matching");
}

void windowCloseShortcutStaysWithinItsOwnSurface() {
#ifdef Q_OS_MACOS
    QWidget window;
    QLineEdit editor(&window);
    int closes = 0;
    snow_shot::presentation::installWindowCloseShortcut(&window, [&] { ++closes; });
    window.show();
    QDialog dialog(&window);
    QLineEdit dialogEditor(&dialog);
    dialog.setWindowModality(Qt::WindowModal);
    dialog.show();
    QApplication::processEvents();
    const auto pressClose = [](QWidget* receiver) {
        sendNativeKey(receiver, QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, 13);
        sendNativeKey(receiver, QEvent::KeyRelease, Qt::Key_Q, Qt::ControlModifier, 13);
    };
    pressClose(&dialogEditor);
    require(closes == 0, "Cmd+W in an owned modal must not close its parent window");
    dialog.hide();
    QWidget tool(&window, Qt::Tool);
    tool.show();
    QApplication::processEvents();
    pressClose(&tool);
    require(closes == 0, "owned tool windows must not inherit their parent's close shortcut");
    tool.hide();
    pressClose(&editor);
    require(closes == 1, "ordinary child widgets must retain the window's close shortcut");

    // Register the parent last so filter ordering cannot hide an overly broad scope.
    QWidget secondWindow;
    QDialog secondDialog(&secondWindow);
    QLineEdit secondEditor(&secondDialog);
    int dialogCloses = 0;
    snow_shot::presentation::installWindowCloseShortcut(&secondDialog, [&] { ++dialogCloses; });
    snow_shot::presentation::installWindowCloseShortcut(&secondWindow, [&] { ++closes; });
    secondWindow.show();
    secondDialog.setModal(true);
    secondDialog.show();
    QApplication::processEvents();
    pressClose(&secondEditor);
    require(dialogCloses == 1 && closes == 1,
            "a modal's own close shortcut must win independently of filter installation order");
#endif
}

void fallbackRespectsContextualModifiers() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int closes = 0;
    int attempts = 0;
    bool dragging = false;
    auto close = binding(QStringLiteral("close"), Qt::Key_W, 200, [&] {
        ++closes;
        return true;
    });
    close.shortcuts = {resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_W))};
    close.onlyIfUnbound = true;
    require(manager.addBinding(&window, std::move(close)), "register the higher-priority fallback");
    auto move = binding(QStringLiteral("move"), Qt::Key_W, 100, [&] {
        ++attempts;
        return false;
    });
    move.allowedAdditionalModifiers = Qt::ControlModifier;
    move.canActivate = [&](const auto&) { return dragging; };
    const auto handle = manager.addBinding(&window, std::move(move));
    const auto press = [&] {
        sendKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_W);
    };
    press();
    require(closes == 1 && attempts == 0, "an inactive drag cannot reserve an extra modifier");
    dragging = true;
    press();
    require(closes == 1 && attempts == 1, "a declined drag command cannot fall through to Close");
    dragging = false;
    require(manager.setShortcuts(handle, {QStringLiteral("W"), QStringLiteral("Ctrl+W")}),
            "the same control can also bind the modified chord explicitly");
    press();
    require(closes == 1 && attempts == 1, "an exact alias reserves the chord even when disabled");
}

void standardCloseYieldsToLocalBindings() {
#ifdef Q_OS_MACOS
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int closes = 0;
    int attempts = 0;
    snow_shot::presentation::addWindowCloseShortcut(manager, &window, [&] { ++closes; });
    WindowShortcutManager::Binding local;
    local.id = QStringLiteral("local");
    local.activate = [&](const auto&) {
        ++attempts;
        return false;
    };
    const auto handle = manager.addBinding(&window, std::move(local));
    const auto commandW = [&] {
        // The physical W key can produce a different character on another layout.
        sendNativeKey(&window, QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, 13);
        sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_Q, Qt::NoModifier, 13);
    };
    require(manager.setShortcuts(handle, {QStringLiteral("Ctrl+W")}), "bind Command+W locally");
    commandW();
    require(attempts == 1 && closes == 0, "a declined local action must not close the window");
    require(manager.removeBinding(handle), "remove the local Command+W binding");
    commandW();
    require(attempts == 1 && closes == 1, "removing the local action restores Command+W");
#endif
}

#ifdef Q_OS_WIN
void windowsRepeatFollowsThePhysicalPress() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    window.show();
    window.activateWindow();
    QApplication::processEvents();
    int commands = 0;
    int repeats = 0;
    auto command = binding(QStringLiteral("command"), Qt::Key_Z, 10, [&] {
        ++commands;
        return true;
    });
    auto repeating = binding(QStringLiteral("repeat"), Qt::Key_W, 10, [&] {
        ++repeats;
        return true;
    });
    repeating.autoRepeat = true;
    require(manager.addBinding(&window, std::move(command)) &&
                manager.addBinding(&window, std::move(repeating)),
            "register physical Z and W");

    constexpr quint32 z = 0x2c;
    constexpr quint32 w = 0x11;
    // Windows can deliver a batch of messages in a single clock tick, before Qt
    // translates any of them. Simulate the dispatcher without changing the host layout.
    const auto native = [](UINT type, quint32 scan, Qt::Key key, bool wasDown) {
        MSG message{};
        message.message = type;
        message.wParam = key;
        message.time = 42;
        message.lParam = MAKELPARAM(1, scan | (wasDown ? KF_REPEAT : 0));
        qintptr result = 0;
        QAbstractEventDispatcher::instance()->filterNativeEvent(
            QByteArrayLiteral("windows_generic_MSG"), &message, &result);
    };
    const auto deliver = [&](QEvent::Type type, quint32 scan, Qt::Key key, bool qtRepeat) {
        QKeyEvent event(type, key, Qt::NoModifier, scan, key, 0, {}, qtRepeat);
        event.setTimestamp(42);
        event.ignore();
        QCoreApplication::sendEvent(window.windowHandle(), &event);
        return event.isAccepted();
    };
    native(WM_KEYDOWN, z, Qt::Key_Z, false);
    native(WM_KEYDOWN, z, Qt::Key_W, true);
    native(WM_KEYUP, z, Qt::Key_W, true);
    deliver(QEvent::KeyPress, z, Qt::Key_Z, false);
    require(!deliver(QEvent::ShortcutOverride, z, Qt::Key_W, false),
            "a changed virtual key must not reserve another one-shot press");
    deliver(QEvent::KeyPress, z, Qt::Key_W, false);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, false);
    require(commands == 1, "a layout switch during a hold must not repeat a one-shot command");

    native(WM_SYSKEYDOWN, w, Qt::Key_W, false);
    native(WM_SYSKEYDOWN, w, Qt::Key_Z, true);
    native(WM_SYSKEYUP, w, Qt::Key_Z, true);
    deliver(QEvent::KeyPress, w, Qt::Key_W, false);
    deliver(QEvent::KeyPress, w, Qt::Key_Z, false);
    require(repeats == 2, "a repeat-enabled binding must keep receiving physical repeats");

    // Qt drops the release or leaves the old W virtual key marked down. It then sends
    // a synthetic release and a repeat for a fresh W press at physical Z.
    native(WM_KEYDOWN, z, Qt::Key_W, false);
    native(WM_KEYDOWN, z, Qt::Key_W, true);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, true);
    require(deliver(QEvent::ShortcutOverride, z, Qt::Key_W, true),
            "a fresh physical press must reserve its shortcut despite a stale Qt repeat");
    deliver(QEvent::KeyPress, z, Qt::Key_W, true);
    deliver(QEvent::KeyPress, z, Qt::Key_W, true);
    require(commands == 2, "only the first physical press after the switch must activate");
    native(WM_KEYUP, z, Qt::Key_W, true);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, false);

    // Synchronously forwarded window messages have no dispatcher record.
    deliver(QEvent::KeyPress, z, Qt::Key_Z, false);
    deliver(QEvent::KeyPress, z, Qt::Key_W, false);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, false);
    require(commands == 3, "forwarded commands must suppress repeats with a new virtual key");
    deliver(QEvent::KeyPress, w, Qt::Key_W, false);
    deliver(QEvent::KeyRelease, w, Qt::Key_Z, false);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, true);
    deliver(QEvent::KeyPress, z, Qt::Key_W, true);
    deliver(QEvent::KeyPress, z, Qt::Key_W, true);
    deliver(QEvent::KeyRelease, z, Qt::Key_W, false);
    require(commands == 4, "a virtual key reused at a new position must activate once");
}
#endif

void physicalShortcutsIgnoreLayoutCharacters() {
    namespace domain = snow_shot::shortcuts;
    constexpr auto policy = domain::ShortcutPolicy::Application;
#ifdef Q_OS_WIN
    constexpr auto platform = domain::ShortcutPlatform::Windows;
    constexpr quint32 w = 0x11;
    constexpr quint32 z = 0x2c;
    constexpr quint32 a = 0x1e;
    constexpr quint32 q = 0x10;
#else
    constexpr auto platform = domain::ShortcutPlatform::MacOS;
    constexpr quint32 w = 13;
    constexpr quint32 z = 6;
    constexpr quint32 a = 0;
    constexpr quint32 q = 12;
#endif
    const QKeyEvent press(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, w, w, 0);
    const QKeyEvent release(QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, w, w, 0);
    const QKeyEvent other(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, z, z, 0);
    const auto recorded = domain::recordApplicationShortcut(press);
    const auto saved = domain::shortcutBindingFromJson(domain::shortcutBindingToJson(recorded),
                                                       false, nullptr, nullptr, false, policy);
    const domain::ShortcutBinding up{QStringLiteral("W")};
    domain::ShortcutBinding foreign{QStringLiteral("Z")};
    const auto unavailable = domain::unavailableForeignShortcut();
#ifdef Q_OS_WIN
    foreign.physicalKeys.insert(domain::ShortcutPlatform::MacOS, 13);
#else
    foreign.physicalKeys.insert(domain::ShortcutPlatform::Windows, 0x11);
#endif
    require(matches(foreign, press) && !matches(foreign, other) &&
                domain::bindingsConflict(foreign, up, policy),
            "a shortcut from another platform must follow the same physical position");
    require(!resolveShortcut(unavailable).valid() && !matches(unavailable, press),
            "an unmapped physical key must not silently fall back to its character");
    require(domain::formatShortcutDisplayText(unavailable, policy).isEmpty() &&
                domain::formatShortcutListDisplayText({unavailable, foreign}, policy) ==
                    domain::formatShortcutDisplayText(up, policy) &&
                !domain::formatShortcutDisplayText(unavailable, domain::ShortcutPolicy::Native)
                     .isEmpty(),
            "only active positions appear in application hints without changing native legends");
    require(saved == recorded && saved.physicalKeys.value(platform) == w &&
                domain::bindingsConflict(saved, up, policy) &&
                !domain::bindingsConflict(saved, {QStringLiteral("Z")}, policy) &&
                domain::commandKey(press) == Qt::Key_W && matches(saved, press) &&
                !matches(saved, other) &&
                resolveShortcut(saved).key == resolveKeyEvent(release).key &&
                resolveKeyEvent(press).key == resolveKeyEvent(release).key &&
                domain::formatShortcutDisplayText(saved, policy) ==
                    domain::formatShortcutDisplayText(up, policy),
            "physical W must survive AZERTY recording, storage, display and release");
    const QKeyEvent synthetic(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier);
    require(!matches(up, synthetic) &&
                domain::recordApplicationShortcut(synthetic).portableText.isEmpty(),
            "a character alone must never record or fire an in-app command");
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int starts = 0;
    int ends = 0;
    auto move = binding(QStringLiteral("movement"), Qt::Key_W, 10, [&]() {
        ++starts;
        return true;
    });
    move.release = [&](const auto&) {
        ++ends;
        return true;
    };
    move.cancel = [] {};
    require(manager.addBinding(&window, std::move(move)) != 0, "register physical movement");
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, w);
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, w, true);
    sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_W, Qt::NoModifier, w);
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, z);
    sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_W, Qt::NoModifier, z);
    require(starts == 1 && ends == 1, "switching layouts during a hold must end it exactly once");
    const QKeyEvent select(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier, q, q, 0);
    const QKeyEvent command(QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, a == 0 ? 1U : a, a,
                            0);
    require(
        !WindowShortcutManager::shortcutPreservesTextEditing(select) &&
            !domain::standardShortcuts(QKeySequence::SelectAll).contains(resolveKeyEvent(select)) &&
            domain::standardShortcuts(QKeySequence::SelectAll).contains(resolveKeyEvent(command)),
        "native Select All stays with the editor while app Select All follows physical A");
#ifdef Q_OS_WIN
    window.show();
    window.activateWindow();
    QApplication::processEvents();
    MSG upMessage{};
    upMessage.message = WM_KEYUP;
    upMessage.wParam = 'Z';
    upMessage.lParam = static_cast<LPARAM>(w) << 16;
    for (bool delivered : {false, true}) {
        const auto before = ends;
        sendNativeKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, w);
        qintptr result = 0;
        QAbstractEventDispatcher::instance()->filterNativeEvent(
            QByteArrayLiteral("windows_generic_MSG"), &upMessage, &result);
        if (delivered)
            sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_Z, Qt::NoModifier, w);
        QApplication::processEvents();
        require(ends == before + 1, "a native layout switch must neither drop nor double release");
    }
    const auto beforeStarts = starts;
    const auto beforeEnds = ends;
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, w);
    qintptr result = 0;
    QAbstractEventDispatcher::instance()->filterNativeEvent(
        QByteArrayLiteral("windows_generic_MSG"), &upMessage, &result);
    // There is no intervening Qt release or return to the event loop.
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, w);
    QApplication::processEvents();
    require(starts == beforeStarts + 2 && ends == beforeEnds + 1,
            "a fresh press must finish the previous hold before dispatching the new one");
    sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_Z, Qt::NoModifier, w);
    require(ends == beforeEnds + 2, "queued recovery must leave the second hold armed");

    const QKeyEvent arrow(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, 0xe048, 0, 0);
    const QKeyEvent numpad(QEvent::KeyPress, Qt::Key_Up, Qt::KeypadModifier, 0x48, 0, 0);
    const QKeyEvent punctuation(QEvent::KeyPress, Qt::Key_Q, Qt::ShiftModifier, 0x0d, 0, 0);
    require(matches({QStringLiteral("Up")}, arrow) && !matches({QStringLiteral("Up")}, numpad) &&
                matches({QStringLiteral("Num+8")}, numpad) &&
                matches({QStringLiteral("Shift+=")}, punctuation),
            "extended scan codes, keypad positions and shifted punctuation must remain distinct");
    require(domain::recordNativeShortcut(press).physicalKeys.isEmpty(),
            "Windows system hotkeys must keep their native virtual key policy");
#endif
}

void macPhysicalBindingsSurviveLogicalLayoutChanges() {
#ifdef Q_OS_MACOS
    namespace domain = snow_shot::shortcuts;
    const auto aBinding = domain::bindingFromPortableText(QStringLiteral("Ctrl+A"));
    QKeyEvent nativeA(QEvent::KeyPress, Qt::Key_unknown, Qt::ControlModifier, 1, 0, 0);
    require(matches(aBinding, nativeA) && domain::commandKey(nativeA) == Qt::Key_A,
            "native code zero must work even when the logical key is unknown");
    QKeyEvent syntheticA(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    require(!matches(aBinding, syntheticA),
            "synthetic characters without physical identity must not dispatch commands");
    const domain::ShortcutBinding unsupported{QStringLiteral("Ctrl+F25")};
    QKeyEvent unsupportedEvent(QEvent::KeyPress, Qt::Key_F25, Qt::ControlModifier, 1, 128, 0);
    require(!matches(unsupported, unsupportedEvent),
            "unresolvable keys must not fall back to logical matching");
    const auto commandC = domain::bindingFromPortableText(QStringLiteral("Ctrl+C"));
    QKeyEvent controlC(QEvent::KeyPress, Qt::Key_C, Qt::MetaModifier, 1, 8, 0);
    require(!matches(commandC, controlC), "physical Control must not impersonate Command");
    QKeyEvent shiftedPunctuation(QEvent::KeyPress, Qt::Key_Q, Qt::ShiftModifier, 1, 24, 0);
    require(
        matches(domain::bindingFromPortableText(QStringLiteral("Shift+=")), shiftedPunctuation) &&
            domain::commandKey(shiftedPunctuation) == Qt::Key_Equal,
        "shifted punctuation must retain its unshifted physical position");
    QKeyEvent rightShift(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, 1, 60, 0);
    require(matches(domain::bindingFromPortableText(QStringLiteral("Shift"), true), rightShift),
            "either physical Shift key must support modifier-only shortcuts");
    QWidget closeWindow;
    int closes = 0;
    snow_shot::presentation::installWindowCloseShortcut(&closeWindow, [&] { ++closes; });
    snow_shot::presentation::installWindowCloseShortcut(&closeWindow, [&] { closes += 10; });
    sendNativeKey(&closeWindow, QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, 13);
    sendNativeKey(&closeWindow, QEvent::KeyRelease, Qt::Key_Q, Qt::ControlModifier, 13);
    sendNativeKey(&closeWindow, QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier, 12);
    require(closes == 1, "close must use physical W and be installed only once");
#endif

#ifdef Q_OS_MACOS
    namespace shortcut_domain = snow_shot::shortcuts;
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    shortcut_domain::ShortcutBinding physical{QStringLiteral("Ctrl+C")};
    physical.physicalKeys.insert(shortcut_domain::ShortcutPlatform::MacOS, 8);
    int activations = 0;
    int releases = 0;
    WindowShortcutManager::Binding item;
    item.id = QStringLiteral("physical-layout-key");
    item.shortcuts = snow_shot::shortcuts::resolveShortcuts({physical});
    item.activate = [&activations](const auto&) {
        ++activations;
        return true;
    };
    item.cancel = [] {};
    item.release = [&releases](const auto&) {
        ++releases;
        return true;
    };
    require(manager.addBinding(&window, std::move(item)) != 0,
            "physical macOS binding registration failed");
    require(sendNativeKey(&window, QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, 8) &&
                activations == 1,
            "a macOS binding must follow its physical position after a logical layout change");
    require(sendNativeKey(&window, QEvent::KeyRelease, Qt::Key_X, Qt::NoModifier, 8) &&
                releases == 1,
            "physical press and release identity must survive logical-key changes");
    sendNativeKey(&window, QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier, 9);
    require(activations == 1, "a different physical key must not match the portable character");

    const shortcut_domain::ShortcutBinding ordinaryUp =
        shortcut_domain::bindingFromPortableText(QStringLiteral("Up"));
    PhysicalKeyEvent implicitKeypad(QEvent::KeyPress, Qt::Key_Up, Qt::KeypadModifier, 126, 126, 0);
    require(matches(ordinaryUp, implicitKeypad),
            "Cocoa's implicit keypad modifier on navigation keys must be ignored");

    shortcut_domain::ShortcutBinding keypadUp{QStringLiteral("Num+Up")};
    keypadUp.physicalKeys.insert(shortcut_domain::ShortcutPlatform::MacOS, 91);
    PhysicalKeyEvent explicitKeypad(QEvent::KeyPress, Qt::Key_Up, Qt::KeypadModifier, 91, 91, 0);
    require(matches(keypadUp, explicitKeypad) && !matches(ordinaryUp, explicitKeypad),
            "explicit keypad navigation must retain its distinct physical identity");
#endif
}

void inputSuspensionBlocksDispatchAndClearsHeldState() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int activationCount = 0;
    int releaseCount = 0;
    WindowShortcutManager::Binding binding;
    binding.id = QStringLiteral("suspendable-held");
    binding.shortcuts = {resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_Space))};
    binding.activate = [&activationCount](const auto&) {
        ++activationCount;
        return true;
    };
    binding.cancel = [] {};
    binding.release = [&releaseCount](const auto&) {
        ++releaseCount;
        return true;
    };
    require(manager.addBinding(&window, std::move(binding)) != 0,
            "suspendable binding registration failed");

    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier) &&
                activationCount == 1,
            "suspendable binding did not activate before suspension");
    const auto suspension = manager.suspendInput();
    require(suspension != 0, "input suspension did not return a token");
    sendKey(&window, QEvent::ShortcutOverride, Qt::Key_Space, Qt::ControlModifier);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier);
    require(activationCount == 1, "input suspension did not block shortcut dispatch");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    require(releaseCount == 0,
            "input suspension left a held shortcut armed across the modal interaction");

    manager.resumeInput(suspension);
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier) &&
                activationCount == 2,
            "shortcut dispatch did not resume after suspension");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    require(releaseCount == 1, "resumed held shortcut did not release normally");
    manager.resumeInput(suspension);
}

void modalWindowsIsolateShortcutScopes() {
    for (const auto modality : {Qt::WindowModal, Qt::ApplicationModal}) {
        QWidget owner;
        QWidget independent;
        QWidget unusedScope;
        owner.show();
        independent.show();
        QApplication::processEvents();
        QDialog modal(&owner);
        QWidget content(&modal);
        modal.setWindowModality(modality);

        // Install the parent filter last: it must leave a modal's own commands
        // available regardless of application event-filter ordering.
        WindowShortcutManager modalManager;
        modalManager.addScopeWindow(&modal);
        WindowShortcutManager independentManager;
        independentManager.addScopeWindow(&independent);
        WindowShortcutManager ownerManager;
        ownerManager.addScopeWindow(&owner);
        ownerManager.addScopeWindow(&unusedScope);
        int ownerActivations = 0;
        int modalActivations = 0;
        int independentActivations = 0;
        require(ownerManager.addBinding(&owner, binding(QStringLiteral("owner-modal-boundary"),
                                                        Qt::Key_K, 100,
                                                        [&] {
                                                            ++ownerActivations;
                                                            return true;
                                                        })) != 0,
                "owner modal-boundary binding must register");
        require(modalManager.addBinding(&modal,
                                        binding(QStringLiteral("modal-own-scope"), Qt::Key_K, 100,
                                                [&] {
                                                    ++modalActivations;
                                                    return true;
                                                })) != 0,
                "a modal's own binding must register");
        require(independentManager.addBinding(
                    &independent, binding(QStringLiteral("independent-modal-scope"), Qt::Key_K, 100,
                                          [&] {
                                              ++independentActivations;
                                              return true;
                                          })) != 0,
                "independent modal-scope binding must register");
        modal.show();
        QApplication::processEvents();
        require(ownerManager.inputSuspended() && !modalManager.inputSuspended(),
                "a modal must suspend its owner while retaining its own command scope");
        require(independentManager.inputSuspended() == (modality == Qt::ApplicationModal),
                "only application modality may suspend an independent window");

        sendKey(&owner, QEvent::ShortcutOverride, Qt::Key_K);
        sendKey(&owner, QEvent::KeyPress, Qt::Key_K);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_K);
        require(ownerActivations == 0, "direct events must not bypass a blocked owner scope");
        sendKey(&content, QEvent::ShortcutOverride, Qt::Key_K);
        sendKey(&content, QEvent::KeyPress, Qt::Key_K);
        sendKey(&content, QEvent::KeyRelease, Qt::Key_K);
        require(ownerActivations == 0 && modalActivations == 1,
                "modal controls must use their own scope instead of inheriting owner shortcuts");

        QWidget popup(&modal, Qt::Tool);
        popup.show();
        QApplication::processEvents();
        sendKey(&popup, QEvent::KeyPress, Qt::Key_K);
        sendKey(&popup, QEvent::KeyRelease, Qt::Key_K);
        require(ownerActivations == 0 && modalActivations == 2,
                "owned modal popups must retain the modal's scope without reaching its owner");
        popup.hide();
        sendKey(&independent, QEvent::KeyPress, Qt::Key_K);
        sendKey(&independent, QEvent::KeyRelease, Qt::Key_K);
        require(independentActivations == (modality == Qt::WindowModal ? 1 : 0),
                "an independent window's shortcuts must follow the requested modal scope");

        QDialog nested(&modal);
        nested.setWindowModality(Qt::WindowModal);
        nested.show();
        QApplication::processEvents();
        require(ownerManager.inputSuspended() && modalManager.inputSuspended(),
                "nested modality must keep both blocked owners suspended");
        sendKey(&content, QEvent::KeyPress, Qt::Key_K);
        sendKey(&content, QEvent::KeyRelease, Qt::Key_K);
        require(modalActivations == 2, "a nested modal must block its parent's own commands");
        nested.hide();
        QApplication::processEvents();
        require(ownerManager.inputSuspended() && !modalManager.inputSuspended(),
                "closing a nested modal must restore only its immediate owner's input");
        modal.hide();
        QApplication::processEvents();
        require(!ownerManager.inputSuspended(), "closing the last modal must restore its owner");
        sendKey(&owner, QEvent::KeyPress, Qt::Key_K);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_K);
        require(ownerActivations == 1, "the owner's shortcuts must resume after its modal closes");
    }
}

void aBlockedScopeCannotBorrowAnUnblockedScope() {
    QWidget owner;
    QWidget independent;
    owner.show();
    independent.show();
    QApplication::processEvents();
    WindowShortcutManager manager;
    manager.addScopeWindow(&owner);
    manager.addScopeWindow(&independent);
    int activations = 0;
    auto command = binding(QStringLiteral("multiple-modal-scopes"), Qt::Key_K, 100, [&] {
        ++activations;
        return true;
    });
    command.canActivateOutsideScope = [](const auto&) { return true; };
    require(manager.addBinding(&owner, std::move(command)) != 0,
            "a binding shared by multiple scopes must register");
    QDialog modal(&owner);
    QWidget content(&modal);
    modal.setWindowModality(Qt::WindowModal);
    modal.show();
    QApplication::processEvents();
    require(!manager.inputSuspended(), "an unblocked registered scope must remain available");
    sendKey(&owner, QEvent::KeyPress, Qt::Key_K);
    sendKey(&owner, QEvent::KeyRelease, Qt::Key_K);
    sendKey(&content, QEvent::KeyPress, Qt::Key_K);
    sendKey(&content, QEvent::KeyRelease, Qt::Key_K);
    require(activations == 0,
            "outside-scope opt-in must not bypass a blocked registered scope's modal boundary");
    sendKey(&independent, QEvent::KeyPress, Qt::Key_K);
    sendKey(&independent, QEvent::KeyRelease, Qt::Key_K);
    require(activations == 1, "the same manager must still dispatch in its unblocked scope");
}

void modalOpeningCancelsHeldAndDeferredActions() {
    for (const bool closeBeforeRelease : {false, true}) {
        QWidget owner;
        owner.show();
        QApplication::processEvents();
        WindowShortcutManager manager;
        manager.addScopeWindow(&owner);
        int presses = 0;
        int releases = 0;
        int cancellations = 0;
        int deferredActivations = 0;
        auto held = binding(QStringLiteral("modal-interrupted-hold"), Qt::Key_Space, 100, [&] {
            ++presses;
            return true;
        });
        held.release = [&](const auto&) {
            ++releases;
            return true;
        };
        held.cancel = [&] { ++cancellations; };
        require(manager.addBinding(&owner, std::move(held)) != 0,
                "modal-interrupted held binding must register");
        for (const auto trigger : {WindowShortcutManager::Binding::ActivationTrigger::Release,
                                   WindowShortcutManager::Binding::ActivationTrigger::Tap}) {
            auto deferred = binding(
                QStringLiteral("modal-interrupted-deferred"),
                trigger == WindowShortcutManager::Binding::ActivationTrigger::Tap ? Qt::Key_T
                                                                                  : Qt::Key_R,
                100, [&] {
                    ++deferredActivations;
                    return true;
                });
            deferred.activationTrigger = trigger;
            require(manager.addBinding(&owner, std::move(deferred)) != 0,
                    "modal-interrupted deferred binding must register");
        }
        sendKey(&owner, QEvent::KeyPress, Qt::Key_Space);
        sendKey(&owner, QEvent::KeyPress, Qt::Key_R);
        sendKey(&owner, QEvent::KeyPress, Qt::Key_T);
        require(presses == 1 && cancellations == 0 && deferredActivations == 0,
                "held and deferred actions must arm before modality begins");
        QDialog modal(&owner);
        modal.setWindowModality(Qt::WindowModal);
        modal.show();
        require(cancellations == 1,
                "entering modality must cancel held input before another key event arrives");
        if (closeBeforeRelease)
            modal.hide();
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_Space);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_R);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_T);
        require(releases == 0 && deferredActivations == 0,
                "input interrupted by modality must not perform release or tap actions later");
        modal.hide();
        QApplication::processEvents();
        const auto suspension = manager.suspendInput();
        modal.show();
        manager.resumeInput(suspension);
        require(manager.inputSuspended(),
                "resuming explicit suspension must not unblock an active modal");
        modal.hide();
        QApplication::processEvents();
        sendKey(&owner, QEvent::KeyPress, Qt::Key_Space);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_Space);
        sendKey(&owner, QEvent::KeyPress, Qt::Key_R);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_R);
        sendKey(&owner, QEvent::KeyPress, Qt::Key_T);
        sendKey(&owner, QEvent::KeyRelease, Qt::Key_T);
        require(presses == 2 && releases == 1 && deferredActivations == 2,
                "fresh held, release and tap gestures must resume normally after modality ends");
    }
}

void childWindowOwnershipFallbackKeepsToolbarScope() {
    QWidget overlay;
    QWidget toolbar(&overlay);
    WindowShortcutManager manager;
    manager.addScopeWindow(&overlay);

    int count = 0;
    require(manager.addBinding(&overlay, binding(QStringLiteral("toolbar-child"), Qt::Key_T, 100,
                                                 [&]() {
                                                     ++count;
                                                     return true;
                                                 })) != 0,
            "toolbar-child binding registration failed");
    require(sendKey(&toolbar, QEvent::KeyPress, Qt::Key_T) && count == 1,
            "a toolbar child did not resolve to its overlay scope");
}

void transientToolWindowOwnershipKeepsScope() {
    QWidget overlay(nullptr, Qt::Tool);
    QWidget toolbar(nullptr, Qt::Tool);
    QWidget popup(nullptr, Qt::Tool);
    overlay.show();
    toolbar.show();
    popup.show();
    overlay.winId();
    toolbar.winId();
    popup.winId();
    toolbar.windowHandle()->setTransientParent(overlay.windowHandle());
    popup.windowHandle()->setTransientParent(toolbar.windowHandle());

    WindowShortcutManager manager;
    manager.addScopeWindow(&overlay);
    int count = 0;
    QWidget* resolvedScope = nullptr;
    auto scopedBinding = binding(QStringLiteral("transient-tool"), Qt::Key_P, 100, [&]() {
        ++count;
        return true;
    });
    scopedBinding.activate = [&count, &resolvedScope](const auto& context) {
        ++count;
        resolvedScope = context.scopeWindow;
        return true;
    };
    require(manager.addBinding(&overlay, std::move(scopedBinding)) != 0,
            "transient-tool binding registration failed");
    require(sendKey(&popup, QEvent::KeyPress, Qt::Key_P) && count == 1,
            "nested transient tool window did not resolve to its overlay scope");
    require(resolvedScope == &overlay,
            "transient tool activation did not expose the resolved overlay scope");

    QWidget unrelated(nullptr, Qt::Tool);
    unrelated.show();
    unrelated.winId();
    sendKey(&unrelated, QEvent::KeyPress, Qt::Key_P);
    require(count == 1, "unrelated top-level window escaped the screenshot scope");
}

// A completion shortcut hides the capture UI while the user is still holding
// the key; the release is then routed to whichever window regains the
// foreground and never reaches this process. The platform's pressed-key
// bookkeeping keeps the key recorded, so the next physical press arrives
// flagged as an auto-repeat. The manager must dispatch that press as the fresh
// press it physically is instead of dropping it.
void lostKeyReleaseDoesNotSwallowTheNextPress() {
    QWidget window;
    QWidget child(&window);
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);

    int count = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("completion"), Qt::Key_C, 100,
                                                [&]() {
                                                    ++count;
                                                    return true;
                                                })) != 0,
            "completion binding registration failed");

    require(sendKey(&child, QEvent::KeyPress, Qt::Key_C) && count == 1,
            "the first press must dispatch");

    // The capture UI hides while the key is held: the release goes to another
    // application and is never observed here.
    QEvent hide(QEvent::Hide);
    QCoreApplication::sendEvent(&window, &hide);

    // The next physical press arrives mislabeled as an auto-repeat.
    require(sendKey(&child, QEvent::ShortcutOverride, Qt::Key_C, Qt::NoModifier, true),
            "a stale auto-repeat must accept the shortcut override");
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_C, Qt::NoModifier, true) && count == 2,
            "a press whose release was lost must dispatch as a fresh press");

    // Subsequent hardware repeats of the still-held key must not re-fire.
    sendKey(&child, QEvent::KeyPress, Qt::Key_C, Qt::NoModifier, true);
    require(count == 2, "hardware repeats of a held key must not re-fire one-shot bindings");

    // Once the release is observed, the next press is fresh again.
    sendKey(&child, QEvent::KeyRelease, Qt::Key_C);
    require(sendKey(&child, QEvent::KeyPress, Qt::Key_C) && count == 3,
            "a press after an observed release must dispatch");

    // An auto-repeat for a key whose press was never observed is a genuine
    // repeat and stays ignored.
    sendKey(&child, QEvent::KeyPress, Qt::Key_V, Qt::NoModifier, true);
    require(count == 3, "auto-repeat without an observed press must be ignored");
}

// Inactive managers also observe presses dispatched to other windows. If that
// window closes before key-up, they must not keep treating the key as held.
void lostReleaseInAnotherWindowDoesNotSwallowTheNextPress() {
    for (const auto transition : {QEvent::Hide, QEvent::WindowDeactivate}) {
        QWidget firstWindow;
        QWidget nextWindow;
        WindowShortcutManager firstManager;
        WindowShortcutManager nextManager;
        firstManager.addScopeWindow(&firstWindow);
        nextManager.addScopeWindow(&nextWindow);
        int firstCount = 0;
        int nextCount = 0;
        require(firstManager.addBinding(&firstWindow,
                                        binding(QStringLiteral("first-close"), Qt::Key_Escape, 100,
                                                [&]() {
                                                    ++firstCount;
                                                    return true;
                                                })) != 0,
                "first window close binding registration failed");
        require(nextManager.addBinding(&nextWindow,
                                       binding(QStringLiteral("next-close"), Qt::Key_Escape, 100,
                                               [&]() {
                                                   ++nextCount;
                                                   return true;
                                               })) != 0,
                "next window close binding registration failed");
        sendKey(&firstWindow, QEvent::KeyPress, Qt::Key_Escape);
        require(firstCount == 1 && nextCount == 0, "only the first window must handle its press");
        QEvent unreachable(transition);
        QCoreApplication::sendEvent(&firstWindow, &unreachable);
        sendKey(&nextWindow, QEvent::ShortcutOverride, Qt::Key_Escape, Qt::NoModifier, true);
        sendKey(&nextWindow, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
        require(nextCount == 1, "a lost release in another window must not swallow the next press");
        QWidget child(&nextWindow);
        QEvent childHide(QEvent::Hide);
        QCoreApplication::sendEvent(&child, &childHide);
        sendKey(&nextWindow, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
        require(nextCount == 1, "hardware repeats must remain suppressed after recovery");
    }
}

void lostReleaseSurvivesShortcutManagerRecreation() {
    {
        QWidget window;
        WindowShortcutManager manager;
        manager.addScopeWindow(&window);
        sendKey(&window, QEvent::KeyPress, Qt::Key_Escape);
        QEvent hide(QEvent::Hide);
        QCoreApplication::sendEvent(&window, &hide);
    }
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int count = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("new-close"), Qt::Key_Escape, 100,
                                                [&]() {
                                                    ++count;
                                                    return true;
                                                })) != 0,
            "new window close binding registration failed");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
    require(count == 1, "lost-release recovery must survive replacement of all window managers");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
    require(count == 1, "a replacement manager must still suppress hardware repeats");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
}

void interruptedInputLifecycleIsBalanced() {
    for (const auto transition : {QEvent::Hide, QEvent::WindowDeactivate, QEvent::None}) {
        QWidget window;
        WindowShortcutManager manager;
        manager.addScopeWindow(&window);
        bool held = false;
        int releases = 0;
        int cancels = 0;
        auto item = binding(QStringLiteral("interruptible"), Qt::Key_F6, 100, [&] {
            held = true;
            return true;
        });
        item.release = [&](const auto&) {
            held = false;
            ++releases;
            return true;
        };
        item.cancel = [&] {
            held = false;
            ++cancels;
        };
        require(manager.addBinding(&window, std::move(item)) != 0, "held binding must register");
        sendKey(&window, QEvent::KeyPress, Qt::Key_F6);
        if (transition == QEvent::None) {
            const auto first = manager.suspendInput();
            const auto second = manager.suspendInput();
            manager.resumeInput(first);
            require(cancels == 1, "nested suspension must cancel a hold exactly once");
            manager.resumeInput(second);
        } else {
            QEvent event(transition);
            QCoreApplication::sendEvent(&window, &event);
        }
        require(!held && cancels == 1 && releases == 0,
                "interruption must cancel client state without a physical-release action");
        sendKey(&window, QEvent::KeyRelease, Qt::Key_F6);
        require(releases == 0, "late release must not finish a canceled action twice");
        sendKey(&window, QEvent::KeyPress, Qt::Key_F6);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_F6);
        require(releases == 1 && !held, "a later hold must release normally");
    }
}

void finalResumeRecoversKeysObservedDuringSuspension() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int count = 0;
    require(manager.addBinding(&window, binding(QStringLiteral("resume"), Qt::Key_F7, 100,
                                                [&] {
                                                    ++count;
                                                    return true;
                                                })) != 0,
            "resume binding must register");
    const auto first = manager.suspendInput();
    const auto second = manager.suspendInput();
    sendKey(&window, QEvent::KeyPress, Qt::Key_F7);
    manager.resumeInput(first);
    sendKey(&window, QEvent::KeyPress, Qt::Key_F7, Qt::NoModifier, true);
    require(count == 0, "partial resume must retain suspension");
    manager.resumeInput(second);
    sendKey(&window, QEvent::KeyPress, Qt::Key_F7, Qt::NoModifier, true);
    require(count == 1, "final resume must recover a lost release during suspension");
    manager.resumeInput(second);
    sendKey(&window, QEvent::KeyPress, Qt::Key_F7, Qt::NoModifier, true);
    require(count == 1, "invalid resume must not turn hardware repeats into fresh presses");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_F7);
}

void recoveredPressSurvivesCrossManagerFallthrough() {
    QWidget window;
    WindowShortcutManager fallback;
    WindowShortcutManager declining;
    fallback.addScopeWindow(&window);
    declining.addScopeWindow(&window);
    int count = 0;
    require(fallback.addBinding(&window, binding(QStringLiteral("fallback"), Qt::Key_F8, 100,
                                                 [&] {
                                                     ++count;
                                                     return true;
                                                 })) != 0,
            "fallback must register");
    require(declining.addBinding(&window, binding(QStringLiteral("declining"), Qt::Key_F8, 100,
                                                  [&] {
                                                      sendKey(&window, QEvent::KeyRelease,
                                                              Qt::Key_F10);
                                                      return false;
                                                  })) != 0,
            "declining handler must register");
    sendKey(&window, QEvent::KeyPress, Qt::Key_F8);
    QEvent hide(QEvent::Hide);
    QCoreApplication::sendEvent(&window, &hide);
    sendKey(&window, QEvent::KeyPress, Qt::Key_F8, Qt::NoModifier, true);
    require(count == 2, "a declined recovered press must remain eligible for another manager");
    sendKey(&window, QEvent::KeyPress, Qt::Key_F8, Qt::NoModifier, true);
    require(count == 2, "handled recovery must still suppress hardware repeats");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_F8);
}

void heldBindingsRequireCancellationAndHandleReentrantSuspension() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    auto invalid = binding(QStringLiteral("invalid"), Qt::Key_F9, 100, [] { return true; });
    invalid.release = [](const auto&) { return true; };
    require(manager.addBinding(&window, invalid) == 0,
            "a held binding without cancellation must be rejected");
    invalid.release = {};
    invalid.cancel = [] {};
    require(manager.addBinding(&window, invalid) == 0,
            "a cancellation callback without a held release must be rejected");
    bool held = false;
    int cancels = 0;
    int releases = 0;
    auto item = binding(QStringLiteral("reentrant"), Qt::Key_F9, 100, [&] {
        held = true;
        const auto suspension = manager.suspendInput();
        manager.resumeInput(suspension);
        return true;
    });
    item.cancel = [&] {
        held = false;
        ++cancels;
        const auto nested = manager.suspendInput();
        manager.resumeInput(nested);
    };
    item.release = [&](const auto&) {
        ++releases;
        return true;
    };
    require(manager.addBinding(&window, std::move(item)) != 0, "reentrant binding must register");
    sendKey(&window, QEvent::KeyPress, Qt::Key_F9);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_F9);
    require(!held && cancels == 1 && releases == 0,
            "suspension inside activation must cancel once and must not rearm on return");
}

void cancellationSurvivesBindingRemovalFromCallbacks() {
    QWidget window;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    bool firstHeld = false;
    bool secondHeld = false;
    WindowShortcutManager::BindingHandle secondHandle = 0;
    auto first = binding(QStringLiteral("cancel-first"), Qt::Key_F10, 100, [&] {
        firstHeld = true;
        return true;
    });
    first.release = [&](const auto&) {
        firstHeld = false;
        return true;
    };
    first.cancel = [&] {
        firstHeld = false;
        static_cast<void>(manager.removeBinding(secondHandle));
    };
    auto second = binding(QStringLiteral("cancel-second"), Qt::Key_F11, 100, [&] {
        secondHeld = true;
        return true;
    });
    second.release = [&](const auto&) {
        secondHeld = false;
        return true;
    };
    second.cancel = [&] { secondHeld = false; };
    require(manager.addBinding(&window, std::move(first)) != 0, "first cancellation must register");
    secondHandle = manager.addBinding(&window, std::move(second));
    require(secondHandle != 0, "second cancellation must register");
    sendKey(&window, QEvent::KeyPress, Qt::Key_F10);
    sendKey(&window, QEvent::KeyPress, Qt::Key_F11);
    const auto suspension = manager.suspendInput();
    require(!firstHeld && !secondHeld,
            "unregistering during cancellation must not strand another client");
    manager.resumeInput(suspension);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_F10);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_F11);
}

void releaseActivationOwnsTheWholeSequence() {
    QWidget window;
    window.show();
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int closes = 0;
    auto item = binding(QStringLiteral("close-on-release"), Qt::Key_Escape, 100, [&] {
        ++closes;
        return true;
    });
    item.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    const auto handle = manager.addBinding(&window, item);
    require(handle != 0, "release binding must register");
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Escape) && closes == 0,
            "press must reserve closing without executing it");
    QMouseEvent drag(QEvent::MouseMove, QPointF(4, 4), QPointF(4, 4), Qt::NoButton, Qt::LeftButton,
                     Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &drag);
    for (int repeat = 0; repeat != 3; ++repeat) {
        require(sendKey(&window, QEvent::ShortcutOverride, Qt::Key_Escape, Qt::NoModifier, true),
                "reserved shortcut overrides must be consumed");
        sendKey(&window, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier, true);
    }
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Return);
    require(closes == 0, "repeat and unrelated releases must not close");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
    require(closes == 1, "a drag must not cancel an ordinary release action");

    window.activateWindow();
    window.setFocus();
    QApplication::processEvents();
    sendKey(window.windowHandle(), QEvent::KeyPress, Qt::Key_Escape);
    require(closes == 1, "native QWindow forwarding must reserve the widget's close");
    sendKey(window.windowHandle(), QEvent::KeyRelease, Qt::Key_Escape);
    require(closes == 2, "native QWindow release must reach the widget's reserved action");

    require(manager.setShortcuts(handle, {QStringLiteral("Ctrl+W")}), "close chord must configure");
    sendKey(&window, QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Control);
    require(closes == 2, "modifier release must not execute the trigger action");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_W);
    require(closes == 3, "trigger release must work after its modifiers were released");

    item.release = [](const auto&) { return true; };
    item.cancel = [] {};
    require(manager.addBinding(&window, item) == 0,
            "release activation cannot also implement a held control");
}

void interruptedReleaseActivationNeverClosesLater() {
    for (int scenario = 0; scenario != 6; ++scenario) {
        QWidget window;
        window.show();
        WindowShortcutManager manager;
        manager.addScopeWindow(&window);
        QObject owner;
        bool eligible = true;
        int closes = 0;
        auto item = binding(QStringLiteral("cancel-close"), Qt::Key_Escape, 100, [&] {
            ++closes;
            return true;
        });
        item.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
        item.canActivate = [&](const auto&) { return eligible; };
        const auto handle = manager.addBinding(&owner, item);
        sendKey(&window, QEvent::KeyPress, Qt::Key_Escape);
        switch (scenario) {
        case 0: {
            const auto token = manager.suspendInput();
            manager.resumeInput(token);
            break;
        }
        case 1:
            manager.removeScopeWindow(&window);
            break;
        case 2:
            require(manager.removeBinding(handle), "binding must remove");
            break;
        case 3:
            require(manager.setShortcuts(handle, {QStringLiteral("Esc")}), "binding must update");
            break;
        case 4: {
            QEvent deactivate(QEvent::ApplicationDeactivate);
            QCoreApplication::sendEvent(qApp, &deactivate);
            break;
        }
        case 5:
            eligible = false;
            break;
        }
        sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
        require(closes == 0, "interrupted or ineligible pending close must be discarded");
    }
}

void releaseActivationSurvivesToolbarFocusAndManagerDestruction() {
    QWidget window;
    QWidget toolbar(&window, Qt::Tool);
    window.show();
    toolbar.show();
    auto manager = std::make_unique<WindowShortcutManager>();
    manager->addScopeWindow(&window);
    int closes = 0;
    auto item = binding(QStringLiteral("destroy-on-release"), Qt::Key_Escape, 100, [&] {
        ++closes;
        manager.reset();
        return true;
    });
    item.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    require(manager->addBinding(&window, item) != 0, "destructive release action must register");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape);
    toolbar.activateWindow();
    QApplication::processEvents();
    sendKey(&toolbar, QEvent::KeyRelease, Qt::Key_Escape);
    require(closes == 1 && !manager, "toolbar release may safely destroy its shortcut manager");
}

void contextualCancellationDoesNotEscalateDuringTheSameHold() {
    QWidget window;
    window.show();
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    bool editing = true;
    int closes = 0;
    auto edit = binding(QStringLiteral("cancel-edit"), Qt::Key_Escape, 200, [&] {
        editing = false;
        return true;
    });
    edit.canActivate = [&](const auto&) { return editing; };
    edit.release = [](const auto&) { return true; };
    edit.cancel = [] {};
    require(manager.addBinding(&window, edit) != 0, "edit cancellation must register");
    auto close = binding(QStringLiteral("close"), Qt::Key_Escape, 100, [&] {
        ++closes;
        return true;
    });
    close.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    require(manager.addBinding(&window, close) != 0, "parent close must register");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
    require(!editing && closes == 0, "canceling editing must not also close its parent");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Escape);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Escape);
    require(closes == 1, "a fresh close gesture must work after editing ends");
}

void canceledCloseDoesNotStealAnotherManagersFreshPress() {
    QWidget first;
    QWidget second;
    first.show();
    second.show();
    WindowShortcutManager firstManager;
    WindowShortcutManager secondManager;
    firstManager.addScopeWindow(&first);
    secondManager.addScopeWindow(&second);
    int closes = 0;
    auto item = binding(QStringLiteral("close"), Qt::Key_Escape, 100, [&] {
        ++closes;
        return true;
    });
    item.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    auto owner = std::make_unique<QObject>();
    require(firstManager.addBinding(owner.get(), item) != 0, "first close must register");
    require(secondManager.addBinding(&second, item) != 0, "second close must register");
    sendKey(&first, QEvent::KeyPress, Qt::Key_Escape);
    owner.reset();
    sendKey(&second, QEvent::KeyPress, Qt::Key_Escape);
    sendKey(&second, QEvent::KeyRelease, Qt::Key_Escape);
    require(closes == 1, "canceled ownership must not steal another window's fresh gesture");
}

void modifierAliasesRespectCommandAndRefreshSemantics() {
    using Manager = WindowShortcutManager;
    using Trigger = Manager::Binding::ActivationTrigger;
    for (const auto trigger : {Trigger::Command, Trigger::Release}) {
        QWidget window;
        window.show();
        Manager manager;
        manager.addScopeWindow(&window);
        int count = 0;
        auto command = binding(QStringLiteral("mixed"), Qt::Key_F7, 100, [&] {
            ++count;
            return true;
        });
        command.activationTrigger = trigger;
        const auto handle = manager.addBinding(&window, std::move(command));
        const auto keys = snow_shot::shortcuts::bindingsFromPortableText(
            {QStringLiteral("Shift"), QStringLiteral("F7")}, true);
        require(manager.setShortcuts(handle, keys), "configure mixed aliases");
        sendKey(&window, QEvent::KeyPress, Qt::Key_Shift);
        sendKey(&window, QEvent::KeyPress, Qt::Key_F7, Qt::ShiftModifier);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_F7, Qt::ShiftModifier);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_Shift);
        require(count == 0, "a chord must cancel the pending modifier tap");
        sendKey(&window, QEvent::KeyPress, Qt::Key_Shift);
        require(count == 0 && manager.setShortcuts(handle, keys, Manager::Update::Refresh),
                "a bare modifier waits for release across a settings refresh");
        sendKey(&window, QEvent::KeyRelease, Qt::Key_Shift);
        require(count == 1, "an isolated modifier tap activates exactly once");
        sendKey(&window, QEvent::KeyPress, Qt::Key_F7);
        require(count == (trigger == Trigger::Command ? 2 : 1),
                "ordinary aliases retain the command trigger");
        sendKey(&window, QEvent::KeyRelease, Qt::Key_F7);
        sendKey(&window, QEvent::KeyPress, Qt::Key_Shift);
        require(manager.setShortcuts(handle, {QStringLiteral("F7")}, Manager::Update::Refresh),
                "remove the modifier alias");
        sendKey(&window, QEvent::KeyRelease, Qt::Key_Shift);
        require(count == 2, "removing the active shortcut cancels the tap");
    }
}

void standaloneModifierTapIgnoresChordsAndInterruptions() {
    QWidget window;
    window.setMouseTracking(true);
    window.show();
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int toggles = 0;
    int chordActivations = 0;
    WindowShortcutManager::Binding tap;
    tap.id = QStringLiteral("guide-tap");
    tap.shortcuts = snow_shot::shortcuts::resolveShortcuts(
        {snow_shot::shortcuts::bindingFromPortableText(QStringLiteral("Alt"), true, true)});
    tap.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Tap;
    tap.activate = [&](const auto&) {
        ++toggles;
        return true;
    };
    require(manager.addBinding(&window, std::move(tap)) != 0, "standalone Alt tap must register");
    auto chord = binding(QStringLiteral("alt-r"), Qt::Key_R, 100, [&] {
        ++chordActivations;
        return true;
    });
    chord.shortcuts = {resolveShortcut(QKeyCombination(Qt::AltModifier, Qt::Key_R))};
    require(manager.addBinding(&window, std::move(chord)) != 0, "Alt+R fixture must register");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    require(toggles == 0, "Alt press must not toggle before release");
    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier, true);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1, "a standalone Alt tap must toggle exactly once");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    sendKey(&window, QEvent::KeyPress, Qt::Key_R, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_R, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1 && chordActivations == 1,
            "Alt+R must activate its chord without toggling guides");

    const auto mouse = [&](QEvent::Type type, Qt::MouseButtons buttons,
                           Qt::KeyboardModifiers modifiers) {
        const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, QPointF(4, 4), QPointF(4, 4), button, buttons, modifiers);
        QCoreApplication::sendEvent(&window, &event);
    };
    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    mouse(QEvent::MouseButtonPress, Qt::LeftButton, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    mouse(QEvent::MouseButtonRelease, Qt::NoButton, Qt::NoModifier);
    require(toggles == 1, "Alt plus a mouse action must not count as a tap");

    // Forwarded mouse events can reach a widget without changing Qt's global button state.
    mouse(QEvent::MouseButtonPress, Qt::LeftButton, Qt::NoModifier);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    mouse(QEvent::MouseMove, Qt::LeftButton, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    mouse(QEvent::MouseButtonRelease, Qt::NoButton, Qt::NoModifier);
    require(toggles == 1, "releasing Alt during a drag must not count as a tap");

    mouse(QEvent::MouseButtonPress, Qt::LeftButton, Qt::NoModifier);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    mouse(QEvent::MouseButtonRelease, Qt::NoButton, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1, "releasing the mouse before Alt must not count as a tap");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    QWheelEvent wheel({}, {}, {}, QPoint(0, 120), Qt::NoButton, Qt::AltModifier, Qt::NoScrollPhase,
                      false);
    QCoreApplication::sendEvent(&window, &wheel);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1, "Alt plus a wheel action must not count as a tap");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    const auto suspension = manager.suspendInput();
    manager.resumeInput(suspension);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1, "interrupted Alt input must not toggle");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    QEvent focusLoss(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(&window, &focusLoss);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 1, "losing focus while Alt is held must cancel the tap");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    mouse(QEvent::MouseMove, Qt::NoButton, Qt::AltModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Alt);
    require(toggles == 2, "a fresh Alt tap must work while hovering after interruption");
}

void pointerCaptureBlocksTapsOnlyWithinTheShortcutScope() {
    QWidget window;
    QWidget canvas(&window);
    QWidget unrelated;
    window.show();
    unrelated.show();
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int taps = 0;
    auto tap = binding(QStringLiteral("remapped-tap"), Qt::Key_G, 100, [&] {
        ++taps;
        return true;
    });
    tap.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Tap;
    require(manager.addBinding(&window, std::move(tap)) != 0, "tap must register");

    // A paused tablet stroke can hold a grab without any mouse buttons or new pointer events.
    const auto tapDuringCapture = [&](QWidget& grabber) {
        grabber.grabMouse();
        require(QWidget::mouseGrabber() == &grabber && QApplication::mouseButtons() == Qt::NoButton,
                "fixture must capture the pointer without a global mouse button");
        sendKey(&window, QEvent::KeyPress, Qt::Key_G);
        sendKey(&window, QEvent::KeyRelease, Qt::Key_G);
        grabber.releaseMouse();
    };
    tapDuringCapture(canvas);
    require(taps == 0, "a paused gesture in a child widget must block taps in its window");
    tapDuringCapture(unrelated);
    require(taps == 1, "an unrelated window's grab must leave taps available");
}

void standaloneControlHoldIsOptInAndReleases() {
    QWidget window;
    window.show();
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    int presses = 0;
    int releases = 0;
    int cancellations = 0;
    int chords = 0;
    WindowShortcutManager::Binding control;
    control.id = QStringLiteral("selection-snap");
    control.shortcuts = {resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_Control))};
    control.allowedAdditionalModifiers = Qt::ShiftModifier;
    control.activate = [&](const auto&) {
        ++presses;
        return true;
    };
    control.release = [&](const auto&) {
        ++releases;
        return true;
    };
    control.cancel = [&] { ++cancellations; };
    require(manager.addBinding(&window, std::move(control)) != 0,
            "opted-in standalone Ctrl binding must register");
    auto copy = binding(QStringLiteral("copy"), Qt::Key_C, 100, [&] {
        ++chords;
        return true;
    });
    copy.shortcuts = {resolveShortcut(QKeyCombination(Qt::ControlModifier, Qt::Key_C))};
    require(manager.addBinding(&window, std::move(copy)) != 0, "Ctrl+C fixture must register");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    sendKey(&window, QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_C, Qt::ControlModifier);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Control);
    require(presses == 1 && releases == 1 && chords == 1,
            "Ctrl hold must coexist with a normal Ctrl command and release once");

    sendKey(&window, QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier | Qt::ShiftModifier);
    require(presses == 2, "Shift held before Ctrl must still arm the snap binding");
    const auto suspension = manager.suspendInput();
    manager.resumeInput(suspension);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Control);
    require(cancellations == 1 && releases == 1,
            "interrupted Ctrl holds must cancel without a delayed release action");
}

void cursorMovementHoldsStackAndBalanceInput() {
    QWidget window;
    QWidget outside;
    WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    snow_shot::presentation::CursorMovementShortcuts movement;
    QVector<QPoint> moves;
    bool apply = true;
    const struct {
        Qt::Key key;
        Qt::Key alias;
        QPoint direction;
    } bindings[] = {
        {Qt::Key_Left, Qt::Key_A, QPoint(-1, 0)},
        {Qt::Key_Right, Qt::Key_D, QPoint(1, 0)},
        {Qt::Key_Up, Qt::Key_W, QPoint(0, -1)},
        {Qt::Key_Down, Qt::Key_S, QPoint(0, 1)},
    };
    for (const auto& item : bindings) {
        WindowShortcutManager::Binding cursor;
        cursor.shortcuts = {resolveShortcut(QKeyCombination(Qt::NoModifier, item.key)),
                            resolveShortcut(QKeyCombination(Qt::NoModifier, item.alias))};
        movement.configureBinding(cursor, item.direction, [&](const QPoint& direction) {
            if (!apply)
                return false;
            moves.push_back(direction);
            return true;
        });
        require(manager.addBinding(&window, std::move(cursor)) != 0,
                "held cursor movement bindings must register");
    }
    bool competitorEnabled = false;
    int competingActivations = 0;
    auto competitor = binding(QStringLiteral("competing-up"), Qt::Key_Up, 100, [&] {
        ++competingActivations;
        return true;
    });
    competitor.canActivate = [&](const auto&) { return competitorEnabled; };
    competitor.autoRepeat = true;
    require(manager.addBinding(&window, std::move(competitor)) != 0,
            "competing repeat binding must register");
    const struct {
        Qt::Key horizontal;
        Qt::Key vertical;
        QPoint diagonal;
    } diagonals[] = {
        {Qt::Key_Left, Qt::Key_Up, QPoint(-1, -1)},
        {Qt::Key_Right, Qt::Key_Up, QPoint(1, -1)},
        {Qt::Key_Left, Qt::Key_Down, QPoint(-1, 1)},
        {Qt::Key_Right, Qt::Key_Down, QPoint(1, 1)},
    };
    for (const auto& item : diagonals) {
        for (const bool horizontalFirst : {true, false}) {
            const auto first = horizontalFirst ? item.horizontal : item.vertical;
            const auto second = horizontalFirst ? item.vertical : item.horizontal;
            moves.clear();
            sendKey(&window, QEvent::KeyPress, first);
            sendKey(&window, QEvent::KeyPress, second);
            sendKey(&window, QEvent::KeyPress, first, Qt::NoModifier, true);
            sendKey(&window, QEvent::KeyRelease, second, Qt::NoModifier, true);
            sendKey(&window, QEvent::KeyPress, second, Qt::NoModifier, true);
            require(moves.size() == 4 && moves.at(1) == item.diagonal &&
                        moves.at(2) == item.diagonal && moves.at(3) == item.diagonal,
                    "every diagonal must survive repeats of either key and synthetic releases");
            sendKey(&outside, QEvent::KeyRelease, first);
            sendKey(&window, QEvent::KeyPress, second, Qt::NoModifier, true);
            require(
                moves.size() == 5 &&
                    moves.constLast() ==
                        (horizontalFirst
                             ? (item.vertical == Qt::Key_Up ? QPoint(0, -1) : QPoint(0, 1))
                             : (item.horizontal == Qt::Key_Left ? QPoint(-1, 0) : QPoint(1, 0))),
                "only the surviving key may contribute after release");
            sendKey(&window, QEvent::KeyRelease, second);
        }
    }

    moves.clear();
    sendKey(&window, QEvent::KeyPress, Qt::Key_Left);
    sendKey(&window, QEvent::KeyPress, Qt::Key_A);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Left);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, true);
    require(moves.size() == 4 && moves.constLast() == QPoint(-1, -1),
            "a second alias must keep its direction held without increasing its speed");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_A);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, true);
    require(moves.size() == 5 && moves.constLast() == QPoint(0, -1),
            "releasing the final alias must remove that direction");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Up);

    moves.clear();
    sendKey(&window, QEvent::KeyPress, Qt::Key_Left);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up);
    competitorEnabled = true;
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, true);
    require(moves.size() == 3 && moves.constLast() == QPoint(-1, -1) && competingActivations == 0,
            "a higher-priority shortcut must not take over a held movement repeat");
    apply = false;
    require(sendKey(&window, QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier, true) &&
                moves.size() == 3 && competingActivations == 0,
            "a declined repeat must retain ownership of the held input sequence");
    apply = true;
    competitorEnabled = false;
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Left);
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Up);

    moves.clear();
    for (const auto key : {Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down})
        sendKey(&window, QEvent::KeyPress, key);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier, true);
    require(moves == QVector<QPoint>{QPoint(-1, 0), QPoint(0, -1)},
            "opposite directions must cancel independently on each axis");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Left);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier, true);
    require(moves.size() == 3 && moves.constLast() == QPoint(1, 0),
            "releasing an opposing direction must restore the remaining axis");

    const auto suspension = manager.suspendInput();
    manager.resumeInput(suspension);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up);
    require(moves.size() == 4 && moves.constLast() == QPoint(0, -1),
            "modal interruption must clear every held direction");
    QEvent deactivate(QEvent::ApplicationDeactivate);
    QCoreApplication::sendEvent(qApp, &deactivate);
    sendKey(&window, QEvent::KeyPress, Qt::Key_Right);
    require(moves.size() == 5 && moves.constLast() == QPoint(1, 0),
            "application deactivation must clear held cursor movement");
    sendKey(&window, QEvent::KeyRelease, Qt::Key_Right);

    apply = false;
    sendKey(&window, QEvent::KeyPress, Qt::Key_Left);
    apply = true;
    sendKey(&window, QEvent::KeyPress, Qt::Key_Up);
    require(moves.size() == 6 && moves.constLast() == QPoint(0, -1),
            "a declined movement press must not leave a phantom held direction");
    for (const auto& item : bindings) {
        sendKey(&window, QEvent::KeyRelease, item.key);
        sendKey(&window, QEvent::KeyRelease, item.alias);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication application(argc, argv);
    cursorMovementHoldsStackAndBalanceInput();
    removedScopesReleaseTheirLifetimeObservers();
    removedBindingsReleaseTheirLifetimeObservers();
    managerDestructionRetiresObserversBeforeItsState();
    windowCloseShortcutStaysWithinItsOwnSurface();
    fallbackRespectsContextualModifiers();
    standardCloseYieldsToLocalBindings();
    sharedShortcutDomainCanonicalizesIdentityAndDisplay();
    applicationEnterIdentityAndDispatchAreUnified();
    modifierAliasesRespectCommandAndRefreshSemantics();
    standaloneModifierTapIgnoresChordsAndInterruptions();
    pointerCaptureBlocksTapsOnlyWithinTheShortcutScope();
    standaloneControlHoldIsOptInAndReleases();
    canceledCloseDoesNotStealAnotherManagersFreshPress();
    releaseActivationOwnsTheWholeSequence();
    interruptedReleaseActivationNeverClosesLater();
    releaseActivationSurvivesToolbarFocusAndManagerDestruction();
    contextualCancellationDoesNotEscalateDuringTheSameHold();
    cancellationSurvivesBindingRemovalFromCallbacks();
    heldBindingsRequireCancellationAndHandleReentrantSuspension();
    interruptedInputLifecycleIsBalanced();
    finalResumeRecoversKeysObservedDuringSuspension();
    recoveredPressSurvivesCrossManagerFallthrough();
    localCommandsResolveOwnershipBeforeAvailability();
    priorityAndFallthroughAreDeterministic();
    heldActionsCancelInDispatchOrder();
    shiftedTabMatchesBacktabEvents();
    scopeRepeatUpdatesAndLifetimeAreEnforced();
    bindingsCanExplicitlyHandleTransientToolWindows();
    textGuardsLeaveInputUntouched();
    readOnlyTextSurfacesRemainCommandRoutable();
    textEditorAllowsOnlyNonEditingShortcuts();
    dispatchSurvivesBindingRemovalFromCallbacks();
    shortcutEligibilityCanDestroyTheManager();
    canvasFocusAdoptsOnlyConfiguredHeldKeys();
    adoptedKeypadHoldReleasesOnlyAtItsPosition();
    heldBindingsReleaseByTriggerKey();
    heldModifierParsingAndAdditionalModifiersAreScoped();
    physicalShortcutsIgnoreLayoutCharacters();
#ifdef Q_OS_WIN
    windowsRepeatFollowsThePhysicalPress();
#endif
    macPhysicalBindingsSurviveLogicalLayoutChanges();
    inputSuspensionBlocksDispatchAndClearsHeldState();
    modalWindowsIsolateShortcutScopes();
    aBlockedScopeCannotBorrowAnUnblockedScope();
    modalOpeningCancelsHeldAndDeferredActions();
    childWindowOwnershipFallbackKeepsToolbarScope();
    transientToolWindowOwnershipKeepsScope();
    lostKeyReleaseDoesNotSwallowTheNextPress();
    lostReleaseInAnotherWindowDoesNotSwallowTheNextPress();
    lostReleaseSurvivesShortcutManagerRecreation();
    return 0;
}
