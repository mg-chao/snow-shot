#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QApplication>
#include <QJsonArray>
#include <QTemporaryDir>

#include <cstdlib>
#include <iostream>

namespace {
namespace settings = snow_shot::presentation::settings;
namespace storage = snow_shot::storage;
namespace shortcuts = snow_shot::shortcuts;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void annotationShortcutsPersistValidateAndReset(const QString& configurationPath) {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    constexpr auto drawing = settings::SettingsLocalShortcutScope::Drawing;
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    const auto drawingDefaults = storage::DrawingShortcutSettings().allShortcuts();
    const auto undoDefault = backend.localShortcuts(screenshot, QStringLiteral("undo"));
    const auto redoDefault = backend.localShortcuts(screenshot, QStringLiteral("redo"));
    const QString cycleId = QStringLiteral("cycle_annotation_tool_options");
    const QString cycleKey = QStringLiteral("drawing_shortcuts/") + cycleId;
    const shortcuts::ShortcutBindingList tab{QStringLiteral("Tab")};
    const shortcuts::ShortcutBindingList customCycle{QStringLiteral("Alt+F9")};
    require(
        backend.localShortcuts(drawing, cycleId) == tab &&
            !backend.validateLocalShortcut(drawing, QStringLiteral("line"), tab.first())
                 .supported &&
            backend.applyLocalShortcuts(drawing, cycleId, customCycle),
        "Annotation cycling defaults to Tab, reserves it within Annotation, and can be remapped");

    for (const auto* id :
         {"line", "spotlight", "distance", "angle", "magnifier", "speech_bubble"}) {
        require(drawingDefaults.contains(QString::fromLatin1(id)) &&
                    backend.localShortcuts(drawing, QString::fromLatin1(id)).isEmpty(),
                "annotation tools without default shortcuts must start unassigned");
    }
    const shortcuts::ShortcutBindingList line{QStringLiteral("Ctrl+Alt+L"),
                                              QStringLiteral("Ctrl+Shift+L")};
    const shortcuts::ShortcutBindingList spotlight{QStringLiteral("Ctrl+Alt+S")};
    require(backend.applyLocalShortcuts(drawing, QStringLiteral("line"), line) &&
                backend.applyLocalShortcuts(drawing, QStringLiteral("spotlight"), spotlight),
            "all annotation tools must support custom bindings");
    require(!backend.validateLocalShortcut(drawing, QStringLiteral("spotlight"), line.first())
                    .supported &&
                !backend.applyLocalShortcuts(drawing, QStringLiteral("spotlight"), line) &&
                backend.localShortcuts(drawing, QStringLiteral("spotlight")) == spotlight,
            "new annotation tools must reject conflicting bindings without changing settings");
    require(storage::ApplicationStorage::instance().configuration().flushNow().success,
            "annotation shortcut settings must flush");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(shortcuts::shortcutBindingsFromJson(
                reloaded.value(QStringLiteral("drawing_shortcuts/line")), false) == line &&
                shortcuts::shortcutBindingsFromJson(
                    reloaded.value(QStringLiteral("drawing_shortcuts/spotlight")), false) ==
                    spotlight &&
                shortcuts::shortcutBindingsFromJson(reloaded.value(cycleKey), false) == customCycle,
            "new annotation shortcut settings must survive configuration reload");
    require(backend.applyLocalShortcuts(drawing, cycleId, {}) &&
                storage::ApplicationStorage::instance().configuration().flushNow().success,
            "the cycle binding can explicitly be cleared and saved");
    storage::ConfigurationStore afterClearing(configurationPath, true, true, 60000);
    require(afterClearing.value(cycleKey) == QJsonArray{},
            "reloading preserves the explicit unassigned choice");
    require(backend.applyLocalShortcuts(drawing, QStringLiteral("line"), {}) &&
                backend.localShortcuts(drawing, QStringLiteral("line")).isEmpty(),
            "configured annotation shortcuts must be clearable");

    const shortcuts::ShortcutBindingList undo{QStringLiteral("Ctrl+Alt+U")};
    const shortcuts::ShortcutBindingList redo{QStringLiteral("Ctrl+Alt+R")};
    require(backend.applyLocalShortcuts(screenshot, QStringLiteral("undo"), undo) &&
                backend.applyLocalShortcuts(screenshot, QStringLiteral("redo"), redo),
            "Undo and Redo must retain their existing configuration keys");
    require(backend.resetSection(settings::SettingsSectionReset::ScreenshotOtherShortcuts) &&
                backend.localShortcuts(screenshot, QStringLiteral("undo")) == undo &&
                backend.localShortcuts(screenshot, QStringLiteral("redo")) == redo &&
                backend.localShortcuts(drawing, QStringLiteral("spotlight")) == spotlight,
            "resetting Image Recognition must preserve Annotation shortcuts");
    const shortcuts::ShortcutBindingList recognition{QStringLiteral("Ctrl+Alt+O")};
    require(
        backend.applyLocalShortcuts(screenshot, QStringLiteral("text_recognition"), recognition) &&
            backend.resetSection(settings::SettingsSectionReset::DrawingShortcuts) &&
            storage::DrawingShortcutSettings().allShortcuts() == drawingDefaults &&
            backend.localShortcuts(screenshot, QStringLiteral("undo")) == undoDefault &&
            backend.localShortcuts(screenshot, QStringLiteral("redo")) == redoDefault &&
            backend.localShortcuts(screenshot, QStringLiteral("text_recognition")) == recognition,
        "resetting Annotation must restore every tool and history binding independently");
}

void canvasResetShortcutPersistsValidatesAndResets(const QString& configurationPath) {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    constexpr auto scope = settings::SettingsLocalShortcutScope::Drawing;
    const QString id = QStringLiteral("reset_canvas");
    const shortcuts::ShortcutBindingList defaults{QStringLiteral("Ctrl+Shift+Z")};
    require(backend.localShortcuts(scope, id) == defaults &&
                backend.validateLocalShortcut(scope, id, defaults.constFirst()).supported &&
                backend.applyLocalShortcuts(scope, id, defaults),
            "canvas reset must default to Ctrl+Shift+Z");
    const QString magnifierId = QStringLiteral("magnifier");
    const shortcuts::ShortcutBindingList magnifier{QStringLiteral("Ctrl+Alt+M")};
    require(
        backend.applyLocalShortcuts(scope, magnifierId, magnifier) &&
            !backend.validateLocalShortcut(scope, magnifierId, defaults.constFirst()).supported &&
            !backend.applyLocalShortcuts(scope, magnifierId, defaults) &&
            !backend.applyLocalShortcuts(scope, id, magnifier) &&
            backend.localShortcuts(scope, magnifierId) == magnifier &&
            backend.localShortcuts(scope, id) == defaults,
        "magnifier and canvas reset must coexist and reject collisions without mutations");
    require(
        backend.applyLocalShortcuts(scope, id, {}) &&
            backend.validateLocalShortcut(scope, magnifierId, defaults.constFirst()).supported &&
            backend.applyLocalShortcuts(scope, magnifierId, defaults),
        "clearing canvas reset must release Ctrl+Shift+Z for the magnifier");
    const auto conflict = backend.validateLocalShortcut(scope, id, defaults.constFirst());
    require(!conflict.supported &&
                conflict.failureReason ==
                    snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse &&
                conflict.conflictOwner ==
                    snow_shot::presentation::ShortcutConflictOwner{
                        QStringLiteral("drawing_shortcuts/magnifier")} &&
                !backend.applyLocalShortcuts(scope, id, defaults),
            "reassigning the shortcut must make the magnifier its new conflict owner");
    const shortcuts::ShortcutBindingList custom{QStringLiteral("Ctrl+Alt+Z"),
                                                QStringLiteral("Ctrl+F4")};
    require(backend.applyLocalShortcuts(scope, id, custom) &&
                backend.localShortcuts(scope, id) == custom,
            "canvas reset must support two custom shortcuts");
    require(!backend.applyLocalShortcuts(scope, id, {QStringLiteral("E")}) &&
                !backend.applyLocalShortcuts(scope, id, {QStringLiteral("Ctrl+C")}) &&
                !backend.applyLocalShortcuts(scope, id, {QStringLiteral("Ctrl+Z")}) &&
                !backend.applyLocalShortcuts(scope, id, {QStringLiteral("Ctrl+Y")}) &&
                backend.localShortcuts(scope, id) == custom,
            "canvas reset must reject conflicting and reserved shortcuts without mutations");
    require(storage::ApplicationStorage::instance().configuration().flushNow().success,
            "persist canvas reset shortcuts");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(
        shortcuts::shortcutBindingsFromJson(
            reloaded.value(QStringLiteral("drawing_shortcuts/reset_canvas")), false) == custom &&
            shortcuts::shortcutBindingsFromJson(
                reloaded.value(QStringLiteral("drawing_shortcuts/magnifier")), false) == defaults,
        "magnifier and canvas reset shortcuts must both survive configuration reload");
    require(backend.applyLocalShortcuts(scope, id, {}) &&
                backend.localShortcuts(scope, id).isEmpty(),
            "canvas reset shortcut must be disableable");
    require(backend.resetSection(settings::SettingsSectionReset::DrawingShortcuts) &&
                backend.localShortcuts(scope, id) == defaults &&
                backend.localShortcuts(scope, magnifierId).isEmpty(),
            "resetting Drawing shortcuts must restore both magnifier and canvas reset defaults");
}

void canvasResetShortcutCanMoveToScreenshotActions(const QString& configurationPath) {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    constexpr auto drawing = settings::SettingsLocalShortcutScope::Drawing;
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    const auto reset = QStringLiteral("reset_canvas");
    const auto redo = QStringLiteral("redo");
    const auto print = QStringLiteral("print");
    const shortcuts::ShortcutBinding binding{QStringLiteral("Ctrl+Shift+Z")};
    const auto redoDefault = backend.localShortcuts(screenshot, redo);
    const auto printDefault = backend.localShortcuts(screenshot, print);
    const auto conflict = backend.validateLocalShortcut(screenshot, redo, binding);
    require(!conflict.supported &&
                conflict.failureReason ==
                    snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse &&
                conflict.conflictOwner ==
                    snow_shot::presentation::ShortcutConflictOwner{
                        QStringLiteral("drawing_shortcuts/reset_canvas")} &&
                !backend.applyLocalShortcuts(screenshot, redo, {binding}),
            "Redo must identify Reset canvas as the current owner of Ctrl+Shift+Z");

    auto redoBindings = redoDefault;
    redoBindings.append(binding);
    require(backend.applyLocalShortcuts(drawing, reset, {}) &&
                backend.validateLocalShortcut(screenshot, redo, binding).supported &&
                backend.applyLocalShortcuts(screenshot, redo, redoBindings),
            "clearing Reset canvas must allow Ctrl+Shift+Z alongside the default Redo shortcut");
    require(!backend.applyLocalShortcuts(drawing, reset, {binding}) &&
                !backend.applyLocalShortcuts(screenshot, print, {binding}) &&
                backend.localShortcuts(screenshot, redo) == redoBindings,
            "a new Redo binding must reject conflicting drawing and screenshot assignments");
    require(storage::ApplicationStorage::instance().configuration().flushNow().success,
            "persist the reassigned Redo shortcut");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(reloaded.value(QStringLiteral("drawing_shortcuts/reset_canvas")) == QJsonArray{} &&
                shortcuts::shortcutBindingsFromJson(
                    reloaded.value(QStringLiteral("screenshot_shortcuts/redo")), false) ==
                    redoBindings,
            "reloading must preserve both Redo shortcuts and the cleared Reset canvas shortcut");

    require(backend.applyLocalShortcuts(screenshot, redo, redoDefault) &&
                backend.applyLocalShortcuts(screenshot, print, {binding}) &&
                !backend.applyLocalShortcuts(screenshot, print, {QStringLiteral("Ctrl+Z")}) &&
                backend.applyLocalShortcuts(screenshot, print, printDefault) &&
                backend.resetSection(settings::SettingsSectionReset::DrawingShortcuts),
            "other screenshot actions can use Ctrl+Shift+Z while Ctrl+Z stays reserved");
}

void modifiedCanvasShortcutsCanMoveBetweenScopes() {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    using Scope = settings::SettingsLocalShortcutScope;
    using Failure = snow_shot::presentation::GlobalShortcutFailureReason;
    using Owner = snow_shot::presentation::ShortcutConflictOwner;
    const auto line = QStringLiteral("line");
    const auto print = QStringLiteral("print");
    const auto originalPrint = backend.localShortcuts(Scope::Screenshot, print);
    const auto originalCopyId = QStringLiteral("copy_original_content");
    const auto originalCopy = backend.localShortcuts(Scope::PinToScreen, originalCopyId);
    require(backend.applyLocalShortcuts(Scope::PinToScreen, originalCopyId, {}),
            "release Ctrl+Shift+C for the cross-scope checks");
    for (const auto* text : {"Ctrl+Shift+C", "Ctrl+Alt+Z", "Ctrl+Alt+Shift+Z", "Ctrl+Meta+Z",
                             "Ctrl+F4", "Shift+F4", "Ctrl+Alt+F4"}) {
        const shortcuts::ShortcutBinding binding{QString::fromLatin1(text)};
        require(backend.applyLocalShortcuts(Scope::Drawing, line, {binding}),
                "a free modified shortcut must be assignable to a drawing tool");
        const auto conflict = backend.validateLocalShortcut(Scope::Screenshot, print, binding);
        require(conflict.failureReason == Failure::AlreadyInUse &&
                    conflict.conflictOwner == Owner{QStringLiteral("drawing_shortcuts/line")} &&
                    !backend.applyLocalShortcuts(Scope::Screenshot, print, {binding}) &&
                    backend.localShortcuts(Scope::Screenshot, print) == originalPrint,
                "a drawing binding must identify its owner and protect the screenshot setting");
        require(backend.applyLocalShortcuts(Scope::Drawing, line, {}) &&
                    backend.applyLocalShortcuts(Scope::Screenshot, print, {binding}),
                "clearing a drawing shortcut must release it for screenshot commands");
        const auto reverse = backend.validateLocalShortcut(Scope::Drawing, line, binding);
        require(reverse.failureReason == Failure::AlreadyInUse &&
                    reverse.conflictOwner == Owner{QStringLiteral("screenshot_shortcuts/print")} &&
                    !backend.applyLocalShortcuts(Scope::Drawing, line, {binding}) &&
                    backend.applyLocalShortcuts(Scope::Screenshot, print, originalPrint),
                "the screenshot binding must be the new owner until released");
    }

    shortcuts::ShortcutBinding alternateLegend{QStringLiteral("Ctrl+Shift+Q")};
    // The C position with a different printed legend on both supported platforms.
    alternateLegend.physicalKeys = {{shortcuts::ShortcutPlatform::Windows, 0x2e},
                                    {shortcuts::ShortcutPlatform::MacOS, 8}};
    const shortcuts::ShortcutBinding copy{QStringLiteral("Ctrl+Shift+C")};
    require(backend.applyLocalShortcuts(Scope::Drawing, line, {alternateLegend}) &&
                backend.validateLocalShortcut(Scope::Screenshot, print, copy).conflictOwner ==
                    Owner{QStringLiteral("drawing_shortcuts/line")} &&
                backend.applyLocalShortcuts(Scope::Drawing, line, {}),
            "exclusive bindings must follow the physical key across keyboard layouts");
    require(backend.applyLocalShortcuts(Scope::PinToScreen, originalCopyId, originalCopy) &&
                backend.validateLocalShortcut(Scope::Screenshot,
                                              QStringLiteral("text_recognition_copy"), copy)
                        .conflictOwner ==
                    Owner{QStringLiteral("pin_to_screen_shortcuts/copy_original_content")},
            "OCR copy must still respect the pinned Copy original content binding");

    for (const auto* text : {"Ctrl+C", "Ctrl+Z", "Esc", "Shift+Esc", "Backspace", "Ctrl+Backspace",
                             "Del", "Shift+Del", "F4", "Alt+F4", ",", "."}) {
        const shortcuts::ShortcutBinding binding{QString::fromLatin1(text)};
        require(backend.validateLocalShortcut(Scope::Screenshot, print, binding).failureReason ==
                        Failure::InvalidShortcut &&
                    backend.validateLocalShortcut(Scope::Drawing, line, binding).failureReason ==
                        Failure::InvalidShortcut,
                "fixed commands must remain reserved in both scopes");
    }
}

void resizeWindowCannotShareExclusiveEditorShortcuts() {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    using Scope = settings::SettingsLocalShortcutScope;
    using Failure = snow_shot::presentation::GlobalShortcutFailureReason;
    using Owner = snow_shot::presentation::ShortcutConflictOwner;
    const auto pin = Scope::PinToScreen;
    const auto resize = QStringLiteral("resize_window");
    const auto reset = QStringLiteral("reset_canvas");
    const auto savedResize = backend.localShortcuts(pin, resize);
    const shortcuts::ShortcutBinding chord{QStringLiteral("Ctrl+Shift+Z")};
    require(backend.validateLocalShortcut(pin, resize, {QStringLiteral("Ctrl+Y")}).supported,
            "Resize window can still share an ordinary shortcut with Redo");
    const auto conflict = backend.validateLocalShortcut(pin, resize, chord);
    require(conflict.failureReason == Failure::AlreadyInUse &&
                conflict.conflictOwner == Owner{QStringLiteral("drawing_shortcuts/reset_canvas")} &&
                !backend.applyLocalShortcuts(pin, resize, {chord}) &&
                backend.localShortcuts(pin, resize) == savedResize,
            "Resize window must reject the active Reset canvas shortcut without changing settings");

    require(backend.applyLocalShortcuts(Scope::Drawing, reset, {}) &&
                backend.applyLocalShortcuts(pin, resize, {chord}),
            "releasing Reset must allow Resize window to take its shortcut");
    const auto reject = [&](Scope scope, const QString& action) {
        const auto before = backend.localShortcuts(scope, action);
        const auto result = backend.validateLocalShortcut(scope, action, chord);
        require(result.failureReason == Failure::AlreadyInUse &&
                    result.conflictOwner ==
                        Owner{QStringLiteral("pin_to_screen_shortcuts/resize_window")} &&
                    !backend.applyLocalShortcuts(scope, action, {chord}) &&
                    backend.localShortcuts(scope, action) == before,
                "an editor command must not take an exclusive shortcut from Resize window");
    };
    reject(Scope::Drawing, reset);
    reject(Scope::Screenshot, QStringLiteral("redo"));
    reject(Scope::Screenshot, QStringLiteral("text_translation"));
    reject(Scope::Screenshot, QStringLiteral("print"));
    require(backend.validateLocalShortcut(Scope::Screenshot, QStringLiteral("pin_to_screen"), chord)
                .supported,
            "actions unavailable on pins may share the key");
    require(backend.applyLocalShortcuts(pin, resize, savedResize) &&
                backend.applyLocalShortcuts(Scope::Drawing, reset, {chord}),
            "releasing Resize window must allow Reset canvas to reclaim its shortcut");
}

void canvasResetCannotShareHistoryBindings() {
    const storage::ScreenshotShortcutSettings screenshot;
    const storage::DrawingShortcutSettings drawing;
    const auto reset = QStringLiteral("reset_canvas");
    const auto undo = QStringLiteral("undo");
    const auto redo = QStringLiteral("redo");
    const auto originalReset = drawing.shortcuts(reset);
    const auto originalRedo = screenshot.shortcuts(redo);
    const auto originalUndo = screenshot.shortcuts(undo);
    const shortcuts::ShortcutBindingList custom{QStringLiteral("F11")};
    require(!drawing.setShortcuts(reset, originalRedo) && screenshot.setShortcuts(redo, {}) &&
                drawing.setShortcuts(reset, originalRedo) &&
                !screenshot.setShortcuts(redo, originalRedo),
            "Ctrl+Y must be released before it moves between Redo and Reset canvas");
    require(screenshot.setShortcuts(undo, custom) && !drawing.setShortcuts(reset, custom) &&
                drawing.setShortcuts(QStringLiteral("line"), custom),
            "custom Undo may fall through to a tool but never to Reset canvas");
    require(drawing.setShortcuts(QStringLiteral("line"), {}) &&
                screenshot.setShortcuts(undo, originalUndo) &&
                drawing.setShortcuts(reset, custom) && !screenshot.setShortcuts(redo, custom) &&
                drawing.setShortcuts(reset, originalReset) &&
                screenshot.setShortcuts(redo, originalRedo),
            "a custom Reset canvas binding must block Redo until released");
}

void annotationResetRejectsHistoryCollisionsAtomically() {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    constexpr auto drawing = settings::SettingsLocalShortcutScope::Drawing;
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    const auto drawingDefaults = storage::DrawingShortcutSettings().allShortcuts();
    const auto undoDefault = backend.localShortcuts(screenshot, QStringLiteral("undo"));
    const auto redoDefault = backend.localShortcuts(screenshot, QStringLiteral("redo"));
    const shortcuts::ShortcutBindingList customUndo{QStringLiteral("Ctrl+Alt+U")};
    const shortcuts::ShortcutBindingList customLine{QStringLiteral("Ctrl+Alt+L")};
    require(backend.applyLocalShortcuts(drawing, QStringLiteral("line"), customLine) &&
                backend.applyLocalShortcuts(screenshot, QStringLiteral("undo"), customUndo) &&
                backend.applyLocalShortcuts(screenshot, QStringLiteral("redo"), {}) &&
                backend.applyLocalShortcuts(screenshot, QStringLiteral("text_recognition"),
                                            redoDefault),
            "configure a valid assignment that conflicts with the default Redo shortcut");

    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto before = configuration.snapshot();
    const auto revision = configuration.revision();
    int notifications = 0;
    const auto connection =
        QObject::connect(&configuration, &storage::ConfigurationStore::valueChanged, &backend,
                         [&](const QString&, const QJsonValue&) { ++notifications; });
    require(!backend.resetSection(settings::SettingsSectionReset::DrawingShortcuts),
            "Annotation reset must reject a default history shortcut used outside its section");
    require(configuration.snapshot() == before && configuration.revision() == revision &&
                notifications == 0,
            "rejected Annotation resets must preserve all scopes and emit no changes");
    QObject::disconnect(connection);

    const shortcuts::ShortcutBindingList customSave{QStringLiteral("Ctrl+Alt+F10")};
    require(backend.applyLocalShortcuts(screenshot, QStringLiteral("save_as_file"), customSave),
            "unrelated screenshot shortcuts must remain editable after a rejected reset");
    require(backend.applyLocalShortcuts(screenshot, QStringLiteral("text_recognition"), {}),
            "free the default Redo shortcut before retrying");
    auto expectedScreenshot = storage::ScreenshotShortcutSettings().allShortcuts();
    expectedScreenshot.insert(QStringLiteral("undo"), undoDefault);
    expectedScreenshot.insert(QStringLiteral("redo"), redoDefault);
    const auto retryRevision = configuration.revision();
    int retryNotifications = 0;
    const auto retryConnection = QObject::connect(
        &configuration, &storage::ConfigurationStore::valueChanged, &backend,
        [&](const QString&, const QJsonValue&) {
            ++retryNotifications;
            require(storage::DrawingShortcutSettings().allShortcuts() == drawingDefaults &&
                        storage::ScreenshotShortcutSettings().allShortcuts() == expectedScreenshot,
                    "reset observers must see every scope committed together");
        });
    require(backend.resetSection(settings::SettingsSectionReset::DrawingShortcuts) &&
                configuration.revision() == retryRevision + 1 && retryNotifications > 0 &&
                storage::DrawingShortcutSettings().allShortcuts() == drawingDefaults &&
                storage::ScreenshotShortcutSettings().allShortcuts() == expectedScreenshot,
            "retrying Annotation reset must restore defaults in one transaction");
    QObject::disconnect(retryConnection);
}

void screenshotSectionResetsRejectPreservedShortcutCollisions() {
    snow_shot::presentation::GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto original = configuration.snapshot();
    const auto drawingBefore = storage::DrawingShortcutSettings().allShortcuts();
    struct ResetScenario {
        settings::SettingsSectionReset reset;
        const char* restoredAction;
        const char* preservedAction;
    };
    const ResetScenario scenarios[] = {
        {settings::SettingsSectionReset::ScreenshotOtherShortcuts, "text_recognition", "redo"},
        {settings::SettingsSectionReset::SharedShortcuts, "save_as_file", "text_recognition"},
    };
    for (const auto& scenario : scenarios) {
        require(configuration.applySnapshot(original), "restore section reset fixture");
        const QString restored = QString::fromLatin1(scenario.restoredAction);
        const QString preserved = QString::fromLatin1(scenario.preservedAction);
        const auto defaultBindings = shortcuts::shortcutBindingsFromJson(
            storage::ConfigurationSchema::defaultValue(QStringLiteral("screenshot_shortcuts/") +
                                                       restored),
            true);
        const shortcuts::ShortcutBindingList custom{QStringLiteral("Ctrl+Alt+F12")};
        require(backend.applyLocalShortcuts(scope, restored, custom) &&
                    backend.applyLocalShortcuts(scope, preserved, defaultBindings),
                "configure a preserved shortcut that occupies another section's default");
        const auto before = configuration.snapshot();
        const auto revision = configuration.revision();
        require(!backend.resetSection(scenario.reset) && configuration.snapshot() == before &&
                    configuration.revision() == revision,
                "screenshot section resets must reject preserved collisions without mutations");
        require(backend.applyLocalShortcuts(scope, preserved, {}) &&
                    backend.resetSection(scenario.reset) &&
                    backend.localShortcuts(scope, restored) == defaultBindings &&
                    backend.localShortcuts(scope, preserved).isEmpty() &&
                    storage::DrawingShortcutSettings().allShortcuts() == drawingBefore,
                "section resets must succeed once the conflicting preserved binding is freed");
    }
    require(configuration.applySnapshot(original), "restore shortcut section reset assignments");
}

void localShortcutBatchesValidateEveryAffectedScope() {
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto original = configuration.snapshot();
    const QString lineKey = QStringLiteral("drawing_shortcuts/line");
    const auto validLine = QJsonArray{QStringLiteral("Ctrl+Alt+F11")};
    const auto reject = [&](const QMap<QString, QJsonValue>& values) {
        const auto before = configuration.snapshot();
        const auto revision = configuration.revision();
        require(!storage::setLocalShortcutValuesAtomic(values) &&
                    configuration.snapshot() == before && configuration.revision() == revision,
                "invalid local shortcut batches must reject every value without a commit");
    };
    reject({{lineKey, validLine},
            {QStringLiteral("screenshot_shortcuts/redo"), QJsonArray{QStringLiteral("Ctrl+Z")}}});
    reject({{lineKey, validLine},
            {QStringLiteral("screenshot_shortcuts/text_recognition"),
             configuration.value(QStringLiteral("screenshot_shortcuts/redo"))}});
    reject({{lineKey, configuration.value(QStringLiteral("drawing_shortcuts/shape"))},
            {QStringLiteral("screenshot_shortcuts/text_recognition"), validLine}});
    reject({{lineKey, validLine},
            {QStringLiteral("screen_recording_shortcuts/toggle_recording"),
             configuration.value(QStringLiteral("screen_recording_shortcuts/export"))}});
    reject({{lineKey, validLine},
            {QStringLiteral("pin_to_screen_shortcuts/resize_window"),
             configuration.value(QStringLiteral("screenshot_shortcuts/copy_to_clipboard"))}});
    reject({{lineKey, validLine}, {QStringLiteral("drawing_shortcuts/spotlight"), validLine}});
    reject({{lineKey, QJsonArray{QStringLiteral("Ctrl+C")}}});
    reject({{lineKey, QJsonArray{validLine.first(), QJsonObject{}}}});
    reject({{lineKey, QJsonArray{validLine.first(), validLine.first()}}});
    reject(
        {{lineKey, validLine}, {QStringLiteral("screenshot_shortcuts/text_recognition"), false}});
    reject({{lineKey, validLine}, {QStringLiteral("drawing_shortcuts/unsupported"), validLine}});
    reject({{lineKey, validLine}, {QStringLiteral("drawing/remember_last_used_tool"), true}});

    const QMap<QString, QJsonValue> values{
        {lineKey, validLine},
        {QStringLiteral("screenshot_shortcuts/text_recognition"), validLine},
        {QStringLiteral("screen_recording_shortcuts/export"), validLine},
        {QStringLiteral("pin_to_screen_shortcuts/next_frame"), validLine},
    };
    configuration.suspendWrites(true);
    reject(values);
    configuration.suspendWrites(false);
    const auto revision = configuration.revision();
    require(storage::setLocalShortcutValuesAtomic(values) &&
                configuration.revision() == revision + 1,
            "distinct scopes may share a shortcut and must commit together");
    const shortcuts::ShortcutBindingList expected{QStringLiteral("Ctrl+Alt+F11")};
    require(storage::DrawingShortcutSettings().shortcuts(QStringLiteral("line")) == expected &&
                storage::ScreenshotShortcutSettings().shortcuts(
                    QStringLiteral("text_recognition")) == expected &&
                storage::ScreenRecordingShortcutSettings().shortcuts(QStringLiteral("export")) ==
                    expected &&
                storage::PinToScreenShortcutSettings().shortcuts(QStringLiteral("next_frame")) ==
                    expected,
            "shared batch writes must normalize all scopes for their typed adapters");
    require(configuration.applySnapshot(original), "restore mixed shortcut batch assignments");
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir temporary;
    require(temporary.isValid(), "failed to create isolated annotation settings directory");
    auto& appStorage = storage::ApplicationStorage::instance();
    require(appStorage
                .initialize({temporary.filePath(QStringLiteral("bin")),
                             temporary.filePath(QStringLiteral("data")), 60000})
                .success,
            "failed to initialize isolated annotation settings");
    annotationShortcutsPersistValidateAndReset(
        temporary.filePath(QStringLiteral("data/config.json")));
    canvasResetShortcutPersistsValidatesAndResets(
        temporary.filePath(QStringLiteral("data/config.json")));
    canvasResetShortcutCanMoveToScreenshotActions(
        temporary.filePath(QStringLiteral("data/config.json")));
    modifiedCanvasShortcutsCanMoveBetweenScopes();
    resizeWindowCannotShareExclusiveEditorShortcuts();
    canvasResetCannotShareHistoryBindings();
    annotationResetRejectsHistoryCollisionsAtomically();
    screenshotSectionResetsRejectPreservedShortcutCollisions();
    localShortcutBatchesValidateEveryAffectedScope();
    appStorage.shutdown();
    return 0;
}
