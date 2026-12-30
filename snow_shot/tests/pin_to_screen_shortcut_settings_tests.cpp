#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QApplication>
#include <QDir>
#include <QTemporaryDir>

#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    namespace mouse = snow_shot::mouse;
    namespace storage = snow_shot::storage;
    namespace settings = snow_shot::presentation::settings;
    QTemporaryDir temporary;
    require(temporary.isValid(), "create pinned shortcut settings directory");
    auto& applicationStorage = storage::ApplicationStorage::instance();
    const QString executable = QDir(temporary.path()).filePath(QStringLiteral("bin"));
    require(applicationStorage.initialize({executable, temporary.path(), 60000}).success,
            "initialize pinned shortcut settings storage");
    const storage::PinToScreenShortcutSettings pinned;
    const auto defaults = pinned.allShortcuts();
    const QStringList unassignedShortcuts{QStringLiteral("copy_to_clipboard_and_close"),
                                          QStringLiteral("copy_text_to_clipboard"),
                                          QStringLiteral("split_image"),
                                          QStringLiteral("image_compression"),
                                          QStringLiteral("apply_crop"),
                                          QStringLiteral("cancel_crop"),
                                          QStringLiteral("show_all_windows"),
                                          QStringLiteral("hide_other_windows"),
                                          QStringLiteral("close_other_windows"),
                                          QStringLiteral("close_all_windows")};
    const std::pair<mouse::Action, mouse::Binding> menuGestures[] = {
        {mouse::Action::Lock, {mouse::Kind::Click, Qt::BackButton}},
        {mouse::Action::ClickThrough, {mouse::Kind::DoubleClick, Qt::ForwardButton}},
        {mouse::Action::ApplyCrop, {mouse::Kind::Click, Qt::BackButton, Qt::ControlModifier}},
        {mouse::Action::CancelCrop,
         {mouse::Kind::DoubleClick, Qt::ForwardButton, Qt::ControlModifier}},
        {mouse::Action::ShowAllWindows, {mouse::Kind::Click, Qt::BackButton, Qt::ShiftModifier}},
        {mouse::Action::HideOtherWindows,
         {mouse::Kind::Click, Qt::ForwardButton, Qt::ShiftModifier}},
        {mouse::Action::CloseOtherWindows, {mouse::Kind::Click, Qt::BackButton, Qt::AltModifier}},
        {mouse::Action::CloseAllWindows, {mouse::Kind::Click, Qt::ForwardButton, Qt::AltModifier}},
    };
    const auto customShortcut = [](qsizetype index) {
        return snow_shot::shortcuts::ShortcutBindingList{
            QStringLiteral("Ctrl+Alt+Shift+F%1").arg(index + 1)};
    };

    require(pinned.shortcuts(QStringLiteral("toggle_playback")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Space")} &&
                pinned.shortcuts(QStringLiteral("drawing_mode")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Space")},
            "mutually exclusive annotation and playback must both default to Space");
    for (const QString& id :
         {QStringLiteral("next_frame"), QStringLiteral("previous_frame"),
          QStringLiteral("decrease_playback_speed"), QStringLiteral("increase_playback_speed"),
          QStringLiteral("reset_playback_speed")})
        require(pinned.shortcuts(id).isEmpty(), "other playback shortcuts start unassigned");
    require(pinned.shortcuts(QStringLiteral("toggle_lock")) ==
                snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("L")},
            "lock must default to L");
    require(pinned.shortcuts(QStringLiteral("show_shadow")) ==
                snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Y")},
            "show shadow must default to Y");
    using Context = snow_shot::shortcuts::LocalShortcutContext;
    const auto view = pinned.windowShortcuts(Context::PinnedView);
    const auto edit = pinned.windowShortcuts(Context::PinnedEditing);
    const auto playback = pinned.windowShortcuts(Context::PinnedPlayback);
    require(view.contains(QStringLiteral("drawing_mode")) &&
                !view.contains(QStringLiteral("toggle_playback")) &&
                !view.contains(QStringLiteral("resize_window")) &&

                edit.contains(QStringLiteral("resize_window")) &&
                !storage::pinnedEditorShortcuts().canvas.drawing.isEmpty() &&
                playback.contains(QStringLiteral("toggle_playback")) &&
                !playback.contains(QStringLiteral("drawing_mode")) &&
                !playback.contains(QStringLiteral("text_recognition")) &&
                playback.contains(QStringLiteral("quick_save")),
            "inactive contexts relinquish their keys while shared commands follow each pin mode");
    const auto screenshotBefore = storage::ScreenshotShortcutSettings().allShortcuts();
    const auto drawingBefore = storage::DrawingShortcutSettings().allShortcuts();
    require(!defaults.contains(QStringLiteral("print")) &&
                screenshotBefore.value(QStringLiteral("print")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+P")} &&
                pinned.windowShortcuts(Context::PinnedView).value(QStringLiteral("print")) ==
                    screenshotBefore.value(QStringLiteral("print")),
            "pins read the shared Print shortcut");
    require(defaults.value(QStringLiteral("batch_image_stitching")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+J")} &&
                defaults.value(QStringLiteral("batch_copy_files_to_clipboard")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+C")},
            "batch stitching and file copying must expose their default shortcuts");
    {
        snow_shot::presentation::GlobalShortcutManager globalShortcuts;
        settings::BuiltInSettingsBackend backend(globalShortcuts);
        settings::SettingsRuntimeSession session(settings::builtInSettingsRegistry(), backend);
        constexpr auto scope = snow_shot::shortcuts::LocalShortcutCategory::PinToScreen;
        require(session.applyLocalShortcuts(scope, QStringLiteral("next_frame"),
                                            {QStringLiteral("Space")}) == false,
                "simultaneously available playback commands reject conflicting shortcuts");
        require(session.applyLocalShortcuts(scope, QStringLiteral("toggle_playback"),
                                            {QStringLiteral("Ctrl+Alt+F11")}) &&
                    session.applyLocalShortcuts(scope, QStringLiteral("drawing_mode"),
                                                {QStringLiteral("Ctrl+Alt+F11")}),
                "static-only and animated-only commands may share a configured shortcut");
        require(!session.applyLocalShortcuts(scope, QStringLiteral("thumbnail_mode"),
                                             {QStringLiteral("Ctrl+Alt+F11")}),
                "commands available for both content types must still reject conflicts");
        require(session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                    pinned.allShortcuts() == defaults,
                "reset accepts the mutually exclusive default Space assignments");
        require(session.applyLocalShortcuts(scope, QStringLiteral("next_frame"),
                                            {QStringLiteral("Return")}) &&
                    pinned.shortcuts(QStringLiteral("next_frame")) ==
                        snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Enter")},
                "settings writes must canonicalize legacy Return to Enter");
        const auto enterConflict = backend.validateLocalShortcut(
            scope, QStringLiteral("previous_frame"), {QStringLiteral("Num+Enter")});
        require(!enterConflict.supported &&
                    enterConflict.failureReason ==
                        snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse &&
                    !session.applyLocalShortcuts(scope, QStringLiteral("previous_frame"),
                                                 {QStringLiteral("Num+Return")}),
                "both Enter keys must conflict across simultaneously available commands");
        require(session.applyLocalShortcuts(scope, QStringLiteral("previous_frame"),
                                            {QStringLiteral("Ctrl+Num+Return")}) &&
                    pinned.shortcuts(QStringLiteral("previous_frame")) ==
                        snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Enter")},
                "modified Enter must remain independently assignable");
        require(session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                    pinned.allShortcuts() == defaults,
                "reset must restore defaults after Enter assignments");
        for (const QString& id : {QStringLiteral("always_on_top"), QStringLiteral("show_border"),
                                  QStringLiteral("show_shadow"), QStringLiteral("toggle_lock"),
                                  QStringLiteral("batch_image_stitching"),
                                  QStringLiteral("batch_copy_files_to_clipboard")}) {
            require(session.localShortcuts(scope, id) == defaults.value(id),
                    "settings must expose default pinned shortcuts");
            require(
                session.applyLocalShortcuts(scope, id, {QStringLiteral("Ctrl+Alt+F12")}) &&
                    pinned.shortcuts(id) ==
                        snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F12")},
                "settings must accept custom pinned shortcuts");
            const QString other = id == QStringLiteral("always_on_top")
                                      ? QStringLiteral("show_border")
                                      : QStringLiteral("always_on_top");
            require(!session.applyLocalShortcuts(scope, other, {QStringLiteral("Ctrl+Alt+F12")}) &&
                        pinned.shortcuts(other) == defaults.value(other),
                    "pinned shortcuts must reject conflicting keys");
            require(session.applyLocalShortcuts(scope, id, {}) && pinned.shortcuts(id).isEmpty(),
                    "settings must support disabling pinned shortcuts");
            require(
                session.reset(settings::SettingsSectionReset::PinToScreenShortcuts) &&
                    pinned.allShortcuts() == defaults &&
                    session.localShortcuts(scope, id) == defaults.value(id) &&
                    storage::ScreenshotShortcutSettings().allShortcuts() == screenshotBefore &&
                    storage::DrawingShortcutSettings().allShortcuts() == drawingBefore,
                "pinned shortcut reset must restore the complete map and preserve other scopes");
        }
        for (qsizetype i = 0; i < unassignedShortcuts.size(); ++i) {
            const auto& id = unassignedShortcuts[i];
            const auto* field = settings::builtInSettingsRegistry().field(
                QStringLiteral("pin-to-screen-shortcut.") + id);
            require(field &&
                        field->definition->configurationKey ==
                            QStringLiteral("pin_to_screen_shortcuts/") + id &&
                        defaults.contains(id) && defaults[id].isEmpty() &&
                        session.applyLocalShortcuts(scope, id, customShortcut(i)),
                    "every new keyboard row starts unassigned and accepts a shortcut");
        }
        const QString editId = QStringLiteral("image_editing");
        const QString editKey = QStringLiteral("screenshot_shortcuts/image_editing");
        constexpr auto shared = snow_shot::shortcuts::LocalShortcutCategory::General;
        const storage::ScreenshotShortcutSettings screenshots;
        const auto savedEdit = customShortcut(unassignedShortcuts.size());
        require(session.applyLocalShortcuts(shared, editId, savedEdit) &&
                    pinned.windowShortcuts(Context::PinnedView).value(editId) == savedEdit,
                "pins read the shared Image editing binding");
        const auto pasteKeys = QKeySequence::keyBindings(QKeySequence::Paste);
        require(!pasteKeys.isEmpty(), "the platform provides a Paste shortcut");
        for (const auto& sequence : pasteKeys) {
            if (sequence.count() != 1)
                continue;
            const snow_shot::shortcuts::ShortcutBinding paste{
                sequence.toString(QKeySequence::PortableText)};
            // Qt also lists a dedicated Paste key without a physical shortcut mapping.
            using Failure = snow_shot::presentation::GlobalShortcutFailureReason;
            const auto expected = Failure::InvalidShortcut;
            for (const auto& id : {editId, QStringLiteral("open_in_another_app")}) {
                const auto result = backend.validateLocalShortcut(shared, id, paste);
                require(!result.supported && result.failureReason == expected,
                        "pinned image commands reject both unmapped and reserved Paste keys");
            }
            const auto ocr = QStringLiteral("text_recognition");
            constexpr auto recognition =
                snow_shot::shortcuts::LocalShortcutCategory::ImageRecognition;
            require(!backend.validateLocalShortcut(recognition, ocr, paste).supported &&
                        !screenshots.setShortcuts(ocr, {paste}),
                    "a shortcut advertised for OCR must never replace pinned content");
            if (snow_shot::shortcuts::resolveShortcut(paste).valid()) {
                const auto ocrKey = QStringLiteral("screenshot_shortcuts/text_recognition");
                const auto aliases =
                    snow_shot::shortcuts::shortcutBindingsToJson({paste, QStringLiteral("F8")});
                const auto repaired =
                    storage::ConfigurationSchema::migrateLegacyValues({{ocrKey, aliases}}, 14);
                require(repaired.value(ocrKey) == QJsonArray{aliases.last()},
                        "recovery removes only the reserved physical alias");
            }
            auto mixed = savedEdit;
            mixed.append(paste);
            const auto raw = snow_shot::shortcuts::shortcutBindingsToJson(mixed);
            require(!session.applyLocalShortcuts(shared, editId, mixed) &&
                        !screenshots.setShortcuts(editId, mixed) &&
                        !applicationStorage.configuration().setValue(editKey, raw) &&
                        pinned.windowShortcuts(Context::PinnedView).value(editId) == savedEdit,
                    "a Paste conflict rejects the entire shared assignment and preserves its "
                    "previous keys");
            const auto migrated =
                storage::ConfigurationSchema::migrateLegacyValues({{editKey, raw}});
            require(migrated.value(editKey) ==
                        snow_shot::shortcuts::shortcutBindingsToJson(savedEdit),
                    "loading a legacy Paste assignment preserves the other shortcut");
        }
        for (const auto& [action, gesture] : menuGestures) {
            require(backend.mouseBindings().get(action) == mouse::Binding{} &&
                        backend.applyMouseOperation(action, gesture),
                    "every new mouse row starts unassigned and accepts a gesture");
        }
        require(
            !session.applyLocalShortcuts(scope, unassignedShortcuts.last(), customShortcut(0)) &&
                !backend.applyMouseOperation(mouse::Action::CloseAllWindows,
                                             menuGestures[0].second),
            "pinned settings reject conflicting keyboard and mouse bindings");
        require(
            !session.applyLocalShortcuts(scope, QStringLiteral("cancel_crop"),
                                         pinned.shortcuts(QStringLiteral("apply_crop"))) &&
                !backend.applyMouseOperation(mouse::Action::CancelCrop,
                                             backend.mouseBindings().get(mouse::Action::ApplyCrop)),
            "apply and cancel crop reject conflicting bindings");
        require(session.reset(settings::SettingsSectionReset::PinToScreenShortcuts),
                "reset pinned keyboard shortcuts");
        for (const auto& [action, gesture] : menuGestures)
            require(backend.mouseBindings().get(action) == gesture,
                    "resetting pinned shortcuts preserves mouse gestures");
        for (qsizetype i = 0; i < unassignedShortcuts.size(); ++i) {
            require(
                pinned.shortcuts(unassignedShortcuts[i]).isEmpty() &&
                    session.applyLocalShortcuts(scope, unassignedShortcuts[i], customShortcut(i)),
                "reset removes custom pinned shortcuts");
        }
        require(session.reset(settings::SettingsSectionReset::PinnedMouse),
                "reset pinned mouse gestures");
        for (const auto& [action, gesture] : menuGestures)
            require(backend.mouseBindings().get(action) == mouse::Binding{} &&
                        backend.applyMouseOperation(action, gesture),
                    "reset removes assigned menu gestures");

        constexpr auto lockedColor = settings::SettingsColorBinding::PinLockedBorderColor;
        constexpr auto borderWidth = settings::SettingsSliderBinding::PinBorderWidth;
        constexpr auto borderDefault = settings::SettingsSwitchBinding::PinShowBorderByDefault;
        constexpr auto shadowDefault = settings::SettingsSwitchBinding::PinShowShadowByDefault;
        require(session.switchValue(borderDefault) && !session.switchValue(shadowDefault) &&
                    session.applySwitchValue(borderDefault, false) &&
                    session.applySwitchValue(shadowDefault, true) &&
                    !storage::PinToScreenSettings().showBorderByDefault() &&
                    storage::PinToScreenSettings().showShadowByDefault(),
                "border and shadow creation defaults must be independently configurable");
        require(session.sliderValue(borderWidth) == 1 && session.applySliderValue(borderWidth, 6) &&
                    storage::PinToScreenSettings().borderWidth() == 6,
                "border width can be adjusted while the border default is off");
        struct ShadowColorFixture {
            settings::SettingsColorBinding binding;
            QColor defaultColor;
        };
        const ShadowColorFixture shadowColors[] = {
            {settings::SettingsColorBinding::PinShadowColor, QColor(0xbf, 0xbf, 0xbf)},
            {settings::SettingsColorBinding::PinShadowActiveColor, QColor(105, 177, 255)},
            {settings::SettingsColorBinding::PinLockedShadowColor, QColor(250, 173, 20)},
        };
        for (const auto& fixture : shadowColors) {
            require(session.colorValue(fixture.binding) == fixture.defaultColor &&
                        session.applyColorValue(fixture.binding, QColor(170, 90, 20, 128)) &&
                        session.colorValue(fixture.binding) == QColor(170, 90, 20, 128) &&
                        !session.applyColorValue(fixture.binding, QColor()),
                    "each shadow state must expose editable alpha and reject invalid colors");
        }
        require(session.reset(settings::SettingsSectionReset::PinToScreen) &&
                    session.switchValue(borderDefault) && !session.switchValue(shadowDefault) &&
                    session.sliderValue(borderWidth) == 1,
                "window interface reset must restore border and shadow creation defaults");
        for (const auto& fixture : shadowColors)
            require(session.colorValue(fixture.binding) == fixture.defaultColor,
                    "window interface reset must restore every shadow color");
        require(session.colorValue(lockedColor) == QColor(250, 173, 20) &&
                    session.applyColorValue(lockedColor, QColor(170, 90, 20, 128)) &&
                    storage::PinToScreenSettings().lockedBorderColor() ==
                        QColor(170, 90, 20, 128) &&
                    session.reset(settings::SettingsSectionReset::PinToScreen) &&
                    session.colorValue(lockedColor) == QColor(250, 173, 20) &&
                    !session.applyColorValue(lockedColor, QColor()),
                "locked color must support custom alpha, reset, and invalid-color rejection");
        require(session.applyColorValue(lockedColor, QColor(160, 100, 30)), "save locked color");
        require(session.applySliderValue(borderWidth, 4) &&
                    session.applySwitchValue(borderDefault, false) &&
                    session.applySwitchValue(shadowDefault, true) &&
                    session.applyColorValue(settings::SettingsColorBinding::PinShadowColor,
                                            QColor(30, 40, 50, 60)) &&
                    session.applyColorValue(settings::SettingsColorBinding::PinShadowActiveColor,
                                            QColor(70, 80, 90, 100)) &&
                    session.applyColorValue(settings::SettingsColorBinding::PinLockedShadowColor,
                                            QColor(110, 120, 130, 140)),
                "save independent pinned appearance preferences");
        require(session.applyLocalShortcuts(scope, QStringLiteral("always_on_top"),
                                            {QStringLiteral("Ctrl+Alt+T")}) &&
                    session.applyLocalShortcuts(scope, QStringLiteral("show_shadow"),
                                                {QStringLiteral("Ctrl+Alt+Y")}) &&
                    session.applyLocalShortcuts(scope, QStringLiteral("batch_image_stitching"),
                                                {QStringLiteral("Ctrl+Alt+F9")}) &&
                    session.applyLocalShortcuts(scope,
                                                QStringLiteral("batch_copy_files_to_clipboard"),
                                                {QStringLiteral("Ctrl+Alt+F10")}) &&
                    session.applyLocalShortcuts(scope, QStringLiteral("show_border"), {}),
                "prepare custom and disabled pinned shortcuts");
    }
    require(applicationStorage.flushNow().success, "save pinned shortcut configuration");
    applicationStorage.shutdown();
    require(applicationStorage.initialize({executable, temporary.path(), 60000}).success &&
                pinned.shortcuts(QStringLiteral("always_on_top")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+T")} &&
                pinned.shortcuts(QStringLiteral("show_shadow")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+Y")} &&
                pinned.shortcuts(QStringLiteral("batch_image_stitching")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F9")} &&
                pinned.shortcuts(QStringLiteral("batch_copy_files_to_clipboard")) ==
                    snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Ctrl+Alt+F10")} &&
                pinned.shortcuts(QStringLiteral("show_border")).isEmpty() &&
                storage::PinToScreenSettings().borderWidth() == 4 &&
                storage::PinToScreenSettings().lockedBorderColor() == QColor(160, 100, 30) &&
                !storage::PinToScreenSettings().showBorderByDefault() &&
                storage::PinToScreenSettings().showShadowByDefault() &&
                storage::PinToScreenSettings().shadowColor() == QColor(30, 40, 50, 60) &&
                storage::PinToScreenSettings().shadowActiveColor() == QColor(70, 80, 90, 100) &&
                storage::PinToScreenSettings().lockedShadowColor() == QColor(110, 120, 130, 140),
            "custom and disabled pinned shortcuts must survive restart");
    for (qsizetype i = 0; i < unassignedShortcuts.size(); ++i)
        require(pinned.shortcuts(unassignedShortcuts[i]) == customShortcut(i),
                "custom pinned shortcuts survive restart");
    for (const auto& [action, gesture] : menuGestures)
        require(applicationStorage.configuration().mouseBindings().get(action) == gesture,
                "menu gestures survive restart");
    applicationStorage.shutdown();
    return 0;
}
