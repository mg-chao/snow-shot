#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsregistry.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/cloudsyncconfiguration.h"
#include "snow_shot/storage/configurationschema.h"

#include <QApplication>
#include <QDir>
#include <QJsonArray>
#include <QKeySequence>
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
        std::exit(EXIT_FAILURE);
    }
}

void duplicateShortcutSharesOnlyHistoryContexts(settings::SettingsRuntimeSession& session,
                                                settings::BuiltInSettingsBackend& backend) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const QString id = QStringLiteral("duplicate_latest_region");
    const shortcuts::ShortcutBindingList defaultKeys{QStringLiteral("R")};
    require(session.localShortcuts(scope, id) == defaultKeys,
            "duplicate defaults must coexist with previous selection R");
    require(session.applyLocalShortcuts(scope, id, {QStringLiteral("Shift+R")}),
            "duplicate may share the next-selection shortcut");
    require(
        !session.validateLocalShortcut(scope, id, QStringLiteral("C")).supported &&
            !backend.applyLocalShortcuts(scope, id, {QStringLiteral("C")}) &&
            !storage::setLocalShortcutValuesAtomic({{QStringLiteral("screenshot_shortcuts/") + id,
                                                     QJsonArray{QStringLiteral("C")}}}) &&
            session.localShortcuts(scope, id) ==
                shortcuts::ShortcutBindingList{QStringLiteral("Shift+R")},
        "overlapping shortcut contexts still reject conflicting keys atomically");
    require(session.applyLocalShortcuts(scope, id, {}) &&
                session.reset(settings::SettingsSectionReset::ScreenshotEditorShortcuts) &&
                session.localShortcuts(scope, id) == defaultKeys,
            "reset restores contextual R without rejecting previous selection R");
}

void regionOperationShortcutsPersistValidateAndReset(settings::SettingsRuntimeSession& session,
                                                     const QString& configurationPath) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const QString add = QStringLiteral("add_screenshot_region");
    const QString subtract = QStringLiteral("subtract_screenshot_region");
    const shortcuts::ShortcutBindingList addKeys{QStringLiteral("F6"), QStringLiteral("F7")};
    const shortcuts::ShortcutBindingList subtractKeys{QStringLiteral("F8")};
    require(session.localShortcuts(scope, add).isEmpty() &&
                session.localShortcuts(scope, subtract).isEmpty(),
            "both region operation shortcuts must start unbound");
    require(session.applyLocalShortcuts(scope, add, addKeys),
            "the add region shortcut must accept two bindings");
    const auto prefix = QStringLiteral("screenshot_shortcuts/");
    const auto conflict = session.validateLocalShortcut(scope, subtract, addKeys.front());
    require(!conflict.supported &&
                conflict.conflictOwner ==
                    snow_shot::presentation::ShortcutConflictOwner{prefix + add} &&
                !session.applyLocalShortcuts(scope, subtract, addKeys) &&
                storage::ScreenshotShortcutSettings().shortcuts(subtract).isEmpty(),
            "region operation shortcuts must reject conflicting assignments before persistence");
    require(session.applyLocalShortcuts(scope, subtract, subtractKeys) &&
                storage::ApplicationStorage::instance().flushNow().success,
            "both region operation shortcuts must be saved");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(shortcuts::shortcutBindingsFromJson(reloaded.value(prefix + add), false) == addKeys &&
                shortcuts::shortcutBindingsFromJson(reloaded.value(prefix + subtract), false) ==
                    subtractKeys,
            "both region operation shortcuts must survive a configuration reload");
    require(session.applyLocalShortcuts(scope, add, {}) &&
                session.localShortcuts(scope, add).isEmpty() &&
                session.localShortcuts(scope, subtract) == subtractKeys &&
                session.applyLocalShortcuts(scope, add, addKeys) &&
                session.reset(settings::SettingsSectionReset::ScreenshotEditorShortcuts) &&
                session.localShortcuts(scope, add).isEmpty() &&
                session.localShortcuts(scope, subtract).isEmpty(),
            "region operation shortcuts can be cleared independently and reset to unbound");
}

void screenshotQuickActionShortcutsReset(settings::SettingsRuntimeSession& session) {
    using Action = snow_shot::presentation::GlobalShortcutAction;
    const shortcuts::ShortcutBinding removed{QStringLiteral("Ctrl+Alt+F8")};
    const shortcuts::ShortcutBindingList historyBinding{QStringLiteral("Ctrl+Alt+F12")};
    const auto* historyField = session.shortcutConflictField(Action::OpenCaptureHistory);
    require(
        historyField &&
            session.applyShortcuts(Action::OpenCaptureHistory, {removed, historyBinding.first()}) &&
            session.clearBinding(historyField->id, removed) &&
            !session.clearBinding(historyField->id, removed) &&
            session.shortcutState(Action::OpenCaptureHistory).shortcuts == historyBinding,
        "clearing a global conflict preserves the owner's other shortcut and rejects stale clears");
    require(session.reset(settings::SettingsSectionReset::OtherShortcuts) &&
                session.shortcutState(Action::OpenCaptureHistory).shortcuts == historyBinding,
            "Other reset must preserve the Screenshot history hotkey");
    require(
        session.applyShortcuts(Action::ScreenshotScrolling, {QStringLiteral("Ctrl+Alt+F9")}) &&
            session.applyShortcuts(Action::ScreenshotSave, {QStringLiteral("Ctrl+Alt+F10")}) &&
            session.applyShortcuts(Action::ScreenshotQuickSave, {QStringLiteral("Ctrl+Alt+F11")}),
        "customize optional screenshot hotkeys");
    require(session.reset(settings::SettingsSectionReset::ScreenshotShortcuts) &&
                session.shortcutState(Action::ScreenshotScrolling).shortcuts.isEmpty() &&
                session.shortcutState(Action::ScreenshotSave).shortcuts.isEmpty() &&
                session.shortcutState(Action::ScreenshotQuickSave).shortcuts.isEmpty() &&
                session.shortcutState(Action::OpenCaptureHistory).shortcuts.isEmpty(),
            "Screenshot reset clears optional hotkeys to their unset defaults");
    const auto& configuration = storage::ApplicationStorage::instance().configuration();
    require(configuration.value(QStringLiteral("global_shortcuts/screenshot_scrolling"))
                    .toArray()
                    .isEmpty() &&
                configuration.value(QStringLiteral("global_shortcuts/screenshot_save"))
                    .toArray()
                    .isEmpty() &&
                configuration.value(QStringLiteral("global_shortcuts/screenshot_quick_save"))
                    .toArray()
                    .isEmpty() &&
                configuration.value(QStringLiteral("global_shortcuts/open_capture_history"))
                    .toArray()
                    .isEmpty(),
            "Screenshot reset persists cleared optional hotkeys");
}

void globalResetReclaimsSavedShortcuts(settings::SettingsRuntimeSession& session) {
    using Action = snow_shot::presentation::GlobalShortcutAction;
    using Reset = settings::SettingsSectionReset;
    using Bindings = shortcuts::ShortcutBindingList;
    auto& store = storage::ApplicationStorage::instance().configuration();
    const auto screenshot = QStringLiteral("global_shortcuts/screenshot");
    const auto recording = QStringLiteral("global_shortcuts/screen_record");
    const auto openSettings = QStringLiteral("global_shortcuts/open_settings");
    const auto delay = QStringLiteral("screenshot/delay_seconds");
    const auto defaults = store.defaultValue(screenshot);
    auto alias = storage::ConfigurationSchema::shortcutBindings(screenshot, defaults).first();
#ifdef Q_OS_MACOS
    // The same native key can have a different label on another layout.
    alias.portableText = QStringLiteral("Meta+9");
#else
    alias.physicalKeys.insert(shortcuts::ShortcutPlatform::MacOS, 122);
#endif
    const Bindings retained{QStringLiteral("F8")};
    const auto reassigned = shortcuts::shortcutBindingsToJson({alias, retained.first()});
    QMap<QString, QJsonValue> assignments{
        {screenshot, QJsonArray{}}, {recording, reassigned}, {openSettings, defaults}, {delay, 7}};
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION && SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    const auto translate = QStringLiteral("global_shortcuts/translate_selected_text");
    const auto enabled = QStringLiteral("extended_features/translation_page_enabled");
    assignments.insert(translate, reassigned);
    assignments.insert(enabled, false);
#endif
    require(store.setValues(assignments), "seed several saved owners of the Screenshot default");
    QCoreApplication::processEvents();
    const auto before = store.snapshot();
    const auto revision = store.revision();
    QStringList displaced{QStringLiteral("previous-result")};
    store.suspendWrites(true);
    const bool rejected = !session.reset(Reset::ScreenshotShortcuts, &displaced);
    store.suspendWrites(false);
    require(rejected && displaced.isEmpty() && store.snapshot() == before &&
                store.revision() == revision,
            "a rejected reset must preserve every saved binding");

    QList<QStringList> batches;
    const auto connection =
        QObject::connect(&store, &storage::ConfigurationStore::valuesApplied, &session,
                         [&batches](const QStringList& keys) { batches.append(keys); });
    require(session.reset(Reset::ScreenshotShortcuts, &displaced),
            "reset the Screenshot shortcut section");
    QObject::disconnect(connection);
    const auto* field = session.shortcutConflictField(Action::ScreenRecord);
    require(store.revision() == revision + 1 && batches.size() == 1 &&
                batches.first().contains(screenshot) && batches.first().contains(recording) &&
                batches.first().contains(openSettings) && store.value(screenshot) == defaults &&
                store.value(openSettings) == QJsonArray{} &&
                store.value(delay) == store.defaultValue(delay) &&
                session.shortcutState(Action::ScreenRecord).shortcuts == retained && field &&
                displaced.count(field->id) == 1 &&
                session.state(field->id).acceptedValue.value<Bindings>() == retained &&
                session.state(field->id).draftValue.value<Bindings>() == retained,
            "one reset must reclaim every duplicate, keep F8 and immediately refresh recording");
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION && SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    require(store.shortcutBindings(translate) == retained && store.setValue(enabled, true) &&
                session.shortcutState(Action::TranslateSelectedText).shortcuts == retained &&
                store.setValue(enabled, false),
            "turning translation back on must not revive a conflicting shortcut");
#endif
    const auto pin = QStringLiteral("global_shortcuts/pin_clipboard_content");
    const auto pinDefault = store.defaultValue(pin);
    require(store.setValues({{pin, QJsonArray{}}, {screenshot, pinDefault}}) &&
                session.reset(Reset::GlobalPinToScreenShortcuts) &&
                store.value(pin) == pinDefault &&
                session.shortcutState(Action::Screenshot).shortcuts.isEmpty() &&
                store.shortcutBindings(recording) == retained,
            "Pin to screen must reclaim its default even from a higher priority action");
}

void copyShortcutReset(settings::SettingsRuntimeSession& session) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const QString id = QStringLiteral("copy_to_clipboard");
    const shortcuts::ShortcutBindingList defaults{QStringLiteral("Ctrl+C")};
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto before = configuration.snapshot();
    require(session.localShortcuts(scope, id) == defaults,
            "only Ctrl+C is configurable by default");
    for (const auto& enter : {QStringLiteral("Return"), QStringLiteral("Num+Enter")})
        require(!session.validateLocalShortcut(scope, id, enter).supported &&
                    !session.applyLocalShortcuts(scope, id, {enter}) &&
                    configuration.snapshot() == before,
                "both Enter keys are reserved for screenshot copy");
    for (const auto& value : {shortcuts::ShortcutBindingList{QStringLiteral("Alt+C")},
                              shortcuts::ShortcutBindingList{}}) {
        require(session.applyLocalShortcuts(scope, id, value) &&
                    session.localShortcuts(scope, id) == value,
                "screenshot copy must support custom keys and disabling");
        require(session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                    session.localShortcuts(scope, id) == defaults &&
                    configuration.snapshot() == before,
                "Shared reset must leave Enter outside the configurable keys");
    }
    const QString ocrCopy = QStringLiteral("text_recognition_copy");
    const shortcuts::ShortcutBindingList ocrCopyDefault{QStringLiteral("Shift+D")};
    const shortcuts::ShortcutBindingList customOcrCopy{QStringLiteral("F8")};
    require(session.localShortcuts(scope, ocrCopy) == ocrCopyDefault &&
                session.applyLocalShortcuts(scope, ocrCopy, customOcrCopy) &&
                session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                session.localShortcuts(scope, ocrCopy) == customOcrCopy &&
                session.reset(settings::SettingsSectionReset::ScreenshotOtherShortcuts) &&
                session.localShortcuts(scope, ocrCopy) == ocrCopyDefault,
            "the shared OCR copy binding defaults to Shift+D and resets from Image recognition");
}

void sharedOcrShortcutsRespectPinCommands(settings::SettingsRuntimeSession& session,
                                          settings::BuiltInSettingsBackend& backend) {
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    constexpr auto pinned = settings::SettingsLocalShortcutScope::PinToScreen;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto original = configuration.snapshot();
    const auto onTop = QStringLiteral("always_on_top");
    const storage::PinToScreenShortcutSettings pinSettings;
    const auto pinKey = QStringLiteral("pin_to_screen_shortcuts/") + onTop;
    const auto f8 = QStringLiteral("F8");
    const auto f9 = QStringLiteral("F9");
    const auto f10 = QStringLiteral("F10");
    for (const auto& ocr :
         {QStringLiteral("text_recognition"), QStringLiteral("text_recognition_copy")}) {
        const auto sharedKey = QStringLiteral("screenshot_shortcuts/") + ocr;
        require(backend.applyLocalShortcuts(pinned, onTop, {f9}),
                "install the dedicated pin command");
        const auto conflict = backend.validateLocalShortcut(screenshot, ocr, f9);
        require(!conflict.supported &&
                    conflict.conflictOwner ==
                        snow_shot::presentation::ShortcutConflictOwner{pinKey} &&
                    !backend.applyLocalShortcuts(screenshot, ocr, {f9}),
                "shared OCR validation identifies the dedicated pin command that owns the key");
        require(backend.applyLocalShortcuts(screenshot, ocr, {f8}) &&
                    !backend.validateLocalShortcut(pinned, onTop, f8).supported &&
                    !storage::setLocalShortcutValuesAtomic({{pinKey, QJsonArray{f8}}}) &&
                    backend.localShortcuts(pinned, onTop) == shortcuts::ShortcutBindingList{f9},
                "assigning a shared OCR shortcut to a pin command is rejected atomically");
        require(storage::setLocalShortcutValuesAtomic(
                    {{sharedKey, QJsonArray{f9}}, {pinKey, QJsonArray{f8, f10}}}) &&
                    backend.applyLocalShortcuts(pinned, QStringLiteral("next_frame"), {f9}),
                "a cross-scope swap is atomic and animated pins can reuse the static OCR key");
        require(
            configuration.setValues({{sharedKey, QJsonArray{f8, f9}}}) &&
                backend.localShortcuts(screenshot, ocr) == shortcuts::ShortcutBindingList{f8, f9} &&
                pinSettings.activeShortcuts(storage::PinnedShortcutMode::View).window.value(ocr) ==
                    shortcuts::ShortcutBindingList{f9},
            "older profiles retain both screenshot keys and prioritize dedicated commands on pins");
        const auto* owner = session.shortcutConflictField(conflict.conflictOwner);
        require(
            owner && session.clearBinding(owner->id, f8) &&
                backend.localShortcuts(pinned, onTop) == shortcuts::ShortcutBindingList{f10} &&
                pinSettings.activeShortcuts(storage::PinnedShortcutMode::View).window.value(ocr) ==
                    shortcuts::ShortcutBindingList{f8, f9},
            "clearing a local conflict preserves the pin command's other shortcut");
        require(configuration.applySnapshot(original), "restore shortcut settings");
    }
}

void unmappedShortcutIsInvalid(settings::BuiltInSettingsBackend& backend) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const auto action = QStringLiteral("move_tool");
    const auto key = QStringLiteral("screenshot_shortcuts/move_tool");
    const shortcuts::ShortcutBinding unmapped{QString(QChar(0x00d6))};
    const auto before = storage::ApplicationStorage::instance().configuration().snapshot();
    const auto validation = backend.validateLocalShortcut(scope, action, unmapped);
    require(!validation.supported &&
                validation.failureReason ==
                    snow_shot::presentation::GlobalShortcutFailureReason::InvalidShortcut,
            "an unrecorded key with no physical position must be reported as invalid");
    const auto values = shortcuts::shortcutBindingsToJson({unmapped});
    require(!backend.applyLocalShortcuts(scope, action, {unmapped}) &&
                !storage::setLocalShortcutValuesAtomic({{key, values}}) &&
                !storage::cloudSettingShortcutChangesValid(before, {{key, values}}) &&
                storage::ApplicationStorage::instance().configuration().snapshot() == before,
            "settings and cloud writes must reject unmappable portable-only shortcuts");
}

void ocrCopyRejectsSelectAll(settings::BuiltInSettingsBackend& backend) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const auto action = QStringLiteral("text_recognition_copy");
    const auto key = QStringLiteral("screenshot_shortcuts/text_recognition_copy");
    const auto before = storage::ApplicationStorage::instance().configuration().snapshot();
    const auto original = backend.localShortcuts(scope, action);
    const auto reserved = QKeySequence::keyBindings(QKeySequence::SelectAll);
    require(!reserved.isEmpty(), "the platform has a Select All shortcut");
    for (const auto& sequence : reserved) {
        const auto binding =
            shortcuts::bindingFromPortableText(sequence.toString(QKeySequence::PortableText));
        const auto validation = backend.validateLocalShortcut(scope, action, binding);
        require(!binding.portableText.isEmpty() && !validation.supported &&
                    validation.failureReason ==
                        snow_shot::presentation::GlobalShortcutFailureReason::InvalidShortcut,
                "settings reject the fixed select-current-screen key for OCR copy");
        require(!storage::ScreenshotShortcutSettings().setShortcuts(action, {binding}) &&
                    !storage::cloudSettingShortcutChangesValid(
                        before, {{key, shortcuts::shortcutBindingsToJson({binding})}}) &&
                    backend.localShortcuts(scope, action) == original,
                "local writes and cloud sync reject reserved OCR copy shortcuts");
    }
}

void printShortcutsReset(settings::SettingsRuntimeSession& session) {
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const shortcuts::ShortcutBindingList defaults{QStringLiteral("Ctrl+P")};
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    constexpr auto reset = settings::SettingsSectionReset::SharedShortcuts;
    const auto before = configuration.snapshot();
    require(session.localShortcuts(scope, QStringLiteral("print")) == defaults,
            "print shortcuts must initially default to Ctrl+P");
    for (const auto& value : {shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F11"),
                                                             QStringLiteral("Ctrl+Alt+F12")},
                              shortcuts::ShortcutBindingList{}}) {
        require(session.applyLocalShortcuts(scope, QStringLiteral("print"), value) &&
                    session.localShortcuts(scope, QStringLiteral("print")) == value,
                "print shortcuts must support custom keys and disabling");
        require(session.reset(reset) &&
                    session.localShortcuts(scope, QStringLiteral("print")) == defaults &&
                    configuration.snapshot() == before,
                "reset must restore customized and disabled print shortcuts to Ctrl+P");
    }
}

void openInAnotherAppShortcuts(settings::SettingsRuntimeSession& session,
                               const QString& configurationPath) {
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    constexpr auto pinned = settings::SettingsLocalShortcutScope::PinToScreen;
    const QString id = QStringLiteral("open_in_another_app");
    const shortcuts::ShortcutBindingList binding{QStringLiteral("F8")};
    const auto onTop = QStringLiteral("always_on_top");
    require(session.localShortcuts(screenshot, id).isEmpty() &&
                session.applyLocalShortcuts(screenshot, id, binding) &&
                !session.validateLocalShortcut(screenshot, QStringLiteral("print"), binding.first())
                     .supported &&
                !session.applyLocalShortcuts(pinned, onTop, binding) &&
                storage::ApplicationStorage::instance().configuration().flushNow().success,
            "a shared binding blocks both shared and pinned conflicts");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(shortcuts::shortcutBindingsFromJson(
                reloaded.value(QStringLiteral("screenshot_shortcuts/") + id), false) == binding &&
                !reloaded.snapshot().contains(QStringLiteral("pin_to_screen_shortcuts/") + id) &&
                storage::PinToScreenShortcutSettings()
                        .activeShortcuts(storage::PinnedShortcutMode::View)
                        .window.value(id) == binding,
            "Open in another app has one binding on disk and on pins");
    require(session.reset(settings::SettingsSectionReset::ScreenshotEditorShortcuts) &&
                session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                session.localShortcuts(screenshot, id) == binding &&
                session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                session.localShortcuts(screenshot, id).isEmpty(),
            "only Shared reset clears the Open in another app shortcut");
    const auto print = QStringLiteral("print");
    const auto quick = QStringLiteral("quick_save");
    const auto next = QStringLiteral("next_frame");
    require(session.applyLocalShortcuts(pinned, onTop, binding) &&
                session.applyLocalShortcuts(screenshot, QStringLiteral("pin_to_screen"), binding) &&
                session.reset(settings::SettingsSectionReset::SharedShortcuts),
            "Pin to screen can share a key with commands exclusive to pinned windows");
    require(!session.applyLocalShortcuts(screenshot, print, binding) &&
                session.applyLocalShortcuts(screenshot, print, {}) &&
                session.applyLocalShortcuts(pinned, onTop, {QStringLiteral("Ctrl+P")}) &&
                !session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                session.localShortcuts(screenshot, print).isEmpty() &&
                session.applyLocalShortcuts(pinned, next, binding) &&
                !session.applyLocalShortcuts(screenshot, print, binding) &&
                !session.applyLocalShortcuts(screenshot, quick, binding) &&
                session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                session.reset(settings::SettingsSectionReset::SharedShortcuts),
            "pin conflicts block shared edits and resets including Quick save during playback");
}

void selectionTypeShortcutsPersistValidateAndReset(settings::SettingsRuntimeSession& session,
                                                   settings::BuiltInSettingsBackend& backend,
                                                   const QString& configurationPath) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const QStringList ids{QStringLiteral("next_selection_type"),
                          QStringLiteral("previous_selection_type")};
#ifdef Q_OS_MACOS
    const QStringList expectedDefaults{QStringLiteral("Meta+Tab"),
                                       QStringLiteral("Meta+Shift+Tab")};
#else
    const QStringList expectedDefaults{QStringLiteral("Ctrl+Tab"),
                                       QStringLiteral("Ctrl+Shift+Tab")};
#endif
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    for (int index = 0; index < ids.size(); ++index) {
        const QString& id = ids.at(index);
        const auto defaults = session.localShortcuts(scope, id);
        require(defaults.size() == 1 &&
                    defaults.constFirst().portableText == expectedDefaults.at(index),
                "selection-type shortcuts must expose the platform's Control+Tab defaults");
#ifdef Q_OS_MACOS
        require(shortcuts::macVirtualKeyForBinding(defaults.constFirst()) == 48 &&
                    shortcuts::resolveShortcut(defaults.constFirst())
                        .modifiers.testFlag(Qt::MetaModifier),
                "macOS selection-type defaults must use physical Control and Tab");
#endif
        shortcuts::ShortcutBindingList custom{QStringLiteral("G"), QStringLiteral("Ctrl+Alt+G")};
#ifdef Q_OS_MACOS
        custom.first().physicalKeys.insert(shortcuts::ShortcutPlatform::MacOS, 5);
#endif
        require(session.applyLocalShortcuts(scope, id, custom) &&
                    session.localShortcuts(scope, id) == custom,
                "both cycling directions must support two custom shortcuts");
        const auto otherDefaults = session.localShortcuts(scope, ids.at(1 - index));
        require(!session.validateLocalShortcut(scope, id, otherDefaults.constFirst()).supported &&
                    !backend.applyLocalShortcuts(scope, id, otherDefaults) &&
                    !backend.applyLocalShortcuts(scope, id, {QStringLiteral("C")}) &&
                    !backend.applyLocalShortcuts(scope, id, {QStringLiteral("Backspace")}) &&
                    session.localShortcuts(scope, id) == custom,
                "conflicting and reserved cycling shortcuts must preserve the existing settings");
        require(configuration.flushNow().success, "persist custom selection-type shortcuts");
        storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
        require(shortcuts::shortcutBindingsFromJson(
                    reloaded.value(QStringLiteral("screenshot_shortcuts/") + id), true) == custom,
                "custom selection-type shortcuts must survive configuration reload");
        require(session.applyLocalShortcuts(scope, id, {}) &&
                    session.localShortcuts(scope, id).isEmpty(),
                "clearing a selection-type shortcut must disable that direction");
        require(session.reset(settings::SettingsSectionReset::ScreenshotEditorShortcuts) &&
                    session.localShortcuts(scope, id) == defaults,
                "reset must restore the platform's selection-type shortcut defaults");
    }
}

void pinWindowShortcutPersistsValidatesAndResets(settings::SettingsRuntimeSession& session,
                                                 const QString& configurationPath) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    const QString id = QStringLiteral("pin_window_to_screen");
    const QString fieldId = QStringLiteral("screenshot-shortcut.") + id;
    const shortcuts::ShortcutBindingList defaults{QStringLiteral("Alt+W")};
    const shortcuts::ShortcutBindingList custom{QStringLiteral("Ctrl+Alt+F11"),
                                                QStringLiteral("Ctrl+Alt+F12")};
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto before = configuration.snapshot();
    const auto* field = settings::builtInSettingsRegistry().field(fieldId);
    require(field && field->configurationKey == QStringLiteral("screenshot_shortcuts/") + id &&
                field->definition->title.translated() == QStringLiteral("Pin window to screen") &&
                field->reset == settings::SettingsSectionReset::ScreenshotEditorShortcuts,
            "window pin must have a labeled, resettable setting in the screenshot shortcuts");
    require(session.localShortcuts(scope, id) == defaults &&
                storage::ScreenshotShortcutSettings().allShortcuts().contains(id),
            "Pin Window to Screen must expose Alt+W as its default screenshot shortcut");
    require(
        !session.validateLocalShortcut(scope, QStringLiteral("pin_to_screen"),
                                       defaults.constFirst())
                .supported &&
            !session.applyLocalShortcuts(scope, id, {QStringLiteral("Ctrl+F")}) &&
            session.state(fieldId).phase == settings::SettingsWritePhase::Rejected &&
            storage::ScreenshotShortcutSettings().shortcuts(id) == defaults,
        "the two pin actions must reject conflicting shortcuts without changing stored bindings");
    require(session.discard(fieldId) && session.localShortcuts(scope, id) == defaults,
            "discarding a rejected window pin shortcut must restore its accepted binding");
    require(session.applyLocalShortcuts(scope, id, custom) &&
                session.localShortcuts(scope, id) == custom && configuration.flushNow().success,
            "Pin Window to Screen must support two persistent custom shortcuts");
    storage::ConfigurationStore reloaded(configurationPath, true, true, 60000);
    require(shortcuts::shortcutBindingsFromJson(
                reloaded.value(QStringLiteral("screenshot_shortcuts/") + id), false) == custom,
            "custom window pin shortcuts must survive configuration reload");
    for (const auto& value : {custom, shortcuts::ShortcutBindingList{}}) {
        require(session.applyLocalShortcuts(scope, id, value) &&
                    session.localShortcuts(scope, id) == value,
                "Pin Window to Screen must support customization and disabling");
        require(session.reset(settings::SettingsSectionReset::ScreenshotEditorShortcuts) &&
                    session.localShortcuts(scope, id) == defaults &&
                    configuration.snapshot() == before,
                "reset must restore customized and disabled window pin shortcuts to Alt+W");
    }
}

void allLocalShortcutSectionsReset(settings::SettingsRuntimeSession& session) {
    const auto& registry = settings::builtInSettingsRegistry();
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    for (const auto reset : {settings::SettingsSectionReset::SharedShortcuts,
                             settings::SettingsSectionReset::ScreenshotEditorShortcuts,
                             settings::SettingsSectionReset::ScreenshotOtherShortcuts,
                             settings::SettingsSectionReset::DrawingShortcuts,
                             settings::SettingsSectionReset::PinToScreenShortcuts,
                             settings::SettingsSectionReset::ScreenRecordingShortcuts}) {
        // Disabled siblings make preservation observable across scopes and the
        // screenshot bindings shared by Screenshot, Annotation, and Image Recognition.
        for (const auto& field : registry.fields()) {
            if (field.kind != settings::SettingsFieldKind::LocalShortcut) {
                continue;
            }
            const auto& local =
                std::get<settings::SettingsLocalShortcutDefinition>(field.definition->payload);
            require(session.applyLocalShortcuts(local.scope, local.shortcutId, {}),
                    "disable local shortcuts before checking section isolation");
        }
        const auto& indexes = registry.fieldsForReset(reset);
        require(!indexes.isEmpty(), "every local shortcut reset section must have fields");
        auto expected = configuration.snapshot();
        for (const int index : indexes) {
            const auto& field = registry.fields().at(index);
            require(field.kind == settings::SettingsFieldKind::LocalShortcut,
                    "application shortcut sections must contain local shortcut fields");
            const auto normalized = storage::ConfigurationSchema::normalize(
                field.configurationKey,
                storage::ConfigurationSchema::defaultValue(field.configurationKey));
            require(normalized.valid, "local shortcut defaults must be valid");
            expected.insert(field.configurationKey, normalized.value);
        }
        for (const int index : indexes) {
            const auto& field = registry.fields().at(index);
            const auto& local =
                std::get<settings::SettingsLocalShortcutDefinition>(field.definition->payload);
            for (const auto& value :
                 {shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F11"),
                                                 QStringLiteral("Ctrl+Alt+F12")},
                  shortcuts::ShortcutBindingList{}}) {
                require(session.applyLocalShortcuts(local.scope, local.shortcutId, value),
                        qPrintable(QStringLiteral("customize local shortcut: %1").arg(field.id)));
                require(session.reset(reset) && configuration.snapshot() == expected,
                        qPrintable(QStringLiteral("reset entire section and preserve siblings: %1")
                                       .arg(field.id)));
                for (const int resetIndex : indexes) {
                    const auto& resetField = registry.fields().at(resetIndex);
                    const auto& resetLocal = std::get<settings::SettingsLocalShortcutDefinition>(
                        resetField.definition->payload);
                    const auto bindings = shortcuts::shortcutBindingsFromJson(
                        expected.value(resetField.configurationKey),
                        resetLocal.scope == settings::SettingsLocalShortcutScope::Screenshot, 2,
                        nullptr, nullptr, resetLocal.shortcutId == QStringLiteral("toggle_guides"));
                    require(session.localShortcuts(resetLocal.scope, resetLocal.shortcutId) ==
                                    bindings &&
                                session.state(resetField.id).phase ==
                                    settings::SettingsWritePhase::Clean,
                            "reset must refresh every shortcut field in the runtime session");
                }
            }
        }
    }
}

void conflictingResetRemainsAtomic(settings::SettingsRuntimeSession& session) {
    constexpr auto scope = settings::SettingsLocalShortcutScope::Screenshot;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    require(
        session.applyLocalShortcuts(scope, QStringLiteral("print"), {}) &&
            session.applyLocalShortcuts(scope, QStringLiteral("undo"), {QStringLiteral("Ctrl+P")}),
        "assign print's default key to an Annotation shortcut in the screenshot scope");
    const auto before = configuration.snapshot();
    require(!session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                configuration.snapshot() == before,
            "a conflicting section reset must reject the entire write and preserve siblings");
    require(session.reset(settings::SettingsSectionReset::DrawingShortcuts) &&
                session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                session.localShortcuts(scope, QStringLiteral("print")) ==
                    shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+P")},
            "print reset must succeed after resetting the conflicting sibling section");
}

void annotationResetPreservesPrintShortcut(settings::SettingsRuntimeSession& session) {
    constexpr auto screenshot = settings::SettingsLocalShortcutScope::Screenshot;
    constexpr auto drawing = settings::SettingsLocalShortcutScope::Drawing;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto redoDefault = session.localShortcuts(screenshot, QStringLiteral("redo"));
    require(session.applyLocalShortcuts(screenshot, QStringLiteral("redo"), {}) &&
                session.applyLocalShortcuts(screenshot, QStringLiteral("print"), redoDefault) &&
                session.applyLocalShortcuts(drawing, QStringLiteral("line"),
                                            {QStringLiteral("Ctrl+Alt+F10")}),
            "assign Redo's default to Print while customizing an Annotation tool");
    const auto before = configuration.snapshot();
    const auto revision = configuration.revision();
    int notifications = 0;
    const auto connection =
        QObject::connect(&configuration, &storage::ConfigurationStore::valueChanged, &session,
                         [&](const QString&, const QJsonValue&) { ++notifications; });
    require(!session.reset(settings::SettingsSectionReset::DrawingShortcuts) &&
                configuration.snapshot() == before && configuration.revision() == revision &&
                notifications == 0,
            "a Print collision must reject the Annotation reset across both shortcut scopes");
    QObject::disconnect(connection);
    require(session.reset(settings::SettingsSectionReset::SharedShortcuts) &&
                session.localShortcuts(screenshot, QStringLiteral("redo")).isEmpty() &&
                session.localShortcuts(drawing, QStringLiteral("line")) ==
                    shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F10")},
            "resetting Print must preserve both scopes of the Annotation section");
    require(session.reset(settings::SettingsSectionReset::DrawingShortcuts) &&
                session.localShortcuts(screenshot, QStringLiteral("redo")) == redoDefault &&
                session.localShortcuts(screenshot, QStringLiteral("print")) ==
                    shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+P")},
            "Annotation reset must restore Redo and preserve Print once its default is freed");
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir temporary;
    require(temporary.isValid(), "create isolated local shortcut settings directory");
    auto& applicationStorage = storage::ApplicationStorage::instance();
    const storage::StorageInitializationOptions options{temporary.filePath(QStringLiteral("bin")),
                                                        temporary.path(), 60000};
    require(applicationStorage.initialize(options).success,
            "initialize local shortcut settings storage");
    {
        snow_shot::presentation::GlobalShortcutManager manager;
        settings::BuiltInSettingsBackend backend(manager);
        settings::SettingsRuntimeSession session(settings::builtInSettingsRegistry(), backend);
        duplicateShortcutSharesOnlyHistoryContexts(session, backend);
        regionOperationShortcutsPersistValidateAndReset(
            session, QDir(applicationStorage.configurationDirectory())
                         .filePath(QStringLiteral("config.json")));
        screenshotQuickActionShortcutsReset(session);
        globalResetReclaimsSavedShortcuts(session);
        copyShortcutReset(session);
        sharedOcrShortcutsRespectPinCommands(session, backend);
        unmappedShortcutIsInvalid(backend);
        ocrCopyRejectsSelectAll(backend);
        printShortcutsReset(session);
        openInAnotherAppShortcuts(session, QDir(applicationStorage.configurationDirectory())
                                               .filePath(QStringLiteral("config.json")));
        selectionTypeShortcutsPersistValidateAndReset(
            session, backend,
            QDir(applicationStorage.configurationDirectory())
                .filePath(QStringLiteral("config.json")));
        pinWindowShortcutPersistsValidatesAndResets(
            session, QDir(applicationStorage.configurationDirectory())
                         .filePath(QStringLiteral("config.json")));
        allLocalShortcutSectionsReset(session);
        conflictingResetRemainsAtomic(session);
        annotationResetPreservesPrintShortcut(session);
    }
    const auto expected = applicationStorage.configuration().snapshot();
    require(applicationStorage.flushNow().success, "persist reset local shortcut settings");
    applicationStorage.shutdown();
    require(applicationStorage.initialize(options).success &&
                applicationStorage.configuration().snapshot() == expected,
            "reset shortcuts and preserved siblings must survive restart");
    applicationStorage.shutdown();
    return 0;
}
