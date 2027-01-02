#include "snow_shot/presentation/settings/settingscatalog.h"
#include "snow_shot/app/distribution.h"
#include "snow_shot/platform/windowcaptureexclusion.h"
#include "snow_shot/ocrtextoptions.h"
#include "snow_shot/presentation/settings/settingsregistry.h"
#include "snow_shot/presentation/settings/settingssearchindex.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/radialmenusettings.h"

#include "antd_icons.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSet>
#include <QTranslator>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace settings = snow_shot::presentation::settings;
namespace storage = snow_shot::storage;
namespace presentation = snow_shot::presentation;

namespace {
#ifdef Q_OS_WIN
constexpr int WINDOW_TOPMOST_ACTION_COUNT = 1;
#else
constexpr int WINDOW_TOPMOST_ACTION_COUNT = 0;
#endif
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void pinnedShakeSettingIsDiscoverable() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto* field =
        registry.fieldForSwitch(settings::SettingsSwitchBinding::PinShakeWindowToHideOthers);
    require(field && registry.validationErrors().isEmpty() &&
                field->configurationKey ==
                    QStringLiteral("pin_to_screen/shake_window_to_hide_others") &&
                field->defaultValue.isBool() && field->defaultValue.toBool() &&
                field->pageId == QStringLiteral("pinned-windows") &&
                field->sectionId == QStringLiteral("pin-to-screen-settings") &&
                field->reset == settings::SettingsSectionReset::PinToScreenBehavior &&
                field->definition->title.translated() ==
                    QStringLiteral("Shake a window to hide/show other windows"),
            "shake visibility toggle must default on in the pinned interaction settings");
    const settings::SettingsSearchIndex search(registry);
    for (const QString& query : {QStringLiteral("shake"), QStringLiteral("back and forth")}) {
        const auto results = search.search(query);
        require(std::any_of(results.begin(), results.end(),
                            [&](const auto& result) {
                                return result.location.itemId == field->definition->id;
                            }),
                "shake setting label and description must be searchable");
    }
}

void trayClickActionSettingsRespectPlatformSupport() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto* left =
        registry.fieldForSelect(settings::SettingsSelectBinding::TrayLeftClickAction);
    const auto* middle =
        registry.fieldForSelect(settings::SettingsSelectBinding::TrayMiddleClickAction);
    require(left && registry.validationErrors().isEmpty() &&
                left->configurationKey == QStringLiteral("tray/left_click_action"),
            "tray left-click action must remain available on every platform");
    const auto& leftSelect =
        std::get<settings::SettingsSelectDefinition>(left->definition->payload);
    const QStringList actionValues{QStringLiteral("none"),
                                   QStringLiteral("screenshot"),
                                   QStringLiteral("show_main_window"),
                                   QStringLiteral("screenshot_copy"),
                                   QStringLiteral("screenshot_fixed"),
                                   QStringLiteral("pin_clipboard_content"),
                                   QStringLiteral("restore_last_closed_windows"),
                                   QStringLiteral("hide_show_all_windows"),
                                   QStringLiteral("open_capture_history"),
                                   QStringLiteral("open_pin_to_screen_management"),
                                   QStringLiteral("open_function_settings")};
    require(leftSelect.options.size() == actionValues.size() &&
                leftSelect.options.constFirst().label.translated() == QStringLiteral("None"),
            "tray left-click action must expose all options with None first");
    require(leftSelect.options.at(5).label.translated() ==
                    QStringLiteral("Pin clipboard content to screen") &&
                leftSelect.options.at(6).label.translated() ==
                    QStringLiteral("Restore last closed window") &&
                leftSelect.options.at(7).label.translated() ==
                    QStringLiteral("Hide/show all windows") &&
                leftSelect.options.at(8).label.translated() ==
                    QStringLiteral("Open screenshot history") &&
                leftSelect.options.at(9).label.translated() ==
                    QStringLiteral("Open pin to screen management"),
            "tray selectors must label the pin actions, history, and pin management");
    for (qsizetype index = 0; index < actionValues.size(); ++index) {
        require(leftSelect.options.at(index).value == actionValues.at(index),
                "tray left-click actions must retain their ordered values");
    }
    const auto& catalog = registry.catalog();
    const auto* middleItem = catalog.item({QStringLiteral("desktop-tools"), QStringLiteral("tray"),
                                           QStringLiteral("tray.middle-click-action")});
    const settings::SettingsSearchIndex search(registry);
    const auto results = search.search(QStringLiteral("middle-clicking the tray icon"));
    const bool middleIsSearchable =
        std::any_of(results.begin(), results.end(), [](const auto& result) {
            return result.location.itemId == QStringLiteral("tray.middle-click-action");
        });
    const auto* section = catalog.section(QStringLiteral("desktop-tools"), QStringLiteral("tray"));
    require(section && section->items.size() >= 3 &&
                section->items.constLast().id == QStringLiteral("tray.menu-options"),
            "tray menu options must follow the click actions");
#ifdef Q_OS_MACOS
    require(!middle && !middleItem && !middleIsSearchable &&
                section->items.at(section->items.size() - 2).id == left->definition->id,
            "macOS must omit the unsupported tray middle-click setting from the page and search");
#else
    require(middle && middleItem && middleIsSearchable &&
                middle->configurationKey == QStringLiteral("tray/middle_click_action") &&
                section->items.at(section->items.size() - 3).id == left->definition->id &&
                section->items.at(section->items.size() - 2).id == middleItem->id,
            "supported platforms must retain middle-click action immediately after left-click");
    const auto& middleSelect = std::get<settings::SettingsSelectDefinition>(middleItem->payload);
    require(middleSelect.options.size() == leftSelect.options.size(),
            "tray click selectors must retain independent bindings and shared options");
    for (qsizetype index = 0; index < actionValues.size(); ++index) {
        require(middleSelect.options.at(index).value == actionValues.at(index) &&
                    middleSelect.options.at(index).label.translated() ==
                        leftSelect.options.at(index).label.translated(),
                "tray click selectors must share ordered values and labels");
    }
#endif
}

void trayDarkIconSettingsHaveIndependentContracts() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto* icon = registry.fieldForRadio(settings::SettingsRadioBinding::TrayDarkIcon);
    const auto* custom =
        registry.fieldForFilePath(settings::SettingsFilePathBinding::TrayDarkCustomIcon);
    require(icon && custom && registry.validationErrors().isEmpty() &&
                icon->configurationKey == QStringLiteral("tray/dark_icon") &&
                icon->defaultValue == QStringLiteral("inherit") &&
                custom->configurationKey == QStringLiteral("tray/dark_custom_icon") &&
                custom->defaultValue.toString().isEmpty() &&
                icon->reset == settings::SettingsSectionReset::Tray &&
                custom->reset == settings::SettingsSectionReset::Tray,
            "dark tray icon fields must have independent schema bindings and the tray reset scope");
    const auto& darkOptions =
        std::get<settings::SettingsRadioDefinition>(icon->definition->payload).options;
    const auto& regularOptions =
        std::get<settings::SettingsRadioDefinition>(
            registry.fieldForRadio(settings::SettingsRadioBinding::TrayIcon)->definition->payload)
            .options;
    require(darkOptions.size() == regularOptions.size() + 1 &&
                darkOptions.constFirst().value == QStringLiteral("inherit"),
            "dark icons must offer inheritance plus every regular bundled option");
    for (qsizetype index = 0; index < regularOptions.size(); ++index) {
        require(darkOptions.at(index + 1).value == regularOptions.at(index).value &&
                    darkOptions.at(index + 1).iconResource == regularOptions.at(index).iconResource,
                "both theme selectors must share the supported artwork");
    }
    const settings::SettingsSearchIndex search(registry);
    require(!search.search(QStringLiteral("Dark theme icon")).isEmpty() &&
                !search.search(QStringLiteral("Dark theme custom icon")).isEmpty(),
            "dark theme tray icon settings must be searchable");
    const auto* systemColor =
        registry.fieldForSwitch(settings::SettingsSwitchBinding::TrayUseSystemIconColor);
#ifdef Q_OS_MACOS
    require(systemColor &&
                systemColor->configurationKey == QStringLiteral("tray/use_system_icon_color") &&
                systemColor->defaultValue.isBool() && !systemColor->defaultValue.toBool(true) &&
                systemColor->pageId == QStringLiteral("desktop-tools") &&
                systemColor->sectionId == QStringLiteral("tray") &&
                systemColor->reset == settings::SettingsSectionReset::Tray &&
                !search.search(QStringLiteral("Let macOS control tray icon color")).isEmpty(),
            "macOS exposes a searchable system icon color switch that defaults off and resets with "
            "tray settings");
#else
    require(systemColor == nullptr &&
                search.search(QStringLiteral("Let macOS control tray icon color")).isEmpty(),
            "other platforms must omit macOS system icon color settings");
#endif
}

settings::TranslatableText text(const char* source) {
    return {"SettingsCatalogTests", source};
}

bool insertUnique(QSet<QString>* values, const QString& value) {
    if (values->contains(value)) {
        return false;
    }
    values->insert(value);
    return true;
}

class CatalogTranslator final : public QTranslator {
  public:
    QString translate(const char* context, const char* sourceText, const char*,
                      int) const override {
        if (QString::fromLatin1(context) != QStringLiteral("SettingsCatalog") &&
            QString::fromLatin1(context) != QStringLiteral("MouseOperations")) {
            return {};
        }
        const QString source = QString::fromUtf8(sourceText);
        if (source == QStringLiteral("Smart selection"))
            return QStringLiteral("Localized Automatic Selection");
        if (source == QStringLiteral("Window sub-element"))
            return QStringLiteral("Localized Child Target");
        if (source == QStringLiteral("Cancel screenshot"))
            return QStringLiteral("Localized Capture Cancellation");
        if (source == QStringLiteral("Middle mouse button action")) {
            return QStringLiteral("Localized Middle Action");
        }
        if (source == QStringLiteral("Reset zoom")) {
            return QStringLiteral("Localized Zoom Reset");
        }
        if (source == QStringLiteral("Theme")) {
            return QStringLiteral("Localized Theme");
        }
        if (source == QStringLiteral("Dark")) {
            return QStringLiteral("Night Mode");
        }
        if (source == QStringLiteral("Small V6")) {
            return QStringLiteral("Localized Small V6");
        }
        if (source == QStringLiteral("Appearance")) {
            return QStringLiteral("Visual Style");
        }
        if (source == QStringLiteral("Show text highlighting")) {
            return QStringLiteral("Localized Text Highlighting");
        }
        if (source == QStringLiteral("Language detection confidence threshold")) {
            return QStringLiteral("Localized Language Confidence");
        }
        return {};
    }
};

void ocrHighlightingCatalog() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto& catalog = registry.catalog();
    require(catalog.validationErrors().isEmpty(), "OCR highlighting catalog must validate");
    const auto* section = catalog.section(QStringLiteral("text-recognition-translation"),
                                          QStringLiteral("interface-text-recognition"));
    require(
        section != nullptr && section->title.translated() == QStringLiteral("Text background") &&
            section->reset == settings::SettingsSectionReset::TextRecognitionInterfaceSettings &&
            section->items.size() == 2 &&
            section->items.at(0).id == QStringLiteral("interface.text-recognition.fill-style"),
        "Text background must place OCR highlighting directly below Fill Style");
    const auto& highlighting = section->items.at(1);
    const QString itemId = QStringLiteral("interface.text-recognition.show-text-highlighting");
    const QString key = QStringLiteral("text_recognition/show_text_highlighting");
    const auto* toggle = std::get_if<settings::SettingsSwitchDefinition>(&highlighting.payload);
    const auto* schema = storage::ConfigurationSchema::entry(key);
    require(highlighting.id == itemId &&
                highlighting.title.translated() == QStringLiteral("Show text highlighting") &&
                highlighting.description.isValid() && highlighting.configurationKey == key &&
                toggle != nullptr &&
                toggle->binding == settings::SettingsSwitchBinding::ShowTextHighlighting &&
                schema != nullptr &&
                schema->valueKind == storage::ConfigurationValueKind::Boolean &&
                schema->defaultValue == QJsonValue(false),
            "Show Text Highlighting must be a translated switch with a disabled Boolean default");
    const auto* descriptor = registry.field(itemId);
    require(descriptor != nullptr && descriptor->kind == settings::SettingsFieldKind::Switch &&
                descriptor->configurationKey == key &&
                descriptor->defaultValue == QJsonValue(false) &&
                descriptor == registry.fieldForConfigurationKey(key) &&
                descriptor ==
                    registry.fieldForSwitch(settings::SettingsSwitchBinding::ShowTextHighlighting),
            "OCR highlighting must resolve through the shared settings registry");
    const settings::SettingsSearchIndex search(registry);
    require(!search.search(QStringLiteral("Show text highlighting")).isEmpty(),
            "OCR highlighting must be discoverable in settings search");
    CatalogTranslator translator;
    require(QCoreApplication::installTranslator(&translator),
            "install OCR highlighting translator");
    require(highlighting.title.translated() == QStringLiteral("Localized Text Highlighting"),
            "OCR highlighting title must resolve translations dynamically");
    QCoreApplication::removeTranslator(&translator);
}

void ocrDefaultOptionsShareToolbarSource(const settings::SettingsCatalog& catalog) {
    const auto* section = catalog.section(QStringLiteral("text-recognition-translation"),
                                          QStringLiteral("text-recognition-settings"));
    require(section != nullptr, "OCR settings section exists");
    const auto& recognition = *section;
    const auto checkRecognitionDefault =
        [&](qsizetype index, const QString& title, const QString& key,
            settings::SettingsSelectBinding binding,
            const QVector<snow_shot::OcrTextOption>& sharedOptions) {
            const auto& item = recognition.items.at(index);
            const auto& select = std::get<settings::SettingsSelectDefinition>(item.payload);
            QStringList options;
            require(select.options.size() == sharedOptions.size(),
                    "OCR settings expose every shared toolbar choice");
            for (qsizetype optionIndex = 0; optionIndex < select.options.size(); ++optionIndex) {
                const auto& option = select.options.at(optionIndex);
                const auto& shared = sharedOptions.at(optionIndex);
                options.append(option.value.toString());
                require(option.value.toString() == shared.value &&
                            QString::fromLatin1(option.label.context) ==
                                QString::fromLatin1(snow_shot::kOcrTextOptionsTranslationContext) &&
                            QString::fromUtf8(option.label.source) ==
                                QString::fromUtf8(shared.label),
                        "OCR settings use shared option values, order and translation sources");
            }
            require(
                item.title.translated() == title && item.configurationKey == key &&
                    select.binding == binding &&
                    options == snow_shot::ocrTextOptionValues(sharedOptions) &&
                    storage::ConfigurationSchema::entry(key)->allowedStringValues == options &&
                    storage::ConfigurationSchema::defaultValue(key).toString() ==
                        QStringLiteral("none"),
                "recognized-text defaults must expose all validated choices and default to None");
        };
    checkRecognitionDefault(1, QStringLiteral("Default formatting"),
                            QStringLiteral("text_recognition/default_formatting"),
                            settings::SettingsSelectBinding::OcrDefaultFormatting,
                            snow_shot::ocrFormattingOptions());
    checkRecognitionDefault(2, QStringLiteral("Default punctuation"),
                            QStringLiteral("text_recognition/default_punctuation"),
                            settings::SettingsSelectBinding::OcrDefaultPunctuation,
                            snow_shot::ocrPunctuationOptions());
    require(snow_shot::ocrTextOptionValues(snow_shot::ocrFormattingOptions()) ==
                QStringList{QStringLiteral("none"), QStringLiteral("keep"),
                            QStringLiteral("remove"), QStringLiteral("smart")},
            "default formatting includes Smart Typesetting after the line-break choices");
}

void translationConfidenceCatalog() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto& catalog = registry.catalog();
    require(catalog.validationErrors().isEmpty(), "translation confidence catalog must validate");
    const QString id = QStringLiteral("translation.language-detection-confidence-threshold");
    const QString key =
        QStringLiteral("screenshot_translation/language_detection_confidence_threshold");
    const auto* field = registry.field(id);
    const auto* schema = storage::ConfigurationSchema::entry(key);
    require(field != nullptr && field->kind == settings::SettingsFieldKind::Integer &&
                field->configurationKey == key && field->defaultValue.toInt() == 60 &&
                field->reset == settings::SettingsSectionReset::Translation &&
                field ==
                    registry.fieldForInteger(settings::SettingsIntegerBinding::
                                                 TranslationLanguageDetectionConfidenceThreshold) &&
                schema != nullptr && schema->integerRange.has_value() &&
                schema->integerRange->minimum == 30 && schema->integerRange->maximum == 100 &&
                schema->integerRange->step == 1,
            "translation confidence shares registry, persistence, reset, and range contracts");
    const auto* integer =
        std::get_if<settings::SettingsIntegerDefinition>(&field->definition->payload);
    require(integer != nullptr && integer->suffix.translated() == QStringLiteral("%") &&
                field->definition->description.isValid(),
            "translation confidence exposes an explanation and percentage suffix");
    CatalogTranslator translator;
    require(QCoreApplication::installTranslator(&translator),
            "install translation confidence translator");
    require(field->definition->title.translated() ==
                QStringLiteral("Localized Language Confidence"),
            "translation confidence title resolves translations dynamically");
    QCoreApplication::removeTranslator(&translator);
}

void editablePinCatalog() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto* section = registry.catalog().section(QStringLiteral("screenshots"),
                                                     QStringLiteral("screenshot-settings"));
    const auto* field = registry.fieldForSwitch(
        settings::SettingsSwitchBinding::ScreenshotKeepAnnotationsEditableAfterPinningToScreen);
    require(
        section && field &&
            field->configurationKey ==
                QStringLiteral("screenshot/keep_annotations_editable_after_pinning_to_screen") &&
            !field->defaultValue.toBool() &&
            field->reset == settings::SettingsSectionReset::ScreenshotSettings &&
            field->definition->title.translated() ==
                QStringLiteral("Keep annotations editable after pinning to screen"),
        "editable pin setting exposes the default-off persisted interaction switch");
}

void screenshotInteractionCatalog() {
    editablePinCatalog();
    const auto& catalog = settings::builtInSettingsRegistry().catalog();
    require(catalog.validationErrors().isEmpty(), "screenshot interaction settings must validate");
    const auto* picker =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                      QStringLiteral("interface.screenshot.color-picker-display-mode")});
    require(picker && picker->configurationKey ==
                          QStringLiteral("screenshot_ui/color_picker_display_mode"),
            "the screenshot picker must use its existing configuration key");
    const auto& pickerModes = std::get<settings::SettingsSelectDefinition>(picker->payload).options;
    require(pickerModes.size() == 4 &&
                pickerModes[0].value == QStringLiteral("hide_outside_selection") &&
                pickerModes[0].label.translated() ==
                    QStringLiteral("Hide when outside selection") &&
                pickerModes[1].value == QStringLiteral("follow_guide_visibility") &&
                pickerModes[1].label.translated() == QStringLiteral("Follow guide visibility") &&
                pickerModes[2].value == QStringLiteral("always_show") &&
                pickerModes[2].label.translated() == QStringLiteral("Always show") &&
                pickerModes[3].value == QStringLiteral("always_hide") &&
                pickerModes[3].label.translated() == QStringLiteral("Always hide") &&
                storage::ConfigurationSchema::defaultValue(picker->configurationKey) ==
                    pickerModes.front().value.toString(),
            "picker choices must keep the original default and put Follow guide visibility second");
    const auto* functionPage = catalog.page(QStringLiteral("screenshots"));
    const auto* page = catalog.page(QStringLiteral("mouse-operations"));
    require(page && page->sections.size() == 2 &&
                page->sections[0].id == QStringLiteral("screenshots") &&
                page->sections[1].id == QStringLiteral("pin-to-screen") &&
                page->sections[0].items.size() == 7 && page->sections[1].items.size() == 30,
            "mouse operations groups configurable actions in category order");
    for (const auto& section : page->sections) {
        require(section.itemLayout == settings::SettingsSectionItemLayout::TwoColumnGrid,
                "mouse actions share the two-column shortcut layout");
        for (const auto& item : section.items) {
            const auto action =
                std::get<settings::SettingsMouseOperationDefinition>(item.payload).action;
            require(!item.configurationKey.isEmpty() &&
                        item.configurationKey == snow_shot::mouse::definition(action).key() &&
                        item.title.translated() == snow_shot::mouse::title(action),
                    "each row uses its action definition");
        }
    }
    require(!settings::builtInSettingsRegistry().field(QStringLiteral("mouse.screenshot.back")),
            "the fixed Back action has no settings field");
    const auto* smartSelection =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.smart-selection")});
    require(functionPage != nullptr &&
                functionPage->route == QStringLiteral("/settings/screenshots") &&
                smartSelection != nullptr &&
                smartSelection->configurationKey ==
                    QStringLiteral("screenshot_selection/smart_selection") &&
                std::get<settings::SettingsSelectDefinition>(smartSelection->payload).binding ==
                    settings::SettingsSelectBinding::SmartSelection,
            "Function settings must expose the persisted Smart selection select");
    const auto& smartRegistry = settings::builtInSettingsRegistry();
    const auto* smartField = smartRegistry.field(QStringLiteral("screenshot.smart-selection"));
    require(smartField != nullptr && smartField->kind == settings::SettingsFieldKind::Select &&
                smartField ==
                    smartRegistry.fieldForSelect(settings::SettingsSelectBinding::SmartSelection),
            "smart selection must register as a select field");
    const auto& modes =
        std::get<settings::SettingsSelectDefinition>(smartSelection->payload).options;
    require(modes.size() == 3 && modes[0].value == QStringLiteral("window_sub_element") &&
                modes[0].label.translated() == QStringLiteral("Window sub-element") &&
                modes[1].value == QStringLiteral("window") &&
                modes[1].label.translated() == QStringLiteral("Window") &&
                modes[2].value == QStringLiteral("disabled") &&
                modes[2].label.translated() == QStringLiteral("Disabled") &&
                storage::ConfigurationSchema::defaultValue(smartSelection->configurationKey) ==
                    modes[0].value.toString(),
            "smart selection modes must preserve their order, labels, and default");
}

void exportTasksCatalog(const settings::SettingsSectionDefinition& taskSection) {
    qsizetype visibleRows = 0;
    for (const auto& row : storage::exportTaskRows) {
#ifndef Q_OS_MACOS
        if (row.trigger == storage::ExportTrigger::ScreenshotAirDrop ||
            row.trigger == storage::ExportTrigger::PinnedAirDrop)
            continue;
#endif
        const auto& item = taskSection.items.at(visibleRows++);
        const auto& multi = std::get<settings::SettingsMultiSelectDefinition>(item.payload);
        QStringList ids;
        for (const auto& option : multi.options)
            ids << option.value.toString();
        QStringList expectedIds;
        for (const auto& option : storage::exportTaskOptions(row.trigger))
            expectedIds.append(option.id.toString());
        const auto close = ids.indexOf(QStringLiteral("close"));
        require((close >= 0) == row.key.startsWith(u"export_tasks/pinned_") &&
                    (close < 0 ||
                     (close == ids.size() - 1 &&
                      multi.options.at(close).label.translated() == QStringLiteral("Close"))),
                "Close is the last option for each visible pinned export trigger");
        if (row.trigger == storage::ExportTrigger::ScreenshotCopy) {
            const QStringList types{
                QStringLiteral("Normal"), QStringLiteral("Scrolling screenshot"),
                QStringLiteral("Focused window"), QStringLiteral("Last screenshot selection"),
                QStringLiteral("Current monitor")};
            QStringList labels;
            for (const auto& option : multi.options)
                labels.append(option.label.translated());
            QStringList expected;
            for (const auto& action : {QStringLiteral("Auto-save"), QStringLiteral("Pin to screen"),
                                       QStringLiteral("Upload to cloud")}) {
                expected.append(action);
                for (const auto& type : types)
                    expected.append(QStringLiteral("%1 (%2)").arg(action, type));
            }
            require(labels == expected,
                    "copy task labels identify all capture types in action order");
        }
        require(item.configurationKey == row.key &&
                    multi.binding == settings::exportTaskBinding(row.trigger) && ids == expectedIds,
                "each action exposes its own ordered task selection");
    }
    require(visibleRows == taskSection.items.size() &&
                taskSection.reset == settings::SettingsSectionReset::ExportTasks,
            "the export tasks section has its own reset");
}

void builtInCatalogIsCompleteAndValid() {
    const settings::SettingsCatalog& catalog = settings::builtInSettingsRegistry().catalog();
    require(catalog.validationErrors().isEmpty(), "built-in settings catalog must validate");
    const auto* primary =
        catalog.item({QStringLiteral("general-appearance"), QStringLiteral("general"),
                      QStringLiteral("interface.theme-primary-color")});
    require(primary != nullptr &&
                primary->configurationKey == QStringLiteral("interface/theme_primary_color") &&
                std::get<settings::SettingsColorDefinition>(primary->payload).binding ==
                    settings::SettingsColorBinding::ThemePrimaryColor &&
                !std::get<settings::SettingsColorDefinition>(primary->payload).alphaChannelEnabled,
            "general settings must expose an opaque theme primary color picker");
    const auto& skinRegistry = settings::builtInSettingsRegistry();
    const auto* skin =
        catalog.section(QStringLiteral("general-appearance"), QStringLiteral("skin"));
    require(skin != nullptr && skin->title.translated() == QStringLiteral("Skins") &&
                skin->reset == settings::SettingsSectionReset::Skin && skin->items.size() == 10 &&
                skinRegistry.fieldsForReset(settings::SettingsSectionReset::Skin).size() == 10,
            "skin settings must expose exactly ten fields in an independent reset group");
    const auto* skinPath =
        skinRegistry.fieldForFilePath(settings::SettingsFilePathBinding::SkinPath);
    const auto* skinMode =
        skinRegistry.fieldForSelect(settings::SettingsSelectBinding::SkinDisplayMode);
    require(skinPath != nullptr && skinMode != nullptr &&
                skinPath->configurationKey == QStringLiteral("interface/skin_path") &&
                skinPath->defaultValue.toString().isEmpty() &&
                skinMode->configurationKey == QStringLiteral("interface/skin_display_mode") &&
                skinMode->defaultValue.toString() == QStringLiteral("overlay") &&
                std::get<settings::SettingsFilePathDefinition>(skinPath->definition->payload)
                    .fileFilter.translated()
                    .contains(QStringLiteral("*.png *.jpg *.jpeg *.webp")),
            "skin path and display mode must retain their schema and supported image formats");
    const auto& skinModeOptions =
        std::get<settings::SettingsSelectDefinition>(skinMode->definition->payload).options;
    require(skinModeOptions.size() == 2 &&
                skinModeOptions.at(0).value.toString() == QStringLiteral("overlay") &&
                skinModeOptions.at(0).label.translated() == QStringLiteral("Overlay") &&
                skinModeOptions.at(1).value.toString() == QStringLiteral("contain") &&
                skinModeOptions.at(1).label.translated() == QStringLiteral("Contain"),
            "skin display modes must expose stable Overlay and Contain choices");
    const QStringList expectedPositions = {
        QStringLiteral("top_left"),    QStringLiteral("top_center"),
        QStringLiteral("top_right"),   QStringLiteral("center_left"),
        QStringLiteral("center"),      QStringLiteral("center_right"),
        QStringLiteral("bottom_left"), QStringLiteral("bottom_center"),
        QStringLiteral("bottom_right")};
    for (const auto binding : {settings::SettingsSelectBinding::SkinPosition,
                               settings::SettingsSelectBinding::ToolbarSkinPosition,
                               settings::SettingsSelectBinding::TrayMenuSkinPosition}) {
        const auto* field = skinRegistry.fieldForSelect(binding);
        require(field != nullptr && field->sectionId == QStringLiteral("skin") &&
                    field->defaultValue.toString() == QStringLiteral("center"),
                "each surface must have its own centered image-position default");
        QStringList positions;
        const auto& options =
            std::get<settings::SettingsSelectDefinition>(field->definition->payload).options;
        for (const auto& option : options) {
            positions.push_back(option.value.toString());
            require(!option.label.translated().isEmpty(),
                    "skin positions must have translated labels");
        }
        require(positions == expectedPositions,
                "every skin position selector must expose the same nine stable alignment IDs");
    }
    for (const auto binding : {settings::SettingsFilePathBinding::ToolbarSkinPath,
                               settings::SettingsFilePathBinding::TrayMenuSkinPath}) {
        const auto* field = skinRegistry.fieldForFilePath(binding);
        require(
            field != nullptr && field->sectionId == QStringLiteral("skin") &&
                field->defaultValue.toString().isEmpty() &&
                std::get<settings::SettingsFilePathDefinition>(field->definition->payload)
                    .fileFilter.translated()
                    .contains(QStringLiteral("*.png *.jpg *.jpeg *.webp")),
            "toolbar and tray skins must have independent empty paths and supported image filters");
    }
    for (const auto binding : {settings::SettingsSliderBinding::SkinOpacity,
                               settings::SettingsSliderBinding::SkinBlurLevel,
                               settings::SettingsSliderBinding::SkinMaskOpacity}) {
        const auto* field = skinRegistry.fieldForSlider(binding);
        const auto* entry = field != nullptr
                                ? storage::ConfigurationSchema::entry(field->configurationKey)
                                : nullptr;
        require(field != nullptr && field->sectionId == QStringLiteral("skin") &&
                    entry != nullptr && entry->integerRange.has_value() &&
                    entry->integerRange->minimum == 0 && entry->integerRange->maximum == 100 &&
                    entry->integerRange->step == 1,
                "skin sliders must expose integral values from zero to one hundred");
        const int expectedDefault = binding == settings::SettingsSliderBinding::SkinOpacity ? 100
                                    : binding == settings::SettingsSliderBinding::SkinBlurLevel
                                        ? 0
                                        : 80;
        require(field->defaultValue.toInt() == expectedDefault,
                "skin sliders must retain the accepted defaults");
    }
    const auto* areaTypeHint =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                      QStringLiteral("interface.screenshot.area-type-hint")});
    require(areaTypeHint != nullptr &&
                areaTypeHint->configurationKey ==
                    QStringLiteral("screenshot_ui/area_type_hint_enabled") &&
                std::get<settings::SettingsSwitchDefinition>(areaTypeHint->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotAreaTypeHint,
            "screenshot interface settings must expose the area type hint switch");
    const auto* screenshotInterface =
        catalog.section(QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"));
    require(screenshotInterface != nullptr &&
                std::adjacent_find(
                    screenshotInterface->items.cbegin(), screenshotInterface->items.cend(),
                    [](const auto& first, const auto& second) {
                        return first.id ==
                                   QStringLiteral("interface.screenshot.show-guides-by-default") &&
                               second.id ==
                                   QStringLiteral("interface.screenshot.adaptive-guide-colors");
                    }) != screenshotInterface->items.cend(),
            "adaptive guide colors must appear immediately below show guides by default");
    const auto* adaptiveGuideColors =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                      QStringLiteral("interface.screenshot.adaptive-guide-colors")});
    require(
        adaptiveGuideColors != nullptr &&
            adaptiveGuideColors->configurationKey ==
                QStringLiteral("screenshot_ui/adaptive_guide_colors") &&
            std::get<settings::SettingsSwitchDefinition>(adaptiveGuideColors->payload).binding ==
                settings::SettingsSwitchBinding::AdaptiveGuideColors,
        "the adaptive guide colors switch must use its own setting");
    const auto* editSelectionToolbar =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                      QStringLiteral("interface.screenshot.show-edit-selection-toolbar")});
    require(
        editSelectionToolbar != nullptr &&
            editSelectionToolbar->configurationKey ==
                QStringLiteral("screenshot_ui/show_edit_selection_toolbar") &&
            std::get<settings::SettingsSwitchDefinition>(editSelectionToolbar->payload).binding ==
                settings::SettingsSwitchBinding::ShowEditSelectionToolbar &&
            storage::ConfigurationSchema::defaultValue(editSelectionToolbar->configurationKey)
                .toBool(),
        "screenshot interface settings must expose an enabled edit selection toolbar switch");
    require(std::adjacent_find(
                screenshotInterface->items.cbegin(), screenshotInterface->items.cend(),
                [](const auto& first, const auto& second) {
                    return first.id ==
                               QStringLiteral(
                                   "interface.screenshot.color-picker-center-guide-line-color") &&
                           second.id ==
                               QStringLiteral("interface.screenshot.show-edit-selection-toolbar");
                }) != screenshotInterface->items.cend(),
            "show edit selection toolbar must appear immediately below color picker guide color");
    require(
        std::adjacent_find(
            screenshotInterface->items.cbegin(), screenshotInterface->items.cend(),
            [](const auto& first, const auto& second) {
                return first.id == QStringLiteral("interface.screenshot.cursor-guide-line-color") &&
                       second.id ==
                           QStringLiteral("interface.screenshot.selection-center-guide-line-color");
            }) != screenshotInterface->items.cend(),
        "selection center guide color must appear immediately below cursor guide color");
    const auto gridGuideId = QStringLiteral("interface.screenshot.selection-grid-guide-line-color");
    require(
        std::adjacent_find(screenshotInterface->items.cbegin(), screenshotInterface->items.cend(),
                           [&gridGuideId](const auto& first, const auto& second) {
                               return first.id ==
                                          QStringLiteral("interface.screenshot."
                                                         "selection-center-guide-line-color") &&
                                      second.id == gridGuideId;
                           }) != screenshotInterface->items.cend(),
        "selection grid guide color must appear immediately below selection center guide color");
    const auto* gridGuide = catalog.item(
        {QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"), gridGuideId});
    require(gridGuide != nullptr &&
                gridGuide->configurationKey ==
                    QStringLiteral("screenshot_ui/selection_grid_guide_line_color") &&
                std::get<settings::SettingsColorDefinition>(gridGuide->payload).binding ==
                    settings::SettingsColorBinding::SelectionGridGuideLineColor &&
                std::get<settings::SettingsColorDefinition>(gridGuide->payload).alphaChannelEnabled,
            "the selection grid must expose a color picker with opacity");
#ifdef Q_OS_MACOS
    require(catalog.pages().size() == 19, "macOS includes Account and App Permissions");
#else
    require(catalog.pages().size() == 18, "other platforms include Account and pin management");
#endif

    for (const auto& pageId :
         {QStringLiteral("connections-services"), QStringLiteral("text-recognition-translation")}) {
        const auto* page = catalog.page(pageId);
        const auto& registry = settings::builtInSettingsRegistry();
        require(page != nullptr && page->kind == settings::SettingsPageKind::GeneratedSettings,
                "API and extended features must use generated settings pages");
        for (const auto& section : page->sections) {
            if (section.reset == settings::SettingsSectionReset::None) {
                continue;
            }
            const auto& indexes = registry.fieldsForReset(section.reset);
            require(indexes.size() == section.items.size(),
                    "category reset must cover exactly its generated fields");
            for (const int index : indexes) {
                const auto& field = registry.fields().at(index);
                require(field.pageId == pageId && field.sectionId == section.id &&
                            !field.configurationKey.isEmpty() && !field.defaultValue.isUndefined(),
                        "reset membership and defaults must come from the category schema");
            }
        }
    }

    const auto* extended = catalog.page(QStringLiteral("text-recognition-translation"));
    const auto* translationToggle =
        catalog.item({QStringLiteral("text-recognition-translation"), QStringLiteral("translation"),
                      QStringLiteral("extended-features.translation-page")});
    require(extended != nullptr &&
                extended->route == QStringLiteral("/settings/text-recognition-translation") &&
                translationToggle != nullptr &&
                translationToggle->title.translated() == QStringLiteral("Translation page") &&
                !snow_shot::storage::ConfigurationSchema::defaultValue(
                     translationToggle->configurationKey)
                     .toBool(true),
            "extended translation page exposes a persisted default-off toggle");
    const auto* jumpToggle =
        catalog.item({QStringLiteral("text-recognition-translation"), QStringLiteral("translation"),
                      QStringLiteral("extended-features.jump-to-translation-page")});
    const auto* extendedTranslation = catalog.section(
        QStringLiteral("text-recognition-translation"), QStringLiteral("translation"));
    require(jumpToggle != nullptr && extendedTranslation != nullptr &&
                extendedTranslation->items.size() == 3 &&
                extendedTranslation->items.at(1).id == jumpToggle->id &&
                jumpToggle->title.translated() == QStringLiteral("Jump to translation page") &&
                jumpToggle->configurationKey ==
                    QStringLiteral("extended_features/jump_to_translation_page") &&
                std::get<settings::SettingsSwitchDefinition>(jumpToggle->payload).binding ==
                    settings::SettingsSwitchBinding::JumpToTranslationPage &&
                !snow_shot::storage::ConfigurationSchema::defaultValue(jumpToggle->configurationKey)
                     .toBool(true),
            "OCR translation jump exposes an ordered persisted default-off switch");
    const auto* standaloneToggle =
        catalog.item({QStringLiteral("text-recognition-translation"), QStringLiteral("translation"),
                      QStringLiteral("extended-features.standalone-translation-window")});
    require(standaloneToggle &&
                standaloneToggle->title.translated() ==
                    QStringLiteral("Standalone translation window") &&
                standaloneToggle->configurationKey ==
                    QStringLiteral("extended_features/standalone_translation_window") &&
                !snow_shot::storage::ConfigurationSchema::defaultValue(
                     standaloneToggle->configurationKey)
                     .toBool(true),
            "standalone translation exposes a persisted default-off switch");
    const auto* quickModification =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.quick-selection-modification")});
    require(quickModification &&
                quickModification->configurationKey ==
                    QStringLiteral("screenshot/quick_selection_modification") &&
                storage::ConfigurationSchema::defaultValue(quickModification->configurationKey)
                    .toBool() &&
                std::get<settings::SettingsSwitchDefinition>(quickModification->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotQuickSelectionModification,
            "Screenshot must expose the persisted default-on quick selection modification switch");
    const auto* quickModificationSection =
        catalog.section(QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"));
    require(quickModificationSection &&
                quickModificationSection->title.translated() == QStringLiteral("Interaction") &&
                quickModificationSection->items.at(3).id == quickModification->id,
            "quick selection modification stays in screenshot interaction");
    const auto& crop = quickModificationSection->items.at(4);
    require(crop.id == QStringLiteral("screenshot.precise-scrolling-crop") &&
                crop.title.translated() ==
                    QStringLiteral("Precise cropping for scrolling screenshots") &&
                crop.description.translated() ==
                    QStringLiteral("Crop the image based on the actual distance the mouse moves "
                                   "for finer control over the crop position") &&
                crop.configurationKey == QStringLiteral("screenshot/precise_scrolling_crop") &&
                std::get<settings::SettingsSwitchDefinition>(crop.payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotPreciseScrollingCrop,
            "the precise scrolling crop switch must directly follow quick selection modification");
    screenshotInteractionCatalog();
    const auto* selectionResizeMode =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.selection-resize-mode")});
    require(
        selectionResizeMode != nullptr &&
            selectionResizeMode->configurationKey ==
                QStringLiteral("screenshot/selection_resize_mode") &&
            std::get<settings::SettingsSelectDefinition>(selectionResizeMode->payload).binding ==
                settings::SettingsSelectBinding::ScreenshotSelectionResizeMode,
        "function settings must expose the persisted selection resize mode in Screenshot");
    const auto& resizeModeOptions =
        std::get<settings::SettingsSelectDefinition>(selectionResizeMode->payload).options;
    require(resizeModeOptions.size() == 2 &&
                resizeModeOptions.at(0).value == QStringLiteral("follow_mouse_movement") &&
                resizeModeOptions.at(1).value == QStringLiteral("follow_mouse_position") &&
                storage::ConfigurationSchema::defaultValue(selectionResizeMode->configurationKey)
                        .toString() == QStringLiteral("follow_mouse_movement"),
            "selection resize mode must offer both follow styles and default to mouse movement");
    QSet<QString> itemIds;
    bool foundUpdates = false;
    QSet<QString> objectNames;
    for (const auto& page : catalog.pages()) {
        require(!page.id.isEmpty() && !page.route.isEmpty() && page.title.isValid() &&
                    page.description.isValid(),
                "page metadata must be complete");
        require(insertUnique(&objectNames, settings::generatedObjectName(
                                               QStringLiteral("settings-page"), page.id)),
                "generated page object names must be unique");
        for (const auto& section : page.sections) {
            require(
                insertUnique(&objectNames, settings::generatedObjectName(
                                               QStringLiteral("settings-section"),
                                               QStringLiteral("%1-%2").arg(page.id, section.id))),
                "generated section object names must be unique");
            for (const auto& item : section.items) {
                require(insertUnique(&itemIds, item.id), "catalog item IDs must be unique");
                require(insertUnique(&objectNames, settings::generatedObjectName(
                                                       QStringLiteral("settings-item"), item.id)),
                        "generated item object names must be unique");
                if (!item.configurationKey.isEmpty()) {
                    require(storage::ConfigurationSchema::entry(item.configurationKey) != nullptr,
                            "catalog persistence keys must resolve through ConfigurationSchema");
                }
                if (item.configurationKey == QStringLiteral("updates/mode")) {
                    const auto& select = std::get<settings::SettingsSelectDefinition>(item.payload);
#ifdef Q_OS_MACOS
                    require(select.binding == settings::SettingsSelectBinding::UpdateMode &&
                                select.options.size() == 3 &&
                                select.options[2].value == QStringLiteral("next_launch") &&
                                select.options[0].value == QStringLiteral("manual") &&
                                select.options[1].value == QStringLiteral("check") &&
                                storage::ConfigurationSchema::defaultValue(item.configurationKey) ==
                                    QStringLiteral("next_launch"),
                            "macOS exposes manual, check and next-launch policies");
                    const auto migrated = storage::ConfigurationSchema::normalize(
                        item.configurationKey, QStringLiteral("download"));
                    require(migrated.valid && migrated.changed &&
                                migrated.value == QStringLiteral("check"),
                            "legacy automatic download migrates to check");
                    const auto nextLaunch = storage::ConfigurationSchema::normalize(
                        item.configurationKey, QStringLiteral("next_launch"));
                    require(nextLaunch.valid && !nextLaunch.changed &&
                                nextLaunch.value == QStringLiteral("next_launch"),
                            "next-launch policy remains intact on macOS");
#else
                    require(select.binding == settings::SettingsSelectBinding::UpdateMode &&
                                select.options.size() == 4 &&
                                select.options[0].value == QStringLiteral("manual") &&
                                select.options[1].value == QStringLiteral("check") &&
                                select.options[2].value == QStringLiteral("download") &&
                                select.options[3].value == QStringLiteral("next_launch") &&
                                storage::ConfigurationSchema::defaultValue(item.configurationKey) ==
                                    QStringLiteral("next_launch"),
                            "update policy exposes all four modes with next-launch default");
#endif
                    foundUpdates = true;
                }
            }
        }
    }
    // Verify platform membership directly; shared features have their own binding and metadata
    // assertions, so adding one must not require maintaining an unrelated catalog-wide total.
    const QSet<QString> windowsOnlyItems{
        QStringLiteral("system.launch-as-administrator"),
        QStringLiteral("system.restart-as-administrator"),
        QStringLiteral("system.context-menu-mode"),
        QStringLiteral("system.default-app"),
        QStringLiteral("system.context-menu-options"),
        QStringLiteral("system.context-menu-merge"),
        QStringLiteral("windows-context-menu-shortcut.pin_to_screen"),
        QStringLiteral("windows-context-menu-shortcut.pin_to_screen_and_annotate"),
        QStringLiteral("windows-context-menu-shortcut.stitch_images"),
        QStringLiteral("windows-context-menu-shortcut.split_images"),
        QStringLiteral("windows-context-menu-shortcut.edit_images"),
        QStringLiteral("windows-context-menu-shortcut.compress_images"),
        QStringLiteral("screenshot.api-mode"),
        QStringLiteral("screen-recording.api-mode"),
        QStringLiteral("screenshot.window-element-api"),
        QStringLiteral("screenshot.restore-original-screen-colors"),
    };
    const QSet<QString> macOnlyItems{
        QStringLiteral("screen-recording"),
        QStringLiteral("accessibility"),
        QStringLiteral("input-monitoring"),
        QStringLiteral("microphone"),
    };
#ifdef Q_OS_MACOS
    const auto& expectedPlatformItems = macOnlyItems;
    const auto& excludedPlatformItems = windowsOnlyItems;
#else
    const auto& expectedPlatformItems = windowsOnlyItems;
    const auto& excludedPlatformItems = macOnlyItems;
#endif
    for (const auto& id : expectedPlatformItems)
        require(itemIds.remove(id), "catalog must contain each platform-specific setting");
    for (const auto& id : excludedPlatformItems)
        require(!itemIds.contains(id), "catalog must omit settings exclusive to another platform");
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    require(itemIds.remove(QStringLiteral("system.memory-optimization-policy")),
            "supported platforms must contain the memory optimization policy");
#endif
    require(itemIds.contains(QStringLiteral("general-shortcut.print")) &&
                !itemIds.contains(QStringLiteral("pin-to-screen-shortcut.print")),
            "printing must expose a single shared shortcut setting");
    require(itemIds.contains(QStringLiteral("screenshot-output.cloud-upload")) &&
                itemIds.contains(QStringLiteral("general-shortcut.upload_to_cloud")) &&
                !itemIds.contains(QStringLiteral("pin-to-screen-shortcut.upload_to_cloud")),
            "cloud upload must expose its configuration and a single shared shortcut");
    require(itemIds.contains(QStringLiteral("pin-to-screen.confirm-before-closing-window")) &&
                itemIds.contains(QStringLiteral("pin-to-screen.confirm-before-destroying-window")),
            "catalog must retain both independent pinned window confirmation settings");
    require(foundUpdates, "catalog must contain the update mode item");
    const auto* pinnedEditor =
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen-toolbar"),
                      QStringLiteral("interface.pin-to-screen.pinned-toolbar-editor")});
    require(pinnedEditor != nullptr &&
                pinnedEditor->configurationKey ==
                    QStringLiteral("pin_to_screen/action_tools_layout") &&
                std::get<settings::SettingsCustomDefinition>(pinnedEditor->payload).renderer ==
                    settings::SettingsCustomRenderer::PinnedToolbarEditor,
            "Interface Settings must expose the pinned editor in Pin to Screen");
    const auto* history =
        catalog.section(QStringLiteral("files-history"), QStringLiteral("history"));
    require(history != nullptr && history->items.size() >= 3 &&
                history->items[0].id == QStringLiteral("history.enabled") &&
                history->items[1].id == QStringLiteral("history.keep-permanently") &&
                history->items[2].id == QStringLiteral("history.compression-level"),
            "permanent history must follow persistent history in Storage and Privacy");
    const auto& retentionMode = history->items.front();
    const auto& modes = std::get<settings::SettingsSelectDefinition>(retentionMode.payload).options;
    require(retentionMode.title.translated() == QStringLiteral("Retain screenshot history") &&
                modes.size() == 3 && modes[0].value == QStringLiteral("full") &&
                modes[1].value == QStringLiteral("results_only") &&
                modes[2].value == QStringLiteral("disabled") &&
                storage::ConfigurationSchema::defaultValue(retentionMode.configurationKey) ==
                    QStringLiteral("full"),
            "history retention offers all three modes and defaults to full history");
    const auto& permanent = history->items[1];
    require(permanent.title.translated() == QStringLiteral("Keep records permanently") &&
                std::get<settings::SettingsSwitchDefinition>(permanent.payload).binding ==
                    settings::SettingsSwitchBinding::HistoryKeepPermanently &&
                storage::ConfigurationSchema::defaultValue(permanent.configurationKey) == false,
            "permanent history must be a default-off switch with the requested label");
    const auto& historyCompression = history->items[2];
    const auto& historyCompressionSelect =
        std::get<settings::SettingsSelectDefinition>(historyCompression.payload);
    require(historyCompression.title.translated() == QStringLiteral("Compression level") &&
                historyCompression.configurationKey ==
                    QStringLiteral("capture_history/compression_level") &&
                historyCompressionSelect.binding ==
                    settings::SettingsSelectBinding::HistoryCompressionLevel &&
                historyCompressionSelect.options.size() == 3 &&
                historyCompressionSelect.options[0].value == QStringLiteral("low") &&
                historyCompressionSelect.options[1].value == QStringLiteral("medium") &&
                historyCompressionSelect.options[2].value == QStringLiteral("high") &&
                storage::ConfigurationSchema::defaultValue(historyCompression.configurationKey) ==
                    QStringLiteral("medium"),
            "history compression must follow permanent history with a medium default");
    const auto* fill = catalog.item({QStringLiteral("text-recognition-translation"),
                                     QStringLiteral("interface-text-recognition"),
                                     QStringLiteral("interface.text-recognition.fill-style")});
    require(fill != nullptr && fill->title.translated() == QStringLiteral("Fill style"),
            "Interface Settings must expose the OCR Fill Style setting");
    const auto& fillSelect = std::get<settings::SettingsSelectDefinition>(fill->payload);
    require(fillSelect.binding == settings::SettingsSelectBinding::OcrFillStyle &&
                fillSelect.options.size() == 2 &&
                fillSelect.options[0].value == QStringLiteral("blur") &&
                fillSelect.options[1].value == QStringLiteral("background_fill") &&
                storage::ConfigurationSchema::defaultValue(fill->configurationKey) ==
                    QStringLiteral("background_fill"),
            "OCR Fill Style must offer Blur and Background Fill, defaulting to Background Fill");
    const auto* saveDialog =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot.save-as-file-dialog")});
    require(saveDialog &&
                saveDialog->configurationKey == QStringLiteral("screenshot/save_as_file_dialog"),
            "Save as file dialog must be in screenshot output settings");
    const auto& saveSelect = std::get<settings::SettingsSelectDefinition>(saveDialog->payload);
    require(saveSelect.binding == settings::SettingsSelectBinding::ScreenshotSaveAsFileDialog &&
                saveSelect.options.size() == 2 &&
                saveSelect.options[0].value == QStringLiteral("system") &&
                saveSelect.options[1].value == QStringLiteral("snow_shot"),
            "save dialog options are incorrect");
    const auto* apiMode =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("capture-compatibility"),
                      QStringLiteral("screenshot.api-mode")});
#ifdef Q_OS_MACOS
    require(apiMode == nullptr, "macOS must omit Windows-only capture backends");
#else
    require(apiMode != nullptr &&
                apiMode->title.translated() == QStringLiteral("Screenshot capture API") &&
                apiMode->configurationKey == QStringLiteral("screenshot/api_mode") &&
                std::get<settings::SettingsSelectDefinition>(apiMode->payload).binding ==
                    settings::SettingsSelectBinding::ScreenshotApiMode,
            "capture API and color restoration must share the system screenshot section");
#endif
    const auto* windowElementApi =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("capture-compatibility"),
                      QStringLiteral("screenshot.window-element-api")});
#ifdef Q_OS_MACOS
    require(windowElementApi == nullptr, "macOS must omit the Windows-only element API setting");
#else
    const auto* windowElementSelect =
        windowElementApi != nullptr
            ? std::get_if<settings::SettingsSelectDefinition>(&windowElementApi->payload)
            : nullptr;
    require(windowElementApi != nullptr && windowElementSelect != nullptr &&
                windowElementApi->title.translated() == QStringLiteral("Window element API") &&
                windowElementApi->configurationKey ==
                    QStringLiteral("screenshot/window_element_api") &&
                windowElementSelect->binding == settings::SettingsSelectBinding::WindowElementApi &&
                windowElementSelect->options.size() == 2 &&
                windowElementSelect->options.at(0).value == QStringLiteral("msaa") &&
                windowElementSelect->options.at(0).label.translated() == QStringLiteral("MSAA") &&
                windowElementSelect->options.at(1).value == QStringLiteral("uia") &&
                windowElementSelect->options.at(1).label.translated() == QStringLiteral("UIA") &&
                storage::ConfigurationSchema::defaultValue(windowElementApi->configurationKey) ==
                    QStringLiteral("uia"),
            "system Screenshot settings must expose MSAA and UIA with UIA as the default");
#endif
    const auto* colorRestoration =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("capture-compatibility"),
                      QStringLiteral("screenshot.restore-original-screen-colors")});
#ifdef Q_OS_MACOS
    require(colorRestoration == nullptr, "macOS must omit Windows color restoration");
#else
    require(colorRestoration != nullptr &&
                colorRestoration->configurationKey ==
                    QStringLiteral("screenshot/restore_original_screen_colors") &&
                std::get<settings::SettingsSwitchDefinition>(colorRestoration->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors,
            "screen color restoration must be a system screenshot switch");
#endif
    const auto* captureCursor =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-capture"),
                      QStringLiteral("screenshot.capture-cursor")});
    const auto* screenshotCaptureSection =
        catalog.section(QStringLiteral("screenshots"), QStringLiteral("screenshot-capture"));
    require(captureCursor != nullptr && screenshotCaptureSection != nullptr &&
                screenshotCaptureSection->title.translated() == QStringLiteral("Capture content") &&
                screenshotCaptureSection->items.size() == 2 &&
                screenshotCaptureSection->items.at(0).id ==
                    QStringLiteral("screenshot.capture-cursor") &&
                captureCursor->title.translated() == QStringLiteral("Show cursor") &&
                captureCursor->description.translated() ==
                    QStringLiteral("Choose when to show the captured mouse cursor by default") &&
                captureCursor->configurationKey == QStringLiteral("screenshot/capture_cursor") &&
                std::get<settings::SettingsMultiSelectDefinition>(captureCursor->payload).binding ==
                    settings::SettingsMultiSelectBinding::ScreenshotShowCursor &&
                storage::ConfigurationSchema::defaultValue(captureCursor->configurationKey) ==
                    QJsonArray{},
            "cursor capture must remain an ordinary capture option in "
            "Screenshot settings");
    const auto* scrollingUiCapture =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-capture"),
                      QStringLiteral("screenshot.capture-ui-in-scrolling-screenshot")});
    require(scrollingUiCapture != nullptr &&
                screenshotCaptureSection->items.at(1).id ==
                    QStringLiteral("screenshot.capture-ui-in-scrolling-screenshot") &&
                scrollingUiCapture->title.translated() ==
                    QStringLiteral("Capture UI during scrolling screenshots") &&
                scrollingUiCapture->configurationKey ==
                    QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot") &&
                std::get<settings::SettingsSwitchDefinition>(scrollingUiCapture->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot &&
                storage::ConfigurationSchema::defaultValue(scrollingUiCapture->configurationKey)
                    .toBool(),
            "scrolling screenshot UI capture must be the enabled final switch in system Screenshot "
            "settings");
    const auto* recordingToolbarCapture = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-capture"),
         QStringLiteral("screen-recording.capture-toolbar")});
    const auto* recordingCaptureSection = catalog.section(
        QStringLiteral("screen-recording"), QStringLiteral("screen-recording-capture"));
    const auto* recordingApiMode = catalog.item({QStringLiteral("screen-recording"),
                                                 QStringLiteral("screen-recording-capture"),
                                                 QStringLiteral("screen-recording.api-mode")});
#ifdef Q_OS_MACOS
    require(recordingApiMode == nullptr, "macOS must omit Windows-only recording APIs");
#else
    require(recordingApiMode != nullptr &&
                recordingApiMode->configurationKey == QStringLiteral("screen_recording/api_mode") &&
                recordingApiMode->title.translated() == QStringLiteral("Recording capture API"),
            "system Screen recording must expose its own API mode");
    const auto& recordingApiSelect =
        std::get<settings::SettingsSelectDefinition>(recordingApiMode->payload);
    require(recordingApiSelect.binding == settings::SettingsSelectBinding::ScreenRecordingApiMode &&
                recordingApiSelect.options.size() == 3 &&
                recordingApiSelect.options[0].value == QStringLiteral("dxgi") &&
                recordingApiSelect.options[1].value == QStringLiteral("wgc") &&
                recordingApiSelect.options[2].value == QStringLiteral("gdi") &&
                storage::ConfigurationSchema::defaultValue(recordingApiMode->configurationKey) ==
                    QStringLiteral("wgc"),
            "recording API mode must offer exactly DXGI, WGC, GDI and default to WGC");
#endif
    require(
        recordingToolbarCapture != nullptr && recordingCaptureSection != nullptr &&
            recordingCaptureSection->title.translated() == QStringLiteral("Recording content") &&
            recordingCaptureSection->reset ==
                settings::SettingsSectionReset::ScreenRecordingCapture &&
            recordingCaptureSection->items.size() == (recordingApiMode != nullptr ? 2 : 1) &&
            recordingCaptureSection->items.last().id == recordingToolbarCapture->id &&
            (recordingApiMode == nullptr ||
             recordingCaptureSection->items.first().id == recordingApiMode->id) &&
            recordingToolbarCapture->title.translated() ==
                QStringLiteral("Capture toolbar during recording") &&
            recordingToolbarCapture->configurationKey ==
                QStringLiteral("screen_recording/capture_toolbar_in_recording") &&
            std::get<settings::SettingsSwitchDefinition>(recordingToolbarCapture->payload)
                    .binding == settings::SettingsSwitchBinding::ScreenRecordingCaptureToolbar &&
            storage::ConfigurationSchema::defaultValue(recordingToolbarCapture->configurationKey)
                .toBool(),
        "system Screen recording settings must expose the enabled toolbar capture switch");
    require(catalog.item({QStringLiteral("screen-recording"),
                          QStringLiteral("screen-recording-settings"),
                          QStringLiteral("screen-recording.hide-toolbar")}) == nullptr,
            "the retired hide-toolbar switch must no longer appear in Function settings");
    const auto* separateAudio = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-settings"),
         QStringLiteral("screen-recording.separate-audio-tracks")});
    require(
        separateAudio != nullptr &&
            separateAudio->configurationKey ==
                QStringLiteral("screen_recording/separate_audio_tracks") &&
            std::get<settings::SettingsSwitchDefinition>(separateAudio->payload).binding ==
                settings::SettingsSwitchBinding::SeparateRecordingAudioTracks &&
            !storage::ConfigurationSchema::defaultValue(separateAudio->configurationKey).toBool(),
        "separate recording audio tracks must be an opt-in setting");
    const auto* loopImages =
        catalog.item({QStringLiteral("screen-recording"), QStringLiteral("animated-images"),
                      QStringLiteral("screen-recording.loop-animated-images")});
    require(loopImages != nullptr &&
                loopImages->configurationKey ==
                    QStringLiteral("screen_recording/loop_animated_images") &&
                std::get<settings::SettingsSwitchDefinition>(loopImages->payload).binding ==
                    settings::SettingsSwitchBinding::LoopAnimatedImages &&
                storage::ConfigurationSchema::defaultValue(loopImages->configurationKey).toBool(),
            "screen recording must expose the enabled-by-default animated image loop switch");
    const auto* recordingSection =
        catalog.section(QStringLiteral("screen-recording"), QStringLiteral("animated-images"));
    require(recordingSection != nullptr, "animated image section must exist");
    const auto frameRate = std::find_if(
        recordingSection->items.cbegin(), recordingSection->items.cend(), [](const auto& item) {
            return item.id == QStringLiteral("screen-recording.animated-image-frame-rate");
        });
    require(frameRate != recordingSection->items.cend() &&
                std::next(frameRate) != recordingSection->items.cend() &&
                std::next(frameRate)->id == QStringLiteral("screen-recording.loop-animated-images"),
            "loop switch must immediately follow animated image frame rate");
    const auto* functionPage = catalog.page(QStringLiteral("screenshots"));
    const auto* shutterSound =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.shutter-sound-notification")});
    const auto* screenshotSound =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.screenshot-sound-notification")});
    const auto* confirmShortcutExit =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"),
                      QStringLiteral("screenshot.confirm-before-exiting-via-shortcut")});
    const auto* screenshotSettings =
        catalog.section(QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"));
    const auto shutterItem =
        screenshotSettings != nullptr
            ? std::find_if(screenshotSettings->items.cbegin(), screenshotSettings->items.cend(),
                           [](const auto& item) {
                               return item.id ==
                                      QStringLiteral("screenshot.shutter-sound-notification");
                           })
            : decltype(screenshotSettings->items.cbegin()){};
    require(screenshotSettings != nullptr && shutterItem != screenshotSettings->items.cend() &&
                screenshotSound == nullptr,
            "screenshot settings must expose only the combined shutter sound field");
    const auto shutterOnExport = std::next(shutterItem);
    require(shutterOnExport != screenshotSettings->items.cend() &&
                shutterOnExport->id == QStringLiteral("screenshot.play-shutter-sound-on-export") &&
                shutterOnExport->title.translated() ==
                    QStringLiteral("Play shutter sound on export") &&
                shutterOnExport->configurationKey ==
                    QStringLiteral("screenshot/play_shutter_sound_on_export") &&
                std::get<settings::SettingsSwitchDefinition>(shutterOnExport->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport,
            "the shutter sound export switch must immediately follow the scenario selection");
    const auto confirmItem = std::next(shutterOnExport);
    require(confirmItem != screenshotSettings->items.cend() &&
                confirmItem->id == QStringLiteral("screenshot.confirm-before-exiting-via-shortcut"),
            "shortcut exit confirmation must immediately follow the shutter sound export switch");
    const auto qrItem = std::next(confirmItem);
    require(qrItem != screenshotSettings->items.cend() &&
                qrItem->id == QStringLiteral("screenshot.auto-recognize-qr-code") &&
                qrItem->title.translated() == QStringLiteral("Auto-recognize QR code") &&
                storage::ConfigurationSchema::defaultValue(qrItem->configurationKey).toBool() &&
                std::get<settings::SettingsSwitchDefinition>(qrItem->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode,
            "enabled automatic QR recognition must immediately follow shortcut exit confirmation");
    require(shutterSound != nullptr &&
                shutterSound->title.translated() == QStringLiteral("Shutter sound notification") &&
                shutterSound->configurationKey ==
                    QStringLiteral("screenshot/shutter_sound_notification") &&
                std::get<settings::SettingsMultiSelectDefinition>(shutterSound->payload).binding ==
                    settings::SettingsMultiSelectBinding::ScreenshotShutterSoundNotification,
            "Function Screenshot settings must expose the shutter notification multi-select");
    require(
        confirmShortcutExit != nullptr &&
            confirmShortcutExit->title.translated() ==
                QStringLiteral("Confirm before exiting screenshot via shortcut") &&
            confirmShortcutExit->description.translated() ==
                QStringLiteral("Ask for confirmation when using the cancel screenshot shortcut") &&
            confirmShortcutExit->configurationKey ==
                QStringLiteral("screenshot/confirm_before_exiting_via_shortcut") &&
            std::get<settings::SettingsSwitchDefinition>(confirmShortcutExit->payload).binding ==
                settings::SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut &&
            !storage::ConfigurationSchema::defaultValue(confirmShortcutExit->configurationKey)
                 .toBool(),
        "Function Screenshot settings must expose the disabled shortcut exit confirmation");
    const QStringList expectedSections{
        QStringLiteral("screenshot-settings"),
        QStringLiteral("interface-screenshot"),
        QStringLiteral("screenshot-action-toolbar"),
        QStringLiteral("drawing-settings"),
        QStringLiteral("drawing"),
        QStringLiteral("screenshot-capture"),
#ifndef Q_OS_MACOS
        QStringLiteral("capture-compatibility"),
#endif
    };
    require(functionPage->sections.size() == expectedSections.size(), "screenshot section count");
    for (qsizetype i = 0; i < expectedSections.size(); ++i)
        require(functionPage->sections.at(i).id == expectedSections.at(i),
                "screenshot section order");
    const auto& recognition = *catalog.section(QStringLiteral("text-recognition-translation"),
                                               QStringLiteral("text-recognition-settings"));
    require(recognition.reset == settings::SettingsSectionReset::TextRecognitionBehavior &&
                recognition.title.translated() == QStringLiteral("Recognition output") &&
                recognition.items.size() == 4,
            "dedicated recognition behavior section");
    const auto& recognitionSave = recognition.items.front();
    require(
        recognitionSave.title.translated() ==
                QStringLiteral("Export recognition result as image") &&
            recognitionSave.description.translated() ==
                QStringLiteral("Include recognition results when exporting an image with the text "
                               "recognition tool active") &&
            std::get<settings::SettingsSwitchDefinition>(recognitionSave.payload).binding ==
                settings::SettingsSwitchBinding::SaveRecognitionResultAsImage &&
            storage::ConfigurationSchema::defaultValue(recognitionSave.configurationKey).toBool(),
        "recognition save switch must default on");
    const auto& recognitionPreview = recognition.items.back();
    require(recognitionPreview.id ==
                    QStringLiteral("text-recognition.show-original-image-preview") &&
                recognitionPreview.title.translated() ==
                    QStringLiteral("Show original image preview") &&
                recognitionPreview.configurationKey ==
                    QStringLiteral("text_recognition/show_original_image_preview") &&
                std::get<settings::SettingsSwitchDefinition>(recognitionPreview.payload).binding ==
                    settings::SettingsSwitchBinding::ShowOriginalImagePreview &&
                storage::ConfigurationSchema::defaultValue(recognitionPreview.configurationKey)
                    .toBool(),
            "original image preview belongs to recognition behavior and defaults on");
    ocrDefaultOptionsShareToolbarSource(catalog);
    const auto* translation = catalog.item({QStringLiteral("text-recognition-translation"),
                                            QStringLiteral("translation-settings"),
                                            QStringLiteral("translation.original-image")});
    require(translation != nullptr &&
                translation->title.translated() ==
                    QStringLiteral("Show translation on the original image by default") &&
                translation->configurationKey ==
                    QStringLiteral("screenshot_translation/original_image_translation") &&
                std::get<settings::SettingsSwitchDefinition>(translation->payload).binding ==
                    settings::SettingsSwitchBinding::OriginalImageTranslation &&
                catalog.section(QStringLiteral("text-recognition-translation"),
                                QStringLiteral("translation-settings"))
                        ->reset == settings::SettingsSectionReset::Translation &&
                storage::ConfigurationSchema::defaultValue(translation->configurationKey).toBool(),
            "Translation should expose its own default-on switch and section reset");
    const auto* copyImage = catalog.item({QStringLiteral("text-recognition-translation"),
                                          QStringLiteral("translation-settings"),
                                          QStringLiteral("translation.copy-results-as-image")});
    require(copyImage &&
                std::get<settings::SettingsSwitchDefinition>(copyImage->payload).binding ==
                    settings::SettingsSwitchBinding::CopyTranslationResultsAsImage &&
                storage::ConfigurationSchema::defaultValue(copyImage->configurationKey).toBool(),
            "translation image copy has an independent default-on switch");
    const auto& translationItems = catalog
                                       .section(QStringLiteral("text-recognition-translation"),
                                                QStringLiteral("translation-settings"))
                                       ->items;
    const auto originalIndex =
        std::find_if(translationItems.cbegin(), translationItems.cend(), [](const auto& item) {
            return item.id == QStringLiteral("translation.original-image");
        });
    require(originalIndex != translationItems.cend() &&
                std::next(originalIndex) != translationItems.cend() &&
                std::next(originalIndex)->id == copyImage->id,
            "translation image copy appears immediately below original image translation");
    const auto* layout = catalog.item({QStringLiteral("text-recognition-translation"),
                                       QStringLiteral("translation-settings"),
                                       QStringLiteral("translation.layout-processing")});
    require(
        layout != nullptr && layout->title.translated() == QStringLiteral("Layout processing") &&
            layout->configurationKey == QStringLiteral("screenshot_translation/layout_processing"),
        "Translation should expose layout processing");
    const auto& layoutOptions =
        std::get<settings::SettingsSelectDefinition>(layout->payload).options;
    require(layoutOptions.size() == 2 && layoutOptions[0].value == QStringLiteral("smart_merge") &&
                layoutOptions[0].label.translated() == QStringLiteral("Smart merge") &&
                layoutOptions[1].value == QStringLiteral("original") &&
                layoutOptions[1].label.translated() == QStringLiteral("Original"),
            "layout processing must expose Smart Merge and Original");
    const auto* encodingPreset =
        catalog.item({QStringLiteral("screen-recording"), QStringLiteral("encoding"),
                      QStringLiteral("screen-recording.encoding-preset")});
    require(encodingPreset != nullptr,
            "Function settings must expose the video encoding preset selector");
    const auto* videoQuality = catalog.item({QStringLiteral("screen-recording"),
                                             QStringLiteral("screen-recording-settings"),
                                             QStringLiteral("screen-recording.video-quality")});
    require(videoQuality != nullptr &&
                videoQuality->configurationKey ==
                    QStringLiteral("screen_recording/video_quality") &&
                std::get<settings::SettingsSliderDefinition>(videoQuality->payload).binding ==
                    settings::SettingsSliderBinding::ScreenRecordingVideoQuality,
            "Function settings must expose the MP4 quality slider");
    const auto& recordingItems = catalog
                                     .section(QStringLiteral("screen-recording"),
                                              QStringLiteral("screen-recording-settings"))
                                     ->items;
    const auto videoQualityPosition =
        std::find_if(recordingItems.cbegin(), recordingItems.cend(),
                     [&](const auto& item) { return item.id == videoQuality->id; });
    require(!itemIds.contains(QStringLiteral("screen-recording.mouse-effects-frame-rate")),
            "mouse effects frame rate belongs only in the effect settings dialog");
    require(std::distance(videoQualityPosition, recordingItems.cend()) >= 5 &&
                std::next(videoQualityPosition)->configurationKey ==
                    QStringLiteral("screen_recording/microphone_device_id") &&
                std::next(videoQualityPosition, 2)->configurationKey ==
                    QStringLiteral("screen_recording/microphone_noise_reduction") &&
                std::next(videoQualityPosition, 3)->configurationKey ==
                    QStringLiteral("screen_recording/audio_quality") &&
                std::next(videoQualityPosition, 4)->configurationKey ==
                    QStringLiteral("screen_recording/separate_audio_tracks") &&
                storage::ConfigurationSchema::defaultValue(
                    std::next(videoQualityPosition, 3)->configurationKey)
                        .toString() == QStringLiteral("high"),
            "microphone device and noise reduction precede audio quality and separate tracks");
    const auto& reduction =
        std::get<settings::SettingsSelectDefinition>(std::next(videoQualityPosition, 2)->payload);
    QStringList reductionValues;
    for (const auto& option : reduction.options)
        reductionValues.append(option.value.toString());
    require(reduction.binding ==
                    settings::SettingsSelectBinding::ScreenRecordingMicrophoneNoiseReduction &&
                reductionValues == QStringList{QStringLiteral("disabled"), QStringLiteral("low"),
                                               QStringLiteral("medium"), QStringLiteral("high")},
            "microphone suppression levels appear in order of increasing strength");
    const auto& microphone =
        std::get<settings::SettingsSelectDefinition>(std::next(videoQualityPosition)->payload);
    require(microphone.source == settings::SettingsSelectSource::LocalDevices &&
                microphone.refreshOnOpen() && microphone.fitPopupToContents &&
                microphone.options.size() == 1 &&
                microphone.options.first().value == QStringLiteral("") &&
                microphone.options.first().label.translated() == QStringLiteral("Default device"),
            "microphone choices start with a translated default before dynamic inputs");
    const auto& encodingPresetOptions =
        std::get<settings::SettingsSelectDefinition>(encodingPreset->payload).options;
    require(encodingPresetOptions.size() == 5 &&
                encodingPresetOptions.at(0).value == QStringLiteral("ultrafast") &&
                encodingPresetOptions.at(0).label.translated() == QStringLiteral("Ultra fast") &&
                encodingPresetOptions.at(1).value == QStringLiteral("veryfast") &&
                encodingPresetOptions.at(1).label.translated() == QStringLiteral("Very fast") &&
                encodingPresetOptions.at(2).value == QStringLiteral("medium") &&
                encodingPresetOptions.at(2).label.translated() == QStringLiteral("Medium") &&
                encodingPresetOptions.at(3).value == QStringLiteral("veryslow") &&
                encodingPresetOptions.at(3).label.translated() == QStringLiteral("Very slow") &&
                encodingPresetOptions.at(4).value == QStringLiteral("placebo") &&
                encodingPresetOptions.at(4).label.translated() ==
                    QStringLiteral("Maximum compression"),
            "encoding preset labels must be localized independently of their persisted values");
    require(
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen-settings"),
                      QStringLiteral("pin-to-screen.mouse-wheel-zoom-mode")}) != nullptr &&
            catalog.item({QStringLiteral("pinned-windows"),
                          QStringLiteral("pin-to-screen-settings"),
                          QStringLiteral("pin-to-screen.automatic-text-recognition")}) != nullptr &&
            catalog.item({QStringLiteral("pinned-windows"),
                          QStringLiteral("pin-to-screen-settings"),
                          QStringLiteral("pin-to-screen.auto-resize-window")}) != nullptr &&
            catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                          QStringLiteral("drawing.quick-selection-disabled-tools")}) != nullptr &&
            catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                          QStringLiteral("drawing.remember-last-used-tool")}) != nullptr &&
            catalog.item({QStringLiteral("desktop-tools"), QStringLiteral("tray"),
                          QStringLiteral("tray.left-click-action")}) != nullptr &&
            catalog.item({QStringLiteral("desktop-tools"), QStringLiteral("tray"),
                          QStringLiteral("tray.menu-options")}) != nullptr,
        "Function settings must own the moved Pin to screen, Drawing, and Tray controls");

    const auto* rememberLastUsedTool =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                      QStringLiteral("drawing.remember-last-used-tool")});
    require(
        rememberLastUsedTool != nullptr &&
            rememberLastUsedTool->configurationKey ==
                QStringLiteral("drawing/remember_last_used_tool") &&
            std::get<settings::SettingsSwitchDefinition>(rememberLastUsedTool->payload).binding ==
                settings::SettingsSwitchBinding::DrawingRememberLastUsedTool &&
            !storage::ConfigurationSchema::defaultValue(rememberLastUsedTool->configurationKey)
                 .toBool(),
        "Drawing settings must expose the default-off remembered drawing tool switch");

    const auto* firstToolbarGroupButton =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                      QStringLiteral("drawing.always-show-first-toolbar-group-button")});
    const auto& drawingSettingsSection =
        *catalog.section(QStringLiteral("screenshots"), QStringLiteral("drawing-settings"));
    const auto* deleteTextAfterCursor =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                      QStringLiteral("drawing.delete-text-after-cursor")});
    require(
        deleteTextAfterCursor != nullptr &&
            deleteTextAfterCursor->title.translated() ==
                QStringLiteral("Delete text after the cursor") &&
            deleteTextAfterCursor->configurationKey ==
                QStringLiteral("drawing/delete_text_after_cursor") &&
            std::get<settings::SettingsSwitchDefinition>(deleteTextAfterCursor->payload).binding ==
                settings::SettingsSwitchBinding::DrawingDeleteTextAfterCursor &&
            storage::ConfigurationSchema::defaultValue(deleteTextAfterCursor->configurationKey)
                .toBool() &&
            drawingSettingsSection.items.at(2).id ==
                QStringLiteral("drawing.quick-selection-disabled-tools") &&
            drawingSettingsSection.items.at(3).id == deleteTextAfterCursor->id,
        "the default-on Delete text switch must immediately follow quick selection");
    const auto* cursorType =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                      QStringLiteral("drawing.crosshair-cursor-type")});
    require(cursorType != nullptr &&
                cursorType->title.translated() == QStringLiteral("Crosshair cursor type") &&
                cursorType->configurationKey == QStringLiteral("drawing/crosshair_cursor_type") &&
                drawingSettingsSection.items.size() == 14 &&
                drawingSettingsSection.items.at(4).id == cursorType->id,
            "crosshair cursor type must immediately follow Delete text after the cursor");
    const auto& cursorSelect = std::get<settings::SettingsSelectDefinition>(cursorType->payload);
    const auto& types = cursorSelect.options;
    require(cursorSelect.binding == settings::SettingsSelectBinding::DrawingCursorMode &&
                types.size() == 3 && types[0].value == QStringLiteral("plain") &&
                types[0].label.translated() == QStringLiteral("Plain") &&
                types[1].value == QStringLiteral("stroke_preview") &&
                types[1].label.translated() == QStringLiteral("Stroke style preview") &&
                types[2].value == QStringLiteral("brush_tip_preview") &&
                types[2].label.translated() == QStringLiteral("Brush tip style preview"),
            "crosshair options must list plain, stroke and brush tip in order");
    require(
        firstToolbarGroupButton != nullptr &&
            firstToolbarGroupButton->configurationKey ==
                QStringLiteral("drawing/always_show_first_toolbar_group_button") &&
            firstToolbarGroupButton->description.translated() ==
                QStringLiteral("Each group's main button shows the active tool's icon and tooltip. "
                               "When the group has no active tool, it shows the first item in its "
                               "popover") &&
            std::get<settings::SettingsSwitchDefinition>(firstToolbarGroupButton->payload)
                    .binding ==
                settings::SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton &&
            !storage::ConfigurationSchema::defaultValue(firstToolbarGroupButton->configurationKey)
                 .toBool() &&
            drawingSettingsSection.items.at(5).id == rememberLastUsedTool->id &&
            drawingSettingsSection.items.at(6).id == firstToolbarGroupButton->id,
        "the default-off first toolbar group button switch must follow Remember last used tool");
    const auto* automaticSelection =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing-settings"),
                      QStringLiteral("drawing.automatically-select-newly-created-elements")});
    require(
        automaticSelection != nullptr &&
            automaticSelection->title.translated() ==
                QStringLiteral("Automatically select newly created elements") &&
            automaticSelection->configurationKey ==
                QStringLiteral("drawing/automatically_select_newly_created_elements") &&
            std::get<settings::SettingsSwitchDefinition>(automaticSelection->payload).binding ==
                settings::SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements &&
            !storage::ConfigurationSchema::defaultValue(automaticSelection->configurationKey)
                 .toBool() &&
            drawingSettingsSection.items.at(0).id == automaticSelection->id,
        "the default-off automatic selection switch must come first");
    const auto& exclusions = drawingSettingsSection.items.at(1);
    require(
        exclusions.id == QStringLiteral("drawing.automatic-selection-excluded-tools") &&
            exclusions.title.translated() ==
                QStringLiteral("Tools excluded from automatic selection") &&
            exclusions.configurationKey ==
                QStringLiteral("drawing/automatic_selection_excluded_tools") &&
            std::get<settings::SettingsMultiSelectDefinition>(exclusions.payload).binding ==
                settings::SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools &&
            storage::ConfigurationSchema::defaultValue(exclusions.configurationKey).toArray() ==
                QJsonArray{QStringLiteral("free-draw"), QStringLiteral("pen-filter"),
                           QStringLiteral("text"), QStringLiteral("speech-bubble")},
        "automatic selection exclusions must follow the switch and include the four default tools");
    const auto* exclusionField = settings::builtInSettingsRegistry().fieldForMultiSelect(
        settings::SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools);
    require(
        exclusionField != nullptr && exclusionField->definition->id == exclusions.id &&
            exclusionField->reset == settings::SettingsSectionReset::AnnotationTools,
        "automatic selection exclusions must have a registered resettable multi-select binding");
    const auto& paletteRegistry = settings::builtInSettingsRegistry();
    for (const auto binding : {settings::SettingsColorPaletteBinding::StrokeColors,
                               settings::SettingsColorPaletteBinding::FillColors,
                               settings::SettingsColorPaletteBinding::HighlightColors}) {
        const auto* field = paletteRegistry.fieldForColorPalette(binding);
        require(field != nullptr && field->pageId == QStringLiteral("screenshots") &&
                    field->sectionId == QStringLiteral("drawing-settings") &&
                    field->kind == settings::SettingsFieldKind::ColorPalette &&
                    field->reset == settings::SettingsSectionReset::AnnotationTools &&
                    field->defaultValue.toArray().size() == 5 &&
                    std::get<settings::SettingsColorPaletteDefinition>(field->definition->payload)
                            .colorCount == 5,
                "stroke, fill and highlight palettes expose five resettable color settings");
    }
    const auto& highlightPresets = drawingSettingsSection.items.at(10);
    require(drawingSettingsSection.items.at(9).id == QStringLiteral("drawing.fill-color-presets") &&
                highlightPresets.id == QStringLiteral("drawing.highlight-color-presets") &&
                highlightPresets.title.translated() == QStringLiteral("Highlight color presets") &&
                highlightPresets.configurationKey ==
                    QStringLiteral("screenshot/highlight_color_presets") &&
                std::get<settings::SettingsColorPaletteDefinition>(highlightPresets.payload)
                        .buttonLabel.translated() == QStringLiteral("Highlight color preset %1"),
            "highlight presets must immediately follow fill presets with accessible slot labels");
    using storage::drawing_presets::Group;
    int presetIndex = 11;
    for (const auto group : {Group::StrokeWidth, Group::Size, Group::WatermarkFontSize}) {
        const auto* field = paletteRegistry.fieldForNumericPresets(group);
        const auto& item = drawingSettingsSection.items.at(presetIndex++);
        require(field && field->id == item.id &&
                    field->reset == settings::SettingsSectionReset::AnnotationTools &&
                    std::get<settings::SettingsNumericPresetsDefinition>(item.payload).binding ==
                        group,
                "numeric presets follow highlight colors in drawing settings and reset with them");
    }

    require(
        !catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen-settings"),
                       QStringLiteral("pin-to-screen.double-click-action")}) &&
            !catalog.item({QStringLiteral("pinned-windows"),
                           QStringLiteral("pin-to-screen-settings"),
                           QStringLiteral("pin-to-screen.middle-mouse-button-action")}),
        "only Mouse operations configures pin click gestures");

    const auto* storagePage = catalog.page(QStringLiteral("files-history"));
    const auto* imageFormat =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.image-format")});
    const auto* imageDirectory =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.image-save-directory")});
    const auto* copyImageFile =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot.copy-image-file-to-clipboard")});
    const auto* videoFilename =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screen-recording-output"),
                      QStringLiteral("screen-recording-output.video-filename-format")});
    require(
        storagePage != nullptr && storagePage->sections.size() == 6 &&
            storagePage->sections.at(0).id == QStringLiteral("screenshots") &&
            storagePage->sections.at(2).id == QStringLiteral("screen-recording-output") &&
            storagePage->sections.at(3).id == QStringLiteral("history") &&
            storagePage->sections.at(3).title.source != nullptr &&
            QString::fromLatin1(storagePage->sections.at(3).title.source) ==
                QStringLiteral("Screenshot history") &&
            storagePage->sections.at(4).id == QStringLiteral("pinned-history") &&
            storagePage->sections.at(5).id == QStringLiteral("storage-status") &&
            imageFormat != nullptr && imageDirectory != nullptr && copyImageFile != nullptr &&
            saveDialog != nullptr && videoFilename != nullptr &&
            storagePage->sections.at(0).title.translated() == QStringLiteral("Image export") &&
            storagePage->sections.at(0).searchDescription.translated() ==
                QStringLiteral(
                    "Shared image export settings for screenshot and pin-to-screen windows") &&
            storagePage->sections.at(0).reset == settings::SettingsSectionReset::ScreenshotOutput &&
            storagePage->sections.at(1).id == QStringLiteral("export-tasks") &&
            storagePage->sections.at(0).items.at(0).id == copyImageFile->id &&
            storagePage->sections.at(0).items.at(1).id == saveDialog->id &&
            storagePage->sections.at(0).items.at(2).id ==
                QStringLiteral("screenshot.show-save-result") &&
            storagePage->sections.at(0).items.at(3).id == imageDirectory->id &&
            std::get<settings::SettingsSwitchDefinition>(copyImageFile->payload).binding ==
                settings::SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard &&
            std::get<settings::SettingsSelectDefinition>(imageFormat->payload).options.size() ==
                8 &&
            std::get<settings::SettingsSelectDefinition>(imageFormat->payload)
                    .options.at(2)
                    .value == QStringLiteral("bmp") &&
            std::get<settings::SettingsDirectoryPathDefinition>(imageDirectory->payload).binding ==
                settings::SettingsDirectoryPathBinding::ScreenshotImageDirectory &&
            std::get<settings::SettingsTextDefinition>(videoFilename->payload).binding ==
                settings::SettingsTextBinding::ScreenRecordingVideoFilenameFormat,
        "Storage and privacy must expose ordered screenshot and recording output settings");

    const auto& outputFormats =
        std::get<settings::SettingsSelectDefinition>(imageFormat->payload).options;
    const auto tiffFormat =
        std::find_if(outputFormats.cbegin(), outputFormats.cend(),
                     [](const auto& option) { return option.value == QStringLiteral("tiff"); });
    require(tiffFormat != outputFormats.cend() &&
                tiffFormat->label.translated() == QStringLiteral("TIFF"),
            "automatic image output must offer the canonical TIFF format");

    exportTasksCatalog(storagePage->sections.at(1));

    const auto* configurationSection =
        catalog.section(QStringLiteral("files-history"), QStringLiteral("storage-status"));
    const auto* exportConfiguration =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("storage-status"),
                      QStringLiteral("configuration.export")});
    const auto* importConfiguration =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("storage-status"),
                      QStringLiteral("configuration.import")});
    require(configurationSection != nullptr &&
                configurationSection->items.constFirst().id == u"storage.cloud-settings-sync",
            "cloud settings sync is the first data storage row in the full edition");
    require(configurationSection != nullptr && exportConfiguration != nullptr &&
                importConfiguration != nullptr &&
                configurationSection->items.at(1).id == exportConfiguration->id &&
                configurationSection->items.at(2).id == importConfiguration->id &&
                configurationSection->items.at(3).id == QStringLiteral("storage.status") &&
                exportConfiguration->configurationKey.isEmpty() &&
                importConfiguration->configurationKey.isEmpty(),
            "export and import precede the storage-directory widget");
    require(catalog.item({QStringLiteral("files-history"), QStringLiteral("storage-status"),
                          QStringLiteral("storage.clear-thumbnails")}) == nullptr,
            "retired thumbnail cache cleanup must not appear in settings");
    const auto* exportAction =
        std::get_if<settings::SettingsActionDefinition>(&exportConfiguration->payload);
    const auto* importAction =
        std::get_if<settings::SettingsActionDefinition>(&importConfiguration->payload);
    require(exportAction != nullptr && importAction != nullptr &&
                exportAction->binding == settings::SettingsActionBinding::ExportConfiguration &&
                importAction->binding == settings::SettingsActionBinding::ImportConfiguration &&
                exportAction->buttonText.source != nullptr &&
                importAction->buttonText.source != nullptr && exportAction->iconFactory &&
                importAction->iconFactory &&
                exportAction->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::ExportConfiguration() &&
                importAction->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::ImportConfiguration() &&
                !exportAction->confirmation.has_value() && importAction->confirmation.has_value() &&
                !exportAction->fileOpen.has_value() && importAction->fileOpen.has_value() &&
                importAction->fileOpen->dialogTitle.source != nullptr &&
                importAction->fileOpen->fileFilter.source != nullptr &&
                exportAction->successMessage.has_value() &&
                importAction->successMessage.has_value(),
            "configuration items must use action buttons with dedicated icons, "
            "catalog-driven import file picking, and success messages");

    const auto* pdfPageSize =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.pdf-page-size")});
    const auto* compressionLevel =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.compression-level")});
    const auto* imageQuality =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.image-quality")});
    require(compressionLevel != nullptr && imageQuality != nullptr && pdfPageSize != nullptr &&
                storagePage->sections.at(0).items.at(5).id == compressionLevel->id &&
                storagePage->sections.at(0).items.at(6).id == imageQuality->id &&
                storagePage->sections.at(0).items.at(7).id == pdfPageSize->id,
            "compression and quality must follow image format before PDF page size");
    const auto& compression =
        std::get<settings::SettingsSelectDefinition>(compressionLevel->payload);
    const auto& quality = std::get<settings::SettingsSliderDefinition>(imageQuality->payload);
    require(compression.binding == settings::SettingsSelectBinding::ScreenshotCompressionLevel &&
                compression.options.size() == 3 &&
                compression.options.at(0).value == QStringLiteral("low") &&
                compression.options.at(1).value == QStringLiteral("medium") &&
                compression.options.at(2).value == QStringLiteral("high") &&
                quality.binding == settings::SettingsSliderBinding::ScreenshotImageQuality &&
                quality.suffix.translated() == QStringLiteral("%"),
            "image compression and quality controls must expose their fixed settings bindings");
    const auto* pdfOrientation =
        catalog.item({QStringLiteral("files-history"), QStringLiteral("screenshots"),
                      QStringLiteral("screenshot-output.pdf-orientation")});
    require(pdfOrientation && storagePage->sections.at(0).items.at(8).id == pdfOrientation->id,
            "PDF orientation follows the default page size");
    const auto& paper = std::get<settings::SettingsSelectDefinition>(pdfPageSize->payload);
    const auto& direction = std::get<settings::SettingsSelectDefinition>(pdfOrientation->payload);
    require(paper.binding == settings::SettingsSelectBinding::ScreenshotPdfPageSize &&
                paper.options.size() == 7 &&
                std::none_of(
                    paper.options.cbegin(), paper.options.cend(),
                    [](const auto& option) { return option.value == QStringLiteral("custom"); }) &&
                direction.binding == settings::SettingsSelectBinding::ScreenshotPdfOrientation &&
                paper.control == settings::SettingsSelectDefinition::Control::Dropdown &&
                direction.control == settings::SettingsSelectDefinition::Control::Segmented &&
                direction.options.size() == 2 &&
                direction.options[0].value == QStringLiteral("portrait") &&
                direction.options[1].value == QStringLiteral("landscape"),
            "PDF defaults use a paper dropdown and two orientation segments");

    const auto* systemPage = catalog.page(QStringLiteral("general"));
    const auto* proxy = catalog.item({QStringLiteral("connections-services"),
                                      QStringLiteral("network"), QStringLiteral("network.proxy")});
    const auto* proxySelect = proxy != nullptr
                                  ? std::get_if<settings::SettingsSelectDefinition>(&proxy->payload)
                                  : nullptr;
    const auto* textRecognition = catalog.section(QStringLiteral("text-recognition-translation"),
                                                  QStringLiteral("text-recognition"));
    const auto* modelType = catalog.item({QStringLiteral("text-recognition-translation"),
                                          QStringLiteral("text-recognition"),
                                          QStringLiteral("text-recognition.model-type")});
    const auto* modelTypeSelect =
        modelType != nullptr ? std::get_if<settings::SettingsSelectDefinition>(&modelType->payload)
                             : nullptr;
    const auto* resizePolicy = catalog.item(
        {QStringLiteral("text-recognition-translation"), QStringLiteral("text-recognition"),
         QStringLiteral("text-recognition.detector-resize-policy")});
    const auto* textDetectionProcessing = catalog.item(
        {QStringLiteral("text-recognition-translation"), QStringLiteral("text-recognition"),
         QStringLiteral("text-recognition.text-detection-processing")});
    const auto* textDetectionProcessingSelect =
        textDetectionProcessing != nullptr
            ? std::get_if<settings::SettingsSelectDefinition>(&textDetectionProcessing->payload)
            : nullptr;
    require(systemPage != nullptr && systemPage->sections.size() == 3 &&
                systemPage->sections.at(0).id == QStringLiteral("language") &&
                systemPage->sections.at(1).id == QStringLiteral("system-general") &&
                systemPage->sections.at(2).id == QStringLiteral("core") && proxy != nullptr &&
                proxy->configurationKey == QStringLiteral("network/proxy") &&
                proxySelect != nullptr &&
                proxySelect->binding == settings::SettingsSelectBinding::Proxy &&
                proxySelect->options.size() == 3 &&
                proxySelect->options.at(0).value == QStringLiteral("none") &&
                proxySelect->options.at(1).value == QStringLiteral("system") &&
                proxySelect->options.at(2).value == QStringLiteral("manual") &&
                textRecognition != nullptr &&
                textRecognition->reset == settings::SettingsSectionReset::TextRecognition &&
                textRecognition->items.size() == 5 &&
                textRecognition->items.at(2).id ==
                    QStringLiteral("text-recognition.hardware-acceleration") &&
                textRecognition->items.at(0).id == QStringLiteral("text-recognition.model-type") &&
                textRecognition->items.at(1).id ==
                    QStringLiteral("text-recognition.text-detection-processing") &&
                resizePolicy == nullptr && modelType != nullptr &&
                modelType->configurationKey == QStringLiteral("text_recognition/model_type") &&
                modelTypeSelect != nullptr &&
                modelTypeSelect->binding == settings::SettingsSelectBinding::OcrModelType &&
                modelTypeSelect->options.size() == 5 &&
                modelTypeSelect->options.at(0).value == QStringLiteral("extra_small") &&
                modelTypeSelect->options.at(1).value == QStringLiteral("small") &&
                modelTypeSelect->options.at(2).value == QStringLiteral("medium") &&
                modelTypeSelect->options.at(3).value == QStringLiteral("russian_v5") &&
                modelTypeSelect->options.at(4).value == QStringLiteral("korean_v5"),
            "System settings must expose the ordered OCR model and processing controls");
    require(
        textDetectionProcessing != nullptr &&
            textDetectionProcessing->title.translated() ==
                QStringLiteral("Text detection processing") &&
            textDetectionProcessing->configurationKey ==
                QStringLiteral("text_recognition/text_detection_processing") &&
            textDetectionProcessingSelect != nullptr &&
            textDetectionProcessingSelect->binding ==
                settings::SettingsSelectBinding::OcrTextDetectionProcessing &&
            textDetectionProcessingSelect->options.size() == 2 &&
            textDetectionProcessingSelect->options.at(0).value ==
                QStringLiteral("accuracy_first") &&
            textDetectionProcessingSelect->options.at(0).label.translated() ==
                QStringLiteral("Accuracy first") &&
            textDetectionProcessingSelect->options.at(1).value == QStringLiteral("speed_first") &&
            textDetectionProcessingSelect->options.at(1).label.translated() ==
                QStringLiteral("Speed first") &&
            storage::ConfigurationSchema::defaultValue(textDetectionProcessing->configurationKey)
                    .toString() == QStringLiteral("accuracy_first") &&
            storage::ConfigurationSchema::entry(textDetectionProcessing->configurationKey)
                    ->allowedStringValues ==
                QStringList{QStringLiteral("accuracy_first"), QStringLiteral("speed_first")},
        "OCR processing must offer accuracy first by default followed by speed first");
    const auto* mcp =
        catalog.section(QStringLiteral("connections-services"), QStringLiteral("mcp"));
    require(mcp != nullptr && mcp->items.size() == 2 &&
                mcp->items.at(0).id == QStringLiteral("system.mcp-enabled") &&
                mcp->items.at(1).id == QStringLiteral("system.mcp-status") &&
                mcp->items.at(0).configurationKey == QStringLiteral("mcp/enabled") &&
                catalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                              QStringLiteral("system.mcp-enabled")}) == nullptr &&
                catalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                              QStringLiteral("system.mcp-status")}) == nullptr,
            "MCP controls must live together below Core, outside General");
    const QStringList modelLabels{QStringLiteral("Ultra small V6"), QStringLiteral("Small V6"),
                                  QStringLiteral("Medium V6"), QStringLiteral("Russian V5"),
                                  QStringLiteral("Korean V5")};
    for (qsizetype index = 0; index < modelLabels.size(); ++index) {
        require(modelTypeSelect->options.at(index).label.translated() == modelLabels.at(index),
                "OCR model labels must distinguish model generation and size");
    }

    const settings::SettingsNavigationGroupDefinition* settingsGroup = nullptr;
    for (const auto& node : catalog.navigation()) {
        if (const auto* group = std::get_if<settings::SettingsNavigationGroupDefinition>(&node);
            group != nullptr && group->id == QStringLiteral("nav.settings")) {
            settingsGroup = group;
            break;
        }
    }
    require(settingsGroup != nullptr && settingsGroup->pages.size() >= 4 &&
                settingsGroup->pages.at(0).pageId == QStringLiteral("general") &&
                settingsGroup->pages.at(1).pageId == QStringLiteral("account") &&
                settingsGroup->pages.at(2).pageId == QStringLiteral("general-appearance") &&
                settingsGroup->pages.at(3).pageId == QStringLiteral("screenshots"),
            "Account follows General, with Appearance and Screenshots after it");
#ifdef Q_OS_MACOS
    constexpr int expectedSettingsPages = 13;
    require(settingsGroup->pages.constLast().pageId == QStringLiteral("app-permissions"),
            "macOS App Permissions follows System settings");
#else
    constexpr int expectedSettingsPages = 12;
#endif
    require(settingsGroup->title.translated() == QStringLiteral("Settings") &&
                settingsGroup->pages.size() == expectedSettingsPages &&
                settingsGroup->pages.at(4).pageId == QStringLiteral("pinned-windows") &&
                settingsGroup->pages.at(5).pageId == QStringLiteral("screen-recording") &&
                settingsGroup->pages.at(6).pageId ==
                    QStringLiteral("text-recognition-translation") &&
                settingsGroup->pages.at(7).pageId == QStringLiteral("shortcuts-mouse") &&
                settingsGroup->pages.at(8).pageId == QStringLiteral("mouse-operations") &&
                settingsGroup->pages.at(9).pageId == QStringLiteral("desktop-tools") &&
                settingsGroup->pages.at(10).pageId == QStringLiteral("files-history") &&
                settingsGroup->pages.at(11).pageId == QStringLiteral("connections-services"),
            "Settings navigation must group feature controls and shared preferences predictably");
    const auto* applicationShortcutsPage = catalog.page(QStringLiteral("shortcuts-mouse"));
    require(applicationShortcutsPage != nullptr &&
                applicationShortcutsPage->route == QStringLiteral("/settings/shortcuts-mouse") &&
                applicationShortcutsPage->title.translated() ==
                    QStringLiteral("Application shortcuts") &&
                settingsGroup->pages.at(7).id == QStringLiteral("nav.shortcuts-mouse"),
            "Application shortcuts must expose the renamed title, route, and navigation");
    using Category = snow_shot::shortcuts::LocalShortcutCategory;
    QSet<Category> displayedCategories;
    for (const auto& section : applicationShortcutsPage->sections) {
        require(!section.items.isEmpty(), "each shortcut category has a settings row");
        const auto category =
            std::get<settings::SettingsLocalShortcutDefinition>(section.items.first().payload)
                .category;
        require(!displayedCategories.contains(category), "each shortcut category appears once");
        displayedCategories.insert(category);
        QSet<QString> displayedIds;
        for (const auto& row : section.items) {
            const auto& local = std::get<settings::SettingsLocalShortcutDefinition>(row.payload);
            require(local.category == category && !displayedIds.contains(local.shortcutId) &&
                        row.configurationKey ==
                            snow_shot::shortcuts::localShortcutKey(category, local.shortcutId),
                    "every shortcut row uses its section's category and canonical storage key");
            displayedIds.insert(local.shortcutId);
        }
        const auto& ids = storage::localShortcutIds(category);
        require(displayedIds == QSet<QString>(ids.cbegin(), ids.cend()),
                "each shortcut section must exactly match its storage category");
    }
    const auto* drawingShortcuts =
        catalog.section(QStringLiteral("shortcuts-mouse"), QStringLiteral("annotation-shortcuts"));
    const auto* shared =
        catalog.section(QStringLiteral("shortcuts-mouse"), QStringLiteral("general-shortcuts"));
    const auto* screenshotShortcuts =
        catalog.section(QStringLiteral("shortcuts-mouse"), QStringLiteral("screenshot-shortcuts"));
    const auto* otherShortcutSection = catalog.section(
        QStringLiteral("shortcuts-mouse"), QStringLiteral("image-recognition-shortcuts"));
    const auto* pinToScreenShortcuts = catalog.section(QStringLiteral("shortcuts-mouse"),
                                                       QStringLiteral("pin-to-screen-shortcuts"));
    const auto* recordingShortcuts = catalog.section(QStringLiteral("shortcuts-mouse"),
                                                     QStringLiteral("screen-recording-shortcuts"));
    require(recordingShortcuts != nullptr && recordingShortcuts->items.size() == 6 &&
                recordingShortcuts->reset ==
                    settings::SettingsSectionReset::ScreenRecordingShortcuts,
            "recording shortcuts must expose a resettable settings section");
    const QStringList recordingActions = {QStringLiteral("export"),
                                          QStringLiteral("toggle_recording"),
                                          QStringLiteral("copy_to_clipboard"),
                                          QStringLiteral("end_recording"),
                                          QStringLiteral("previous_recording_area"),
                                          QStringLiteral("next_recording_area")};
    for (qsizetype index = 0; index < recordingActions.size(); ++index) {
        const auto& item = recordingShortcuts->items.at(index);
        require(item.id ==
                        QStringLiteral("screen-recording-shortcut.") + recordingActions.at(index) &&
                    item.configurationKey == QStringLiteral("screen_recording_shortcuts/") +
                                                 recordingActions.at(index) &&
                    std::get<settings::SettingsLocalShortcutDefinition>(item.payload).category ==
                        snow_shot::shortcuts::LocalShortcutCategory::ScreenRecording,
                "recording shortcut fields must use stable IDs and a dedicated local scope");
    }
    require(recordingShortcuts->items.first().title.translated() ==
                    QStringLiteral("Stop recording") &&
                recordingShortcuts->items.at(4).title.translated() ==
                    QStringLiteral("Previous recording area") &&
                recordingShortcuts->items.at(5).title.translated() ==
                    QStringLiteral("Next recording area"),
            "recording area history labels must identify their direction");
    const bool everyShortcutSectionUsesTwoColumns =
        applicationShortcutsPage != nullptr &&
        std::all_of(
            applicationShortcutsPage->sections.cbegin(), applicationShortcutsPage->sections.cend(),
            [](const settings::SettingsSectionDefinition& section) {
                return section.itemLayout == settings::SettingsSectionItemLayout::TwoColumnGrid;
            });
    struct ShortcutRow {
        const char* id;
        const char* title;
    };
    const ShortcutRow sharedRows[] = {
        {"copy_to_clipboard", "Copy to clipboard"},
        {"save_as_file", "Save as file"},
        {"quick_save", "Quick save"},
        {"print", "Print"},
        {"upload_to_cloud", "Upload to cloud"},
        {"open_in_another_app", "Open in another app"},
        {"image_editing", "Image editing"},
        {"pin_to_screen", "Pin to screen"},
        {"move_cursor_up", "Move cursor up"},
        {"move_cursor_down", "Move cursor down"},
        {"move_cursor_left", "Move cursor left"},
        {"move_cursor_right", "Move cursor right"},
    };
    const ShortcutRow screenshotRows[] = {
        {"move_tool", "Edit selection"},
        {"move_entire_selection", "Move entire selection"},
        {"keep_selection_width_and_height_consistent",
         "Keep selection width and height consistent"},
        {"selection_aspect_ratio_snap", "Selection aspect ratio snap"},
        {"switch_selection_between_window_and_window_sub_element",
         "Select window/window sub-element"},
        {"next_selection_type", "Next selection type"},
        {"previous_selection_type", "Previous selection type"},
        {"previous_screenshot_history", "Previous screenshot history"},
        {"next_screenshot_history", "Next screenshot history"},
        {"select_previously_selected_area", "Restore last selection"},
        {"select_next_previously_selected_area", "Restore next selection"},
        {"duplicate_latest_region", "Duplicate the most recently added region at the pointer"},
        {"add_screenshot_region", "Add screenshot region"},
        {"subtract_screenshot_region", "Subtract screenshot region"},
        {"toggle_cursor_visibility", "Toggle cursor visibility"},
        {"recapture", "Recapture"},
        {"copy_color", "Copy color"},
        {"toggle_coordinate_mode", "Toggle global/relative coordinates"},
        {"toggle_guides", "Toggle guides"},
        {"pin_window_to_screen", "Pin window to screen"},
        {"video_recording", "Screen recording"},
        {"scrolling_screenshot", "Scrolling screenshot"},
        {"cancel_screenshot", "Cancel screenshot"},
    };
    const auto verifyRows = [&](const auto* section, const auto& rows) {
        require(section && section->items.size() == std::ssize(rows),
                "shared and screenshot sections must each contain exactly their own actions");
        qsizetype index = 0;
        for (const auto& row : rows) {
            const auto& item = section->items.at(index++);
            const auto id = QString::fromLatin1(row.id);
            const auto& local = std::get<settings::SettingsLocalShortcutDefinition>(item.payload);
            const auto category = section == shared ? Category::General : Category::Screenshot;
            const auto prefix = section == shared ? QStringLiteral("general-shortcut.")
                                                  : QStringLiteral("screenshot-shortcut.");
            require(item.id == prefix + id &&
                        item.configurationKey ==
                            snow_shot::shortcuts::localShortcutKey(category, id) &&
                        item.title.translated() == QString::fromLatin1(row.title) &&
                        local.category == category && local.shortcutId == id &&
                        !itemIds.contains(QStringLiteral("pin-to-screen-shortcut.") + id),
                    qPrintable(QStringLiteral("one stable shortcut row for %1").arg(id)));
        }
    };
    verifyRows(shared, sharedRows);
    verifyRows(screenshotShortcuts, screenshotRows);
    require(
        shared->title.translated() == QStringLiteral("General actions") &&
            shared->reset == settings::SettingsSectionReset::GeneralShortcuts &&
            shared->items.first().description.translated() ==
                QStringLiteral("Available in screenshots, pinned images and Image editing") &&
            shared->items.at(2).description.translated().contains(QStringLiteral("pinned images")),
        "The General actions section has its own reset and describes the supported windows");
    const QStringList playbackShortcutIds{
        QStringLiteral("toggle_playback"),         QStringLiteral("next_frame"),
        QStringLiteral("previous_frame"),          QStringLiteral("decrease_playback_speed"),
        QStringLiteral("increase_playback_speed"), QStringLiteral("reset_playback_speed"),
    };
    bool playbackShortcutContractsMatch = pinToScreenShortcuts != nullptr;
    for (qsizetype index = 0; index < playbackShortcutIds.size(); ++index) {
        const qsizetype row = 4 + index;
        if (pinToScreenShortcuts == nullptr || pinToScreenShortcuts->items.size() <= row) {
            playbackShortcutContractsMatch = false;
            continue;
        }
        const auto& item = pinToScreenShortcuts->items.at(row);
        playbackShortcutContractsMatch =
            playbackShortcutContractsMatch &&
            item.id == QStringLiteral("pin-to-screen-shortcut.") + playbackShortcutIds.at(index) &&
            item.configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/") + playbackShortcutIds.at(index) &&
            std::get<settings::SettingsLocalShortcutDefinition>(item.payload).category ==
                snow_shot::shortcuts::LocalShortcutCategory::PinToScreen;
    }
    require(
        applicationShortcutsPage != nullptr &&
            applicationShortcutsPage->sections.size() ==
#ifdef Q_OS_WIN
                7 &&
#else
                6 &&
#endif
            applicationShortcutsPage->sections.at(0).id == QStringLiteral("screenshot-shortcuts") &&
            applicationShortcutsPage->sections.at(1).id == QStringLiteral("general-shortcuts") &&
            applicationShortcutsPage->sections.at(2).id ==
                QStringLiteral("image-recognition-shortcuts"),
        "Screenshots, General actions and Image recognition must be the first three sections");
    require(
        everyShortcutSectionUsesTwoColumns && drawingShortcuts != nullptr &&
            drawingShortcuts->items.size() == 21 &&
            drawingShortcuts->itemLayout == settings::SettingsSectionItemLayout::TwoColumnGrid &&
            drawingShortcuts->items.at(2).id ==
                QStringLiteral("annotation-shortcut.speech_bubble") &&
            drawingShortcuts->items.at(2).title.translated() == QStringLiteral("Speech bubble") &&
            drawingShortcuts->items.at(2).configurationKey ==
                QStringLiteral("drawing_shortcuts/speech_bubble") &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                drawingShortcuts->items.at(2).payload)
                    .category == snow_shot::shortcuts::LocalShortcutCategory::Annotation &&
            pinToScreenShortcuts != nullptr && pinToScreenShortcuts->items.size() == 41 &&
            pinToScreenShortcuts->items.at(29).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/batch_select_all") &&
            pinToScreenShortcuts->items.at(30).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/batch_image_stitching") &&
            pinToScreenShortcuts->items.at(31).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/batch_copy_files_to_clipboard") &&
            pinToScreenShortcuts->items.at(32).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/batch_save_as_file") &&
            playbackShortcutContractsMatch &&
            pinToScreenShortcuts->itemLayout ==
                settings::SettingsSectionItemLayout::TwoColumnGrid &&
            pinToScreenShortcuts->title.translated() == QStringLiteral("Pin to screen") &&
            pinToScreenShortcuts->reset == settings::SettingsSectionReset::PinToScreenShortcuts &&
            pinToScreenShortcuts->items.constFirst().id ==
                QStringLiteral("pin-to-screen-shortcut.copy_original_content") &&
            pinToScreenShortcuts->items.at(1).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/copy_to_clipboard_and_close") &&
            pinToScreenShortcuts->items.at(1).title.translated() ==
                QStringLiteral("Copy to clipboard and close") &&
            pinToScreenShortcuts->items.at(2).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/copy_text_to_clipboard") &&
            pinToScreenShortcuts->items.at(2).title.translated() ==
                QStringLiteral("Copy text to clipboard") &&
            pinToScreenShortcuts->items.at(3).id ==
                QStringLiteral("pin-to-screen-shortcut.drawing_mode") &&
            pinToScreenShortcuts->items.at(10).id ==
                QStringLiteral("pin-to-screen-shortcut.resize_window") &&
            pinToScreenShortcuts->items.at(10).title.translated() ==
                QStringLiteral("Resize window") &&
            pinToScreenShortcuts->items.at(10).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/resize_window") &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                pinToScreenShortcuts->items.at(10).payload)
                .iconFactory &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                pinToScreenShortcuts->items.at(10).payload)
                    .iconFactory() ==
                snow_shot::presentation::icons::custom::outlined::ToolMove() &&
            pinToScreenShortcuts->items.at(13).id ==
                QStringLiteral("pin-to-screen-shortcut.toggle_click_through") &&
            pinToScreenShortcuts->items.at(13).title.translated() ==
                QStringLiteral("Click-through") &&
            pinToScreenShortcuts->items.at(13).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/toggle_click_through") &&
            pinToScreenShortcuts->items.at(14).id ==
                QStringLiteral("pin-to-screen-shortcut.toggle_lock") &&
            pinToScreenShortcuts->items.at(14).title.translated() == QStringLiteral("Lock mode") &&
            pinToScreenShortcuts->items.at(14).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/toggle_lock") &&
            pinToScreenShortcuts->items.at(15).id ==
                QStringLiteral("pin-to-screen-shortcut.always_on_top") &&
            pinToScreenShortcuts->items.at(15).title.translated() ==
                QStringLiteral("Always on top") &&
            pinToScreenShortcuts->items.at(15).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/always_on_top") &&
            pinToScreenShortcuts->items.at(16).id ==
                QStringLiteral("pin-to-screen-shortcut.show_border") &&
            pinToScreenShortcuts->items.at(16).title.translated() ==
                QStringLiteral("Show border") &&
            pinToScreenShortcuts->items.at(16).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/show_border") &&
            pinToScreenShortcuts->items.at(17).id ==
                QStringLiteral("pin-to-screen-shortcut.show_shadow") &&
            pinToScreenShortcuts->items.at(17).title.translated() ==
                QStringLiteral("Show shadow") &&
            pinToScreenShortcuts->items.at(17).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/show_shadow") &&
            pinToScreenShortcuts->items.at(19).id ==
                QStringLiteral("pin-to-screen-shortcut.destroy_window") &&
            pinToScreenShortcuts->items.at(19).title.translated() == QStringLiteral("Destroy") &&
            pinToScreenShortcuts->items.at(19).configurationKey ==
                QStringLiteral("pin_to_screen_shortcuts/destroy_window") &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                pinToScreenShortcuts->items.at(13).payload)
                .iconFactory &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                pinToScreenShortcuts->items.at(13).payload)
                    .iconFactory() == snow_shot::presentation::icons::custom::outlined::Mouse() &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                pinToScreenShortcuts->items.constFirst().payload)
                    .category == snow_shot::shortcuts::LocalShortcutCategory::PinToScreen &&
            otherShortcutSection != nullptr && otherShortcutSection->items.size() == 5 &&
            otherShortcutSection->items.at(2).configurationKey ==
                QStringLiteral("screenshot_shortcuts/text_recognition") &&
            otherShortcutSection->items.at(3).configurationKey ==
                QStringLiteral("screenshot_shortcuts/text_recognition_copy") &&
            otherShortcutSection->items.at(3).title.translated() ==
                QStringLiteral("Copy after text recognition") &&
            otherShortcutSection->itemLayout ==
                settings::SettingsSectionItemLayout::TwoColumnGrid &&
            otherShortcutSection->title.translated() == QStringLiteral("Image recognition") &&
            drawingShortcuts->items.at(10).id == QStringLiteral("annotation-shortcut.magnifier") &&
            drawingShortcuts->items.at(10).title.translated() == QStringLiteral("Magnifier") &&
            drawingShortcuts->items.at(10).configurationKey ==
                QStringLiteral("drawing_shortcuts/magnifier") &&
            drawingShortcuts->items.at(16).id ==
                QStringLiteral("annotation-shortcut.reset_canvas") &&
            drawingShortcuts->items.at(16).title.translated() == QStringLiteral("Reset canvas") &&
            drawingShortcuts->items.at(16).configurationKey ==
                QStringLiteral("drawing_shortcuts/reset_canvas") &&
            drawingShortcuts->items.at(18).configurationKey ==
                QStringLiteral("drawing_shortcuts/cycle_annotation_tool_options") &&
            drawingShortcuts->items.at(19).id == QStringLiteral("annotation-shortcut.undo") &&
            drawingShortcuts->items.at(20).id == QStringLiteral("annotation-shortcut.redo") &&
            drawingShortcuts->items.at(4).configurationKey ==
                QStringLiteral("drawing_shortcuts/distance") &&
            drawingShortcuts->items.at(5).id == QStringLiteral("annotation-shortcut.bracket") &&
            drawingShortcuts->items.at(5).title.translated() ==
                QStringLiteral("Symbol annotation") &&
            drawingShortcuts->items.at(5).configurationKey ==
                QStringLiteral("drawing_shortcuts/bracket") &&
            drawingShortcuts->items.at(6).id == QStringLiteral("annotation-shortcut.angle") &&
            drawingShortcuts->items.at(6).title.translated() ==
                QStringLiteral("Angle annotation") &&
            drawingShortcuts->items.at(6).configurationKey ==
                QStringLiteral("drawing_shortcuts/angle") &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                drawingShortcuts->items.at(6).payload)
                    .category == snow_shot::shortcuts::LocalShortcutCategory::Annotation &&
            std::get<settings::SettingsLocalShortcutDefinition>(
                drawingShortcuts->items.at(6).payload)
                    .iconFactory() ==
                snow_shot::presentation::icons::custom::outlined::AngleAnnotation() &&
            drawingShortcuts->items.at(7).configurationKey ==
                QStringLiteral("drawing_shortcuts/line") &&
            drawingShortcuts->items.at(11).configurationKey ==
                QStringLiteral("drawing_shortcuts/spotlight") &&
            drawingShortcuts->items.constFirst().id ==
                QStringLiteral("annotation-shortcut.select") &&
            drawingShortcuts->items.at(1).id == QStringLiteral("annotation-shortcut.shape"),
        "Application shortcuts must use two columns and preserve local shortcut definitions");

    for (const QString& id :
         {QStringLiteral("increase_opacity"), QStringLiteral("decrease_opacity"),
          QStringLiteral("increase_scale"), QStringLiteral("decrease_scale"),
          QStringLiteral("rotate_clockwise"), QStringLiteral("rotate_counterclockwise"),
          QStringLiteral("flip_horizontal"), QStringLiteral("flip_vertical"),
          QStringLiteral("reset_transform")}) {
        const auto item =
            std::find_if(pinToScreenShortcuts->items.cbegin(), pinToScreenShortcuts->items.cend(),
                         [&](const auto& candidate) {
                             return candidate.configurationKey ==
                                    QStringLiteral("pin_to_screen_shortcuts/") + id;
                         });
        require(item != pinToScreenShortcuts->items.cend() &&
                    item->id == QStringLiteral("pin-to-screen-shortcut.") + id &&
                    std::get<settings::SettingsLocalShortcutDefinition>(item->payload).category ==
                        snow_shot::shortcuts::LocalShortcutCategory::PinToScreen,
                "image processing shortcuts must expose configurable settings in the pinned scope");
    }

    const auto* interfacePage = catalog.page(QStringLiteral("general-appearance"));
    require(interfacePage != nullptr && interfacePage->sections.size() == 3 &&
                interfacePage->sections.at(0).id == QStringLiteral("general") &&
                interfacePage->sections.at(1).id == QStringLiteral("toolbar") &&
                interfacePage->sections.at(2).id == QStringLiteral("skin"),
            "Appearance must contain only visual preferences");
    const auto* toolbarSize =
        catalog.item({QStringLiteral("general-appearance"), QStringLiteral("toolbar"),
                      QStringLiteral("interface.screenshot.toolbar-size")});
    const auto* toolbarEditor =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing"),
                      QStringLiteral("interface.toolbar.drawing-toolbar-editor")});
    const auto* screenshotToolbarEditor =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("screenshot-action-toolbar"),
                      QStringLiteral("interface.screenshot.screenshot-toolbar-editor")});
    const auto* actionToolbarSection =
        catalog.section(QStringLiteral("screenshots"), QStringLiteral("screenshot-action-toolbar"));
    const auto& screenshotSection =
        *catalog.section(QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"));
    const auto& toolbarSection = interfacePage->sections.at(1);
    require(toolbarSize && toolbarSection.items.size() == 2 &&
                toolbarSection.items.first().id == toolbarSize->id &&
                toolbarSection.items.last().title.translated() == QStringLiteral("Tooltip delay") &&
                toolbarSection.items.last().configurationKey ==
                    u"screenshot_ui/toolbar_tooltip_delay" &&
                toolbarSection.reset == settings::SettingsSectionReset::Toolbar &&
                settings::builtInSettingsRegistry()
                        .fieldsForReset(settings::SettingsSectionReset::Toolbar)
                        .size() == 2,
            "Tooltip delay follows Toolbar size and resets with it");
    const auto& delay =
        std::get<settings::SettingsSelectDefinition>(toolbarSection.items.last().payload);
    require(delay.binding == settings::SettingsSelectBinding::ToolbarTooltipDelay &&
                delay.options.size() == 2 && delay.options[0].value.toString() == u"immediate" &&
                delay.options[0].label.translated() == u"Immediate" &&
                delay.options[1].value.toString() == u"normal" &&
                delay.options[1].label.translated() == u"Normal",
            "toolbar delay offers Immediate and Normal");
    const auto* trayIcon = catalog.item({QStringLiteral("desktop-tools"), QStringLiteral("tray"),
                                         QStringLiteral("interface.tray.icon")});
    require(
        toolbarSize != nullptr && toolbarEditor != nullptr && screenshotToolbarEditor != nullptr &&
            trayIcon != nullptr && actionToolbarSection != nullptr &&
            actionToolbarSection->items.size() == 1 &&
            actionToolbarSection->items.constFirst().id == screenshotToolbarEditor->id &&
            actionToolbarSection->title.translated() == QStringLiteral("Action toolbar") &&
            actionToolbarSection->reset ==
                settings::SettingsSectionReset::ScreenshotActionToolbar &&
            settings::builtInSettingsRegistry()
                    .fieldsForReset(settings::SettingsSectionReset::ScreenshotActionToolbar)
                    .size() == 1 &&
            catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                          screenshotToolbarEditor->id}) == nullptr &&
            catalog.item({QStringLiteral("screenshots"), QStringLiteral("drawing"),
                          QStringLiteral("drawing.quick-selection-disabled-tools")}) == nullptr &&
            catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                          QStringLiteral("pin-to-screen.mouse-wheel-zoom-mode")}) == nullptr &&
            catalog.section(QStringLiteral("desktop-tools"), QStringLiteral("tray-settings")) ==
                nullptr &&
            toolbarSize->configurationKey == QStringLiteral("screenshot_ui/toolbar_size") &&
            toolbarEditor->configurationKey == QStringLiteral("screenshot_toolbar/layout") &&
            toolbarSection.title.translated() == QStringLiteral("Toolbar size") &&
            toolbarSection.searchDescription.translated() ==
                QStringLiteral("Configure the screenshot, pinned, and recording toolbars") &&
            toolbarEditor->title.translated() == QStringLiteral("Annotation toolbar settings") &&
            toolbarEditor->description.translated() ==
                QStringLiteral("Drag annotation tools to reorder them or stack them in the same "
                               "toolbar position") &&
            toolbarEditor->aliases.size() == 2 &&
            toolbarEditor->aliases.at(0).translated() == QStringLiteral("Tool positions") &&
            toolbarEditor->aliases.at(1).translated() == QStringLiteral("Stack annotation tools") &&
            screenshotToolbarEditor->configurationKey ==
                QStringLiteral("screenshot_toolbar/action_tools_layout") &&
            screenshotToolbarEditor->title.translated() ==
                QStringLiteral("Screenshot toolbar settings") &&
            screenshotToolbarEditor->description.translated() ==
                QStringLiteral("Drag screenshot tools to reorder them or stack them in the same "
                               "toolbar position") &&
            screenshotToolbarEditor->aliases.size() == 3 &&
            screenshotToolbarEditor->aliases.at(0).translated() ==
                QStringLiteral("Custom screenshot toolbar") &&
            screenshotToolbarEditor->aliases.at(1).translated() ==
                QStringLiteral("Tool positions") &&
            screenshotToolbarEditor->aliases.at(2).translated() ==
                QStringLiteral("Stack screenshot tools") &&
            std::get<settings::SettingsCustomDefinition>(screenshotToolbarEditor->payload)
                    .renderer == settings::SettingsCustomRenderer::ScreenshotToolbarEditor &&
            screenshotSection.reset ==
                settings::SettingsSectionReset::ScreenshotInterfaceSettings &&
            trayIcon->configurationKey == QStringLiteral("tray/icon") &&
            std::get<settings::SettingsRadioDefinition>(trayIcon->payload).options.size() == 6,
        "new Interface settings controls must retain their schema contracts");
    const auto* screenshotToolbarField =
        settings::builtInSettingsRegistry().field(screenshotToolbarEditor->id);
    require(screenshotToolbarField != nullptr &&
                screenshotToolbarField->sectionId == actionToolbarSection->id &&
                screenshotToolbarField->reset == actionToolbarSection->reset,
            "screenshot action toolbar reset belongs only to its own category");

    const auto* recordingToolbarSection = catalog.section(
        QStringLiteral("screen-recording"), QStringLiteral("screen-recording-action-toolbar"));
    const auto* recordingToolbarEditor = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-action-toolbar"),
         QStringLiteral("interface.screen-recording.recording-toolbar-editor")});
    const auto* recordingPage = catalog.page(QStringLiteral("screen-recording"));
    require(
        recordingToolbarSection != nullptr && recordingToolbarEditor != nullptr &&
            recordingPage != nullptr &&
            recordingPage->sections.at(recordingPage->sections.size() - 2).id ==
                QStringLiteral("screen-recording-action-toolbar") &&
            recordingPage->sections.at(recordingPage->sections.size() - 3).id ==
                QStringLiteral("screen-recording-capture") &&
            recordingToolbarSection->title.translated() == QStringLiteral("Action toolbar") &&
            recordingToolbarSection->items.size() == 1 &&
            recordingToolbarEditor->configurationKey ==
                QStringLiteral("screen_recording/action_tools_layout") &&
            std::get<settings::SettingsCustomDefinition>(recordingToolbarEditor->payload)
                    .renderer == settings::SettingsCustomRenderer::RecordingToolbarEditor &&
            recordingToolbarSection->reset ==
                settings::SettingsSectionReset::ScreenRecordingActionToolbar &&
            settings::builtInSettingsRegistry()
                    .fieldsForReset(settings::SettingsSectionReset::ScreenRecordingActionToolbar)
                    .size() == 1,
        "recording action toolbar must have a dedicated category, renderer and reset scope");
    const auto* recordingToolbarField =
        settings::builtInSettingsRegistry().field(recordingToolbarEditor->id);
    require(recordingToolbarField != nullptr &&
                recordingToolbarField->sectionId == recordingToolbarSection->id &&
                recordingToolbarField->reset == recordingToolbarSection->reset,
            "recording action toolbar reset belongs only to its own category");

    const auto* recordingInteraction = catalog.section(
        QStringLiteral("screen-recording"), QStringLiteral("screen-recording-interaction"));
    const auto* recordingAutoHide = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-interaction"),
         QStringLiteral("screen-recording.auto-hide-toolbar")});
    const auto* recordingAutoExit = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-interaction"),
         QStringLiteral("screen-recording.auto-exit-after-recording-ends")});
    const auto* recordingNotify = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-interaction"),
         QStringLiteral("screen-recording.notify-after-export-completes")});
    const auto* recordingDelete = catalog.item(
        {QStringLiteral("screen-recording"), QStringLiteral("screen-recording-interaction"),
         QStringLiteral("screen-recording.delete-files-on-recording-close")});
    require(recordingInteraction != nullptr && recordingAutoExit != nullptr &&
                recordingPage->sections.constLast().id == recordingInteraction->id &&
                recordingInteraction->title.translated() == QStringLiteral("Interaction") &&
                recordingInteraction->items.size() == 5 &&
                recordingInteraction->reset ==
                    settings::SettingsSectionReset::ScreenRecordingInteraction &&
                recordingAutoExit->title.translated() ==
                    QStringLiteral("Auto exit after recording ends") &&
                recordingAutoExit->configurationKey ==
                    QStringLiteral("screen_recording/auto_exit_after_recording_ends") &&
                std::get<settings::SettingsSwitchDefinition>(recordingAutoExit->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds &&
                settings::builtInSettingsRegistry()
                        .fieldsForReset(settings::SettingsSectionReset::ScreenRecordingInteraction)
                        .size() == 5,
            "recording Interaction must follow Action Toolbar with its own auto-exit reset scope");
    require(recordingAutoHide != nullptr &&
                recordingInteraction->items.constFirst().id == recordingAutoHide->id &&
                recordingInteraction->items.at(1).id == recordingAutoExit->id &&
                recordingAutoHide->title.translated() == QStringLiteral("Auto-hide toolbar") &&
                recordingAutoHide->description.translated() ==
                    QStringLiteral("Hide the toolbar near the left or right screen edge. Hover "
                                   "over the edge control to show it again") &&
                recordingAutoHide->configurationKey ==
                    QStringLiteral("screen_recording/auto_hide_toolbar") &&
                std::get<settings::SettingsSwitchDefinition>(recordingAutoHide->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenRecordingAutoHideToolbar &&
                !storage::ConfigurationSchema::defaultValue(recordingAutoHide->configurationKey)
                     .toBool(),
            "toolbar auto-hide must be an opt-in Interaction setting with edge-reveal guidance");
    const auto* recordingAutoHideField =
        settings::builtInSettingsRegistry().field(recordingAutoHide->id);
    require(recordingAutoHideField != nullptr &&
                recordingAutoHideField->kind == settings::SettingsFieldKind::Switch &&
                recordingAutoHideField->reset ==
                    settings::SettingsSectionReset::ScreenRecordingInteraction &&
                !recordingAutoHideField->defaultValue.toBool(),
            "toolbar auto-hide must share the Interaction reset and boolean settings interface");
    require(recordingNotify != nullptr &&
                recordingNotify->title.translated() ==
                    QStringLiteral("Notify after export completes") &&
                recordingNotify->configurationKey ==
                    QStringLiteral("screen_recording/notify_after_export_completes") &&
                std::get<settings::SettingsSwitchDefinition>(recordingNotify->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes,
            "recording export notifications belong to the Interaction category");
    require(recordingDelete != nullptr &&
                recordingDelete->title.translated() ==
                    QStringLiteral("Delete files on recording close") &&
                recordingDelete->configurationKey ==
                    QStringLiteral("screen_recording/delete_files_on_recording_close") &&
                std::get<settings::SettingsSwitchDefinition>(recordingDelete->payload).binding ==
                    settings::SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose &&
                recordingInteraction->items.at(2).id == recordingNotify->id &&
                recordingInteraction->items.at(3).id == recordingDelete->id,
            "delete files on close must follow export notifications in Interaction");
    const auto* recordingPrompts = settings::builtInSettingsRegistry().field(
        QStringLiteral("screen-recording.show-status-prompts"));
    require(
        recordingPrompts != nullptr &&
            recordingPrompts->kind == settings::SettingsFieldKind::Switch &&
            recordingPrompts->reset == settings::SettingsSectionReset::ScreenRecordingInteraction &&
            recordingPrompts->defaultValue.toBool() &&
            recordingPrompts->definition->configurationKey ==
                QStringLiteral("screen_recording/show_status_prompts") &&
            std::get<settings::SettingsSwitchDefinition>(recordingPrompts->definition->payload)
                    .binding == settings::SettingsSwitchBinding::ScreenRecordingShowStatusPrompts,
        "recording status prompts must be a default-on Interaction switch");

    const auto* selectionBorderColor =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("interface-screenshot"),
                      QStringLiteral("interface.screenshot.selection-border-color")});
    require(
        selectionBorderColor != nullptr &&
            screenshotSection.items.at(2).id ==
                QStringLiteral("interface.screenshot.selection-border-color") &&
            screenshotSection.items.at(3).id ==
                QStringLiteral("interface.screenshot.selection-mask-color") &&
            selectionBorderColor->configurationKey ==
                QStringLiteral("screenshot_ui/selection_border_color") &&
            selectionBorderColor->title.translated() == QStringLiteral("Selection border color") &&
            selectionBorderColor->description.translated() ==
                QStringLiteral("Set the border color of the screenshot selection") &&
            std::get<settings::SettingsColorDefinition>(selectionBorderColor->payload).binding ==
                settings::SettingsColorBinding::SelectionBorderColor &&
            storage::ConfigurationSchema::defaultValue(selectionBorderColor->configurationKey) ==
                QStringLiteral("#4096FFFF"),
        "the interface Screenshot section must expose a selection border color above the mask "
        "color, defaulting to #4096ff");

    const auto& pinSection =
        *catalog.section(QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"));
    const auto* pinPage = catalog.page(QStringLiteral("pinned-windows"));
    require(pinPage != nullptr && pinPage->sections.size() == 5 &&
                pinPage->sections.at(0).id == QStringLiteral("pin-to-screen-settings") &&
                pinPage->sections.at(0).title.translated() == QStringLiteral("Interaction") &&
                pinPage->sections.at(0).items.size() == 15 &&
                pinPage->sections.at(0).items.at(3).id ==
                    QStringLiteral("pin-to-screen.rectangular-text-selection-when-displayed") &&
                pinPage->sections.at(0).items.at(5).id ==
                    QStringLiteral("pin-to-screen.auto-resize-window") &&
                pinPage->sections.at(0).items.at(6).id ==
                    QStringLiteral("pin-to-screen.ignore-image-processing-on-export") &&
                pinPage->sections.at(1).id == pinSection.id &&
                pinSection.title.translated() == QStringLiteral("Window interface") &&
                pinPage->sections.at(2).id == QStringLiteral("pin-to-screen-text-style") &&
                pinPage->sections.at(3).id == QStringLiteral("pin-to-screen-image-rendering") &&
                pinPage->sections.at(3).title.translated() == QStringLiteral("Image rendering") &&
                pinPage->sections.at(3).reset ==
                    settings::SettingsSectionReset::PinImageRendering &&
                pinPage->sections.at(3).items.size() == 1 &&
                pinPage->sections.at(4).id == QStringLiteral("pin-to-screen-toolbar") &&
                pinPage->sections.at(4).title.translated() == QStringLiteral("Action toolbar") &&
                pinPage->sections.at(4).items.size() == 1 &&
                pinPage->sections.at(4).items.constFirst().id == pinnedEditor->id &&
                pinSection.reset == settings::SettingsSectionReset::PinToScreen &&
                pinPage->sections.at(4).reset == settings::SettingsSectionReset::PinToScreenToolbar,
            "pinned settings place Image rendering between Text style and Action toolbar");
    const auto& pinRegistry = settings::builtInSettingsRegistry();
    for (const auto& section : pinPage->sections) {
        const auto& fields = pinRegistry.fieldsForReset(section.reset);
        require(fields.size() == section.items.size(), "pinned resets cover only their own fields");
        for (const int fieldIndex : fields) {
            require(pinRegistry.fields().at(fieldIndex).sectionId == section.id,
                    "pinned reset scopes must remain independent");
        }
    }
    const settings::SettingsSearchIndex pinSearch(pinRegistry);
    const auto scalingResults = pinSearch.search(QStringLiteral("image scaling effect"));
    require(
        !scalingResults.isEmpty() &&
            scalingResults.constFirst().location ==
                settings::SettingsLocation{pinPage->id, pinPage->sections.at(3).id,
                                           QStringLiteral("pin-to-screen.image-scaling-effect")},
        "image scaling search opens the control in Image rendering");
    const auto pinnedToolbarResults = pinSearch.search(QStringLiteral("custom pinned toolbar"));
    require(!pinnedToolbarResults.isEmpty() &&
                pinnedToolbarResults.constFirst().location ==
                    settings::SettingsLocation{pinPage->id, QStringLiteral("pin-to-screen-toolbar"),
                                               pinnedEditor->id},
            "pinned toolbar search navigates to its separate section");
    const auto* pinBorderActiveColor =
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("interface.pin-to-screen.border-active-color")});
    require(
        pinSection.items.size() == 9 && pinBorderActiveColor != nullptr &&
            pinBorderActiveColor->configurationKey ==
                QStringLiteral("pin_to_screen/border_active_color") &&
            std::get<settings::SettingsColorDefinition>(pinBorderActiveColor->payload).binding ==
                settings::SettingsColorBinding::PinBorderActiveColor &&
            storage::ConfigurationSchema::defaultValue(pinBorderActiveColor->configurationKey) ==
                QStringLiteral("#69B1FFFF"),
        "pin to screen must expose a border active color defaulting to #69b1ff");

    const auto* lockedColor =
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("interface.pin-to-screen.locked-border-color")});
    require(
        lockedColor && lockedColor->title.translated() == QStringLiteral("Locked border color") &&
            std::get<settings::SettingsColorDefinition>(lockedColor->payload).binding ==
                settings::SettingsColorBinding::PinLockedBorderColor &&
            storage::ConfigurationSchema::defaultValue(lockedColor->configurationKey) ==
                QStringLiteral("#FAAD14FF"),
        "locked border color must be searchable, resettable, and default to Ant Design warning");

    const auto& borderWidth = pinSection.items.at(1);
    require(borderWidth.title.translated() == QStringLiteral("Border width") &&
                borderWidth.configurationKey == QStringLiteral("pin_to_screen/border_width") &&
                std::get<settings::SettingsSliderDefinition>(borderWidth.payload).binding ==
                    settings::SettingsSliderBinding::PinBorderWidth,
            "border width slider follows the border visibility default");
    const auto* borderDefault =
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("interface.pin-to-screen.show-border-by-default")});
    const auto* shadowDefault =
        catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("interface.pin-to-screen.show-shadow-by-default")});
    require(
        borderDefault && shadowDefault && pinSection.items.at(0).id == borderDefault->id &&
            pinSection.items.at(5).id == shadowDefault->id &&
            borderDefault->configurationKey ==
                QStringLiteral("pin_to_screen/show_border_by_default") &&
            shadowDefault->configurationKey ==
                QStringLiteral("pin_to_screen/show_shadow_by_default") &&
            std::get<settings::SettingsSwitchDefinition>(borderDefault->payload).binding ==
                settings::SettingsSwitchBinding::PinShowBorderByDefault &&
            std::get<settings::SettingsSwitchDefinition>(shadowDefault->payload).binding ==
                settings::SettingsSwitchBinding::PinShowShadowByDefault &&
            storage::ConfigurationSchema::defaultValue(borderDefault->configurationKey) == true &&
            storage::ConfigurationSchema::defaultValue(shadowDefault->configurationKey) == false,
        "new pin appearance defaults must expose an enabled border and disabled shadow");
    struct ShadowColorFixture {
        const char* id;
        const char* key;
        qsizetype position;
        settings::SettingsColorBinding binding;
        const char* defaultRgba;
    };
    const ShadowColorFixture shadowColors[] = {
        {"interface.pin-to-screen.shadow-color", "pin_to_screen/shadow_color", 6,
         settings::SettingsColorBinding::PinShadowColor, "#BFBFBFFF"},
        {"interface.pin-to-screen.shadow-active-color", "pin_to_screen/shadow_active_color", 7,
         settings::SettingsColorBinding::PinShadowActiveColor, "#69B1FFFF"},
        {"interface.pin-to-screen.locked-shadow-color", "pin_to_screen/locked_shadow_color", 8,
         settings::SettingsColorBinding::PinLockedShadowColor, "#FAAD14FF"},
    };
    for (const auto& fixture : shadowColors) {
        const auto* item =
            catalog.item({QStringLiteral("pinned-windows"), QStringLiteral("pin-to-screen"),
                          QString::fromLatin1(fixture.id)});
        require(
            item && pinSection.items.at(fixture.position).id == item->id &&
                item->configurationKey == QString::fromLatin1(fixture.key) &&
                std::get<settings::SettingsColorDefinition>(item->payload).binding ==
                    fixture.binding &&
                std::get<settings::SettingsColorDefinition>(item->payload).alphaChannelEnabled &&
                storage::ConfigurationSchema::defaultValue(item->configurationKey) ==
                    QString::fromLatin1(fixture.defaultRgba),
            "pin shadow colors must expose separate resettable RGBA fields");
    }

    const auto* retention =
        storage::ConfigurationSchema::entry(QStringLiteral("capture_history/retention_days"));
    const auto* shortcuts =
        storage::ConfigurationSchema::entry(QStringLiteral("global_shortcuts/screenshot"));
    require(retention != nullptr &&
                retention->valueKind == storage::ConfigurationValueKind::Integer &&
                retention->integerRange.has_value() && retention->integerRange->minimum == 1 &&
                retention->integerRange->maximum == 365,
            "integer schema metadata must expose renderer constraints");
    require(shortcuts != nullptr &&
                shortcuts->valueKind == storage::ConfigurationValueKind::ShortcutList &&
                shortcuts->maximumListItems == 2,
            "shortcut schema metadata must expose list limits");
}

void globalMouseSettingsHaveStableContracts() {
    using Action = settings::SettingsGlobalMouseAction;
    using Reset = settings::SettingsSectionReset;
    struct Expectation {
        const char* id;
        const char* title;
        const char* key;
        Action action;
    };
    const Expectation expectations[] = {
        {"global-mouse.screenshot", "Screenshot", "global_mouse/screenshot", Action::Screenshot},
        {"global-mouse.screenshot-copy", "Copy to clipboard", "global_mouse/screenshot_copy",
         Action::ScreenshotCopy},
        {"global-mouse.screenshot-fixed", "Pin to screen", "global_mouse/screenshot_fixed",
         Action::ScreenshotPinToScreen},
        {"global-mouse.screenshot-ocr", "Text recognition", "global_mouse/screenshot_ocr",
         Action::ScreenshotOcr},
        {"global-mouse.screenshot-ocr-copy", "Copy after text recognition",
         "global_mouse/screenshot_ocr_copy", Action::ScreenshotOcrCopy},
        {"global-mouse.screenshot-translation", "Text translation",
         "global_mouse/screenshot_translation", Action::ScreenshotTranslation},
        {"global-mouse.screenshot-save", "Save as file", "global_mouse/screenshot_save",
         Action::ScreenshotSave},
        {"global-mouse.screenshot-quick-save", "Quick save", "global_mouse/screenshot_quick_save",
         Action::ScreenshotQuickSave},
        {"global-mouse.screen-recording", "Screen recording", "global_mouse/screen_recording",
         Action::ScreenRecording},
        {"global-mouse.radial-menu", "Wheel menu", "global_mouse/radial_menu", Action::RadialMenu},
    };

    const settings::SettingsRegistry& registry = settings::builtInSettingsRegistry();
    const settings::SettingsCatalog& catalog = registry.catalog();
    const auto* page = catalog.page(QStringLiteral("global-mouse"));
    const auto* section =
        catalog.section(QStringLiteral("global-mouse"), QStringLiteral("screenshot"));
    require(page != nullptr && page->route == QStringLiteral("/global-mouse") &&
                page->sections.size() == 3 && section == &page->sections.constFirst() &&
                page->sections.constLast().id == QStringLiteral("other") &&
                page->sections.constLast().reset == Reset::GlobalMouseOther &&
                page->sections.constLast().items.size() == 1,
            "Global mouse must be a stable top-level page with Other last");
    const auto* recording =
        catalog.section(QStringLiteral("global-mouse"), QStringLiteral("screen-recording"));
    require(recording != nullptr && recording->items.size() == 1 &&
                recording->title.translated() == QStringLiteral("Screen recording") &&
                recording->reset == Reset::GlobalMouseScreenRecording &&
                recording->itemLayout == settings::SettingsSectionItemLayout::VerticalList,
            "Screen recording must have its own category and one configurable function");
    require(section->reset == Reset::GlobalMouseScreenshot &&
                section->itemLayout == settings::SettingsSectionItemLayout::VerticalList &&
                section->items.size() == 8 &&
                section->items.constFirst().id == QStringLiteral("global-mouse.screenshot"),
            "Global mouse Screenshot must start with the plain screenshot action");

    const auto& navigation = catalog.navigation();
    const auto* quick = std::get_if<settings::SettingsNavigationPageDefinition>(&navigation.at(0));
    const auto* globalMouse =
        std::get_if<settings::SettingsNavigationPageDefinition>(&navigation.at(1));
    const auto* history =
        std::get_if<settings::SettingsNavigationPageDefinition>(&navigation.at(2));
    const auto* pinned = std::get_if<settings::SettingsNavigationPageDefinition>(&navigation.at(3));
    const auto* translation =
        std::get_if<settings::SettingsNavigationPageDefinition>(&navigation.at(4));
    require(quick != nullptr && quick->pageId == QStringLiteral("global-hotkeys") &&
                globalMouse != nullptr && globalMouse->id == QStringLiteral("nav.global-mouse") &&
                globalMouse->pageId == QStringLiteral("global-mouse") && globalMouse->iconFactory &&
                globalMouse->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::WheelMouse() &&
                pinned != nullptr && pinned->pageId == QStringLiteral("pin-to-screen-management") &&
                pinned->iconFactory &&
                pinned->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::PinToScreenManagement() &&
                translation != nullptr && translation->pageId == QStringLiteral("translation") &&
                translation->iconFactory && history != nullptr &&
                history->pageId == QStringLiteral("screenshot-history"),
            "navigation order must be Global shortcuts, Global mouse, Screenshot history, Pin to "
            "Screen Management, Translation");

    for (qsizetype index = 0; index < static_cast<qsizetype>(std::size(expectations)); ++index) {
        const auto& expected = expectations[index];
        const auto& item = index < section->items.size() ? section->items.at(index)
                           : index == section->items.size()
                               ? recording->items.constFirst()
                               : page->sections.constLast().items.constFirst();
        const auto* payload =
            std::get_if<settings::SettingsGlobalMouseActionDefinition>(&item.payload);
        const auto* descriptor = registry.field(QString::fromLatin1(expected.id));
        require(
            item.id == QString::fromLatin1(expected.id) &&
                item.title.translated() == QString::fromLatin1(expected.title) &&
                item.description.translated() == QString::fromLatin1(expected.title) &&
                item.configurationKey == QString::fromLatin1(expected.key) && payload != nullptr &&
                payload->action == expected.action && descriptor != nullptr &&
                descriptor->kind == settings::SettingsFieldKind::GlobalMouseAction &&
                descriptor->defaultValue ==
                    storage::ConfigurationSchema::defaultValue(QString::fromLatin1(expected.key)) &&
                registry.fieldForGlobalMouseAction(expected.action) == descriptor,
            "Global mouse action metadata and typed registry bindings must remain stable");
    }
    for (const auto& group : page->sections) {
        const auto& indexes = registry.fieldsForReset(group.reset);
        require(indexes.size() == group.items.size(),
                "each global mouse reset must cover exactly one section");
        for (const int index : indexes)
            require(registry.fields().at(index).sectionId == group.id &&
                        registry.fields().at(index).pageId == page->id,
                    "global mouse reset must exclude actions in other sections");
    }
}

void globalShortcutActionsHaveStableContracts() {
    using Action = snow_shot::presentation::GlobalShortcutAction;
    const auto* shortcutsPage =
        settings::builtInSettingsRegistry().catalog().page(QStringLiteral("global-hotkeys"));
    require(shortcutsPage != nullptr &&
                shortcutsPage->title.translated() == QStringLiteral("Global shortcuts") &&
                shortcutsPage->description.translated() == QStringLiteral("Global shortcuts page"),
            "global shortcuts must expose the renamed page and description");

    const auto& sections = shortcutsPage->sections;
    const auto screenshot =
        std::find_if(sections.cbegin(), sections.cend(),
                     [](const auto& section) { return section.id == u"screenshot"; });
    require(screenshot != sections.cend(), "global shortcuts must have a screenshot section");
    const auto& rows = screenshot->items;
    const auto focused = std::find_if(rows.cbegin(), rows.cend(), [](const auto& item) {
        return item.id == u"quick.screenshot-focused-window";
    });
    require(focused != rows.cend() && std::next(focused) != rows.cend() &&
                std::next(focused)->id == u"quick.screenshot-repeat-last-capture" &&
                std::next(focused)->title.translated() == u"Last screenshot selection" &&
                storage::ConfigurationSchema::defaultValue(std::next(focused)->configurationKey) ==
                    QJsonArray{},
            "Last screenshot selection must be unassigned directly below Focused window");
    require(std::next(focused)->description.translated() ==
                u"Capture and copy the selection from the last screenshot, or the focused window "
                u"if the selection is unavailable",
            "the shortcut must explain which selection is used and the focused window fallback");
    const auto& repeatShortcut =
        std::get<settings::SettingsShortcutActionDefinition>(std::next(focused)->payload);
    require(repeatShortcut.iconFactory &&
                repeatShortcut.iconFactory() ==
                    presentation::icons::custom::outlined::ScreenshotRepeatLastCapture(),
            "Last screenshot selection must use its dedicated capture frame icon");
    const auto other = std::find_if(sections.cbegin(), sections.cend(),
                                    [](const auto& section) { return section.id == u"other"; });
    require(other != sections.cend() && std::next(other) != sections.cend(),
            "Other is followed by a settings section");
    const auto& silent = *std::next(other);
    require(
        silent.id == u"silent-execution" && silent.title.translated() == u"Silent execution" &&
            silent.reset == settings::SettingsSectionReset::SilentExecution &&
            silent.items.size() == 3,
        "the silent execution section sits directly below Other with three resettable settings");
    const auto* scenarios =
        std::get_if<settings::SettingsMultiSelectDefinition>(&silent.items[0].payload);
    const auto* minimalMode =
        std::get_if<settings::SettingsSwitchDefinition>(&silent.items[1].payload);
    const auto* exclusions =
        std::get_if<settings::SettingsMultiSelectDefinition>(&silent.items[2].payload);
    require(scenarios && scenarios->options.size() == 2 &&
                scenarios->options[0].value.toString() == u"global_shortcuts" &&
                scenarios->options[1].value.toString() == u"global_mouse" &&
                scenarios->placeholder.translated() == u"Select scenarios" && exclusions &&
                exclusions->options.size() == 4,
            "scenario and exclusion selectors support independent choices");
    const QJsonArray scenarioIds{QStringLiteral("global_shortcuts"),
                                 QStringLiteral("global_mouse")};
    const QJsonArray actionIds{QStringLiteral("quick_save"),
                               QStringLiteral("text_recognition_copy")};
    const auto scenarioKey = QStringLiteral("silent_execution/applies_to");
    const auto savedScenarios = storage::ConfigurationSchema::normalize(scenarioKey, scenarioIds);
    const auto savedActions = storage::ConfigurationSchema::normalize(
        QStringLiteral("silent_execution/excluded_actions"), actionIds);
    require(savedScenarios.valid && !savedScenarios.changed &&
                savedScenarios.value.toArray() == scenarioIds && savedActions.valid &&
                !savedActions.changed && savedActions.value.toArray() == actionIds,
            "retain both global inputs and the OCR copy exclusion");
    const auto obsolete = QStringLiteral("auto_execute_after_text_recognition");
    const auto mixed = storage::ConfigurationSchema::normalize(
        scenarioKey, QJsonArray{obsolete, QStringLiteral("global_mouse")});
    const auto onlyObsolete =
        storage::ConfigurationSchema::normalize(scenarioKey, QJsonArray{obsolete});
    require(mixed.valid && mixed.changed &&
                mixed.value.toArray() == QJsonArray{QStringLiteral("global_mouse")} &&
                onlyObsolete.valid && onlyObsolete.changed && onlyObsolete.value == QJsonArray{},
            "drop the retired OCR scenario without enabling other inputs or losing saved inputs");
    require(minimalMode &&
                minimalMode->binding ==
                    settings::SettingsSwitchBinding::SilentExecutionMinimalMode &&
                silent.items[1].title.translated() == u"Minimal mode",
            "the silent execution switch is labeled Minimal mode");
    struct ShortcutExpectation {
        Action action;
        const char* sectionId;
        const char* itemId;
        const char* configurationKey;
        settings::SettingsCommandKind commandKind;
        settings::SettingsShortcutAdjustment adjustment =
            settings::SettingsShortcutAdjustment::None;
    };

    const QVector<ShortcutExpectation> expectations{
        {Action::Screenshot, "screenshot", "quick.screenshot", "global_shortcuts/screenshot",
         settings::SettingsCommandKind::CaptureScreenshot},
        {Action::ScreenshotDelay, "screenshot", "quick.screenshot-delay",
         "global_shortcuts/screenshot_delay", settings::SettingsCommandKind::ExecuteQuickAction,
         settings::SettingsShortcutAdjustment::ScreenshotDelaySeconds},
        {Action::ScreenshotPinToScreen, "screenshot", "quick.screenshot-fixed",
         "global_shortcuts/screenshot_fixed", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotOcr, "screenshot", "quick.screenshot-ocr",
         "global_shortcuts/screenshot_ocr", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotOcrCopy, "screenshot", "quick.screenshot-ocr-copy",
         "global_shortcuts/screenshot_ocr_copy", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotTranslation, "screenshot", "quick.screenshot-translation",
         "global_shortcuts/screenshot_translation",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotScrolling, "screenshot", "quick.screenshot-scrolling",
         "global_shortcuts/screenshot_scrolling",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotCopy, "screenshot", "quick.screenshot-copy",
         "global_shortcuts/screenshot_copy", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotSave, "screenshot", "quick.screenshot-save",
         "global_shortcuts/screenshot_save", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotQuickSave, "screenshot", "quick.screenshot-quick-save",
         "global_shortcuts/screenshot_quick_save",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotPinWindowToScreen, "screenshot", "quick.screenshot-pin-window-to-screen",
         "global_shortcuts/screenshot_pin_window_to_screen",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotFullScreen, "screenshot", "quick.screenshot-full-screen",
         "global_shortcuts/screenshot_full_screen",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotFocusedWindow, "screenshot", "quick.screenshot-focused-window",
         "global_shortcuts/screenshot_focused_window",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenshotRepeatLastCapture, "screenshot", "quick.screenshot-repeat-last-capture",
         "global_shortcuts/screenshot_repeat_last_capture",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::OpenCaptureHistory, "screenshot", "quick.open-capture-history",
         "global_shortcuts/open_capture_history",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenRecord, "screen-recording", "quick.screen-record",
         "global_shortcuts/screen_record", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ScreenRecordCopy, "screen-recording", "quick.screen-record-copy",
         "global_shortcuts/screen_record_copy", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::OpenScreenRecordingFolder, "screen-recording",
         "quick.open-screen-recording-folder", "global_shortcuts/open_screen_recording_folder",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::OpenPinToScreenManagement, "pin-to-screen", "quick.open-pin-to-screen-management",
         "global_shortcuts/open_pin_to_screen_management",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::SwitchWindowGroup, "pin-to-screen", "quick.switch-window-group",
         "global_shortcuts/switch_window_group", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::RadialMenu, "other", "quick.radial-menu", "global_shortcuts/radial_menu",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::GlobalCanvas, "other", "quick.global-canvas", "global_shortcuts/global_canvas",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::StitchSelectedImages, "other", "quick.stitch-selected-images",
         "global_shortcuts/stitch_selected_images",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::SplitSelectedImages, "other", "quick.split-selected-images",
         "global_shortcuts/split_selected_images",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::EditSelectedImages, "other", "quick.edit-selected-images",
         "global_shortcuts/edit_selected_images",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::CompressSelectedImages, "other", "quick.compress-selected-images",
         "global_shortcuts/compress_selected_images",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::TranslateSelectedText, "other", "quick.translate-selected-text",
         "global_shortcuts/translate_selected_text",
         settings::SettingsCommandKind::ExecuteQuickAction},
#ifdef Q_OS_WIN
        {Action::ToggleWindowUnderCursorAlwaysOnTop, "other",
         "quick.toggle-window-under-cursor-always-on-top",
         "global_shortcuts/toggle_window_under_cursor_always_on_top",
         settings::SettingsCommandKind::ExecuteQuickAction},
#endif
        {Action::ToggleGlobalShortcuts, "other", "quick.toggle-global-hotkeys",
         "global_shortcuts/toggle_global_hotkeys",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ToggleGlobalMouse, "other", "quick.toggle-global-mouse",
         "global_shortcuts/toggle_global_mouse", settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::ToggleFocusedWindowRules, "other",
         "quick.toggle-disable-on-focused-fullscreen-window",
         "global_shortcuts/toggle_disable_on_focused_fullscreen_window",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::PinClipboardContent, "pin-to-screen", "quick.pin-clipboard-content",
         "global_shortcuts/pin_clipboard_content",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::RestoreLastClosedWindows, "pin-to-screen", "quick.restore-last-closed-windows",
         "global_shortcuts/restore_last_closed_windows",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::HideShowAllWindows, "pin-to-screen", "quick.hide-show-all-windows",
         "global_shortcuts/hide_show_all_windows",
         settings::SettingsCommandKind::ExecuteQuickAction},
        {Action::PinSelectedFiles, "pin-to-screen", "quick.pin-selected-files",
         "global_shortcuts/pin_selected_files", settings::SettingsCommandKind::ExecuteQuickAction},
    };

    const settings::SettingsCatalog& catalog = settings::builtInSettingsRegistry().catalog();
    QSet<Action> actions;
    for (const ShortcutExpectation& expectation : expectations) {
        const settings::SettingsLocation location{QStringLiteral("global-hotkeys"),
                                                  QString::fromLatin1(expectation.sectionId),
                                                  QString::fromLatin1(expectation.itemId)};
        const auto* item = catalog.item(location);
        require(item != nullptr, "every global-hotkey shortcut item must exist");
        require(item->configurationKey == QString::fromLatin1(expectation.configurationKey),
                "global-hotkey shortcut persistence keys must remain stable");

        const auto* shortcut =
            std::get_if<settings::SettingsShortcutActionDefinition>(&item->payload);
        require(shortcut != nullptr && shortcut->shortcutAction == expectation.action &&
                    shortcut->command.kind == expectation.commandKind &&
                    shortcut->adjustment == expectation.adjustment,
                "global-hotkey shortcut payloads must match their declared action contracts");
        require(!actions.contains(shortcut->shortcutAction),
                "global-hotkey shortcut actions must be unique");
        actions.insert(shortcut->shortcutAction);

        const auto command = catalog.commandForShortcut(expectation.action);
        require(command.has_value() && command->kind == expectation.commandKind,
                "every global-hotkey shortcut must resolve to its configured command");
        if (expectation.commandKind == settings::SettingsCommandKind::CaptureScreenshot ||
            expectation.commandKind == settings::SettingsCommandKind::ExecuteQuickAction) {
            require(shortcut->command.shortcutAction == expectation.action &&
                        command->shortcutAction == expectation.action,
                    "action commands must dispatch their originating shortcut action");
        }
    }

    require(actions.size() == expectations.size() &&
                expectations.size() == 34 + WINDOW_TOPMOST_ACTION_COUNT,
            "the global-hotkeys catalog must expose all shortcut actions exactly once");
    require(catalog.shortcutActionTitle(Action::StitchSelectedImages, 0) ==
                    QStringLiteral("Image stitching") &&
                catalog.shortcutActionTitle(Action::SplitSelectedImages, 0) ==
                    QStringLiteral("Image splitting") &&
                catalog.shortcutActionTitle(Action::EditSelectedImages, 0) ==
                    QStringLiteral("Image editing") &&
                catalog.shortcutActionTitle(Action::CompressSelectedImages, 0) ==
                    QStringLiteral("Image compression"),
            "only tray labels use feature names for selected-image commands");
    const auto* stitch = catalog.itemForShortcut(Action::StitchSelectedImages);
    const auto* stitchSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/stitch_selected_images"));
    require(
        stitch && stitch->title.translated() == QStringLiteral("Stitch selected images") &&
            std::get<settings::SettingsShortcutActionDefinition>(stitch->payload).iconFactory() ==
                snow_shot::presentation::icons::custom::outlined::ImageStitching() &&
            stitchSchema && stitchSchema->defaultValue.toArray().isEmpty(),
        "stitch selected images uses its existing icon and starts unassigned");
    const auto* split = catalog.itemForShortcut(Action::SplitSelectedImages);
    const auto* splitSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/split_selected_images"));
    require(
        split && split->title.translated() == QStringLiteral("Split selected images") &&
            std::get<settings::SettingsShortcutActionDefinition>(split->payload).iconFactory() ==
                snow_shot::presentation::icons::custom::outlined::ImageSplitting() &&
            splitSchema && splitSchema->defaultValue.toArray().isEmpty(),
        "split selected images uses its existing icon and starts unassigned");
    const auto* edit = catalog.itemForShortcut(Action::EditSelectedImages);
    const auto* editSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/edit_selected_images"));
    require(edit && edit->title.translated() == QStringLiteral("Edit selected images") &&
                std::get<settings::SettingsShortcutActionDefinition>(edit->payload).iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::ImageEditing() &&
                editSchema && editSchema->defaultValue.toArray().isEmpty(),
            "edit selected images uses its existing icon and starts unassigned");
    const auto* compress = catalog.itemForShortcut(Action::CompressSelectedImages);
    require(
        compress &&
            std::get<settings::SettingsShortcutActionDefinition>(compress->payload).iconFactory() ==
                snow_shot::presentation::icons::custom::outlined::ImageCompression(),
        "compress selected images uses its dedicated image compression icon");
    const auto* pinnedManagementShortcut =
        catalog.itemForShortcut(Action::OpenPinToScreenManagement);
    const auto* pinnedManagementSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/open_pin_to_screen_management"));
    require(pinnedManagementShortcut != nullptr &&
                pinnedManagementShortcut->title.translated() ==
                    QStringLiteral("Pin to screen management") &&
                pinnedManagementSchema != nullptr &&
                pinnedManagementSchema->defaultValue.toArray().isEmpty(),
            "Pin to Screen Management must start without an assigned global hotkey");
    const auto* switcher = catalog.itemForShortcut(Action::SwitchWindowGroup);
    require(switcher && switcher->title.translated() == QStringLiteral("Switch window group") &&
                !std::get<settings::SettingsShortcutActionDefinition>(switcher->payload)
                     .showInTrayMenu &&
                storage::ConfigurationSchema::defaultValue(
                    QStringLiteral("global_shortcuts/switch_window_group"))
                    .toArray()
                    .isEmpty(),
            "group switching is unassigned and excluded from the tray");
    for (const auto& group : catalog.trayMenuGroups())
        for (const auto& option : group.options)
            require(option.id != switcher->id,
                    "group switching is not a tray customization option");
    for (const auto& group : settings::builtInTrayCommandManifest().groups)
        for (const auto& option : group.options)
            require(option.id != switcher->id, "compact tray manifest excludes group switching");
    const auto* wheelMenu = catalog.itemForShortcut(Action::RadialMenu);
    require(wheelMenu && wheelMenu->title.translated() == QStringLiteral("Wheel menu") &&
                wheelMenu->description.translated() ==
                    QStringLiteral("Open the wheel menu at the pointer"),
            "the global shortcut exposes the wheel menu name and description");
    const auto& wheelShortcut =
        std::get<settings::SettingsShortcutActionDefinition>(wheelMenu->payload);
    require(wheelShortcut.iconFactory &&
                wheelShortcut.iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::WheelMenu(),
            "the global shortcut uses the wheel menu icon");
    const auto* canvasItem = catalog.itemForShortcut(Action::GlobalCanvas);
    const auto* canvasSchema =
        storage::ConfigurationSchema::entry(QStringLiteral("global_shortcuts/global_canvas"));
    require(canvasItem && canvasSchema && canvasSchema->defaultValue.toArray().isEmpty() &&
                canvasItem->title.translated() ==
                    QStringLiteral("Full-screen canvas (enable/disable click-through)"),
            "global canvas label and empty default");
    require(!catalog.commandForShortcut(Action::OpenSettings).has_value(),
            "Open Interface settings must not appear in Global shortcuts");

    const auto trayGroups = catalog.trayMenuGroups();
    QStringList trayOptionIds;
    QStringList checkableOptionIds;
    for (const auto& group : trayGroups) {
        for (const auto& option : group.options) {
            trayOptionIds.push_back(option.id);
            if (option.checkable) {
                checkableOptionIds.push_back(option.id);
            }
            if (option.kind == settings::SettingsTrayMenuOptionKind::QuickAction) {
                const auto command = catalog.commandForShortcut(option.shortcutAction);
                require(command.has_value(),
                        "every tray quick action must resolve to a shortcut command");
                const auto* quickItem = catalog.itemForShortcut(option.shortcutAction);
                const auto* quickPayload =
                    quickItem != nullptr ? std::get_if<settings::SettingsShortcutActionDefinition>(
                                               &quickItem->payload)
                                         : nullptr;
                const char* const expectedLabel =
                    quickPayload != nullptr && quickPayload->trayLabel.isValid()
                        ? quickPayload->trayLabel.source
                        : (quickItem != nullptr ? quickItem->title.source : nullptr);
                require(expectedLabel != nullptr && expectedLabel == option.label.source,
                        "tray quick-action labels must share the shortcut title or tray override");
                const auto title = catalog.shortcutActionTitle(option.shortcutAction, 7);
                require(!title.isEmpty() && !title.contains(QStringLiteral("%1")),
                        "tray quick-action labels must come from resolved canonical titles");
            }
        }
    }
    const auto* trayMenuSchema =
        storage::ConfigurationSchema::entry(QStringLiteral("tray/menu_options"));
    require(trayGroups.size() == 5 && trayGroups.at(0).id == QStringLiteral("screenshot") &&
                trayGroups.at(0).options.size() == 14 &&
                trayGroups.at(1).id == QStringLiteral("pin-to-screen") &&
                trayGroups.at(1).options.size() == 5 &&
                trayGroups.at(2).id == QStringLiteral("screen-recording") &&
                trayGroups.at(2).options.size() == 3 &&
                trayGroups.at(3).id == QStringLiteral("other") &&
                trayGroups.at(3).options.size() == 10 + WINDOW_TOPMOST_ACTION_COUNT &&
                trayGroups.at(4).id == QStringLiteral("system") &&
                trayGroups.at(4).options.size() == 4 &&
                trayOptionIds.size() == 36 + WINDOW_TOPMOST_ACTION_COUNT &&
                trayOptionIds.at(6) == QStringLiteral("quick.screenshot-scrolling") &&
                trayOptionIds.at(8) == QStringLiteral("quick.screenshot-save") &&
                trayOptionIds.at(9) == QStringLiteral("quick.screenshot-quick-save") &&
                trayOptionIds.at(11) == QStringLiteral("quick.screenshot-focused-window") &&
                trayOptionIds.at(12) == QStringLiteral("quick.screenshot-repeat-last-capture") &&
                trayOptionIds.at(13) == QStringLiteral("quick.open-capture-history") &&
                trayOptionIds.at(14) == QStringLiteral("quick.pin-clipboard-content") &&
                trayOptionIds.at(15) == QStringLiteral("quick.pin-selected-files") &&
                trayOptionIds.at(16) == QStringLiteral("quick.restore-last-closed-windows") &&
                trayOptionIds.at(17) == QStringLiteral("quick.hide-show-all-windows") &&
                trayOptionIds.at(18) == QStringLiteral("quick.open-pin-to-screen-management") &&
                trayOptionIds.at(19) == QStringLiteral("quick.screen-record") &&
                trayOptionIds.at(20) == QStringLiteral("quick.screen-record-copy") &&
                trayOptionIds.at(21) == QStringLiteral("quick.open-screen-recording-folder") &&
                trayOptionIds.at(22) == QStringLiteral("quick.radial-menu") &&
                trayOptionIds.at(23) == QStringLiteral("quick.global-canvas") &&
                trayOptionIds.at(24) == QStringLiteral("quick.stitch-selected-images") &&
                trayOptionIds.at(25) == QStringLiteral("quick.split-selected-images") &&
                trayOptionIds.at(26) == QStringLiteral("quick.edit-selected-images") &&
                trayOptionIds.at(27) == QStringLiteral("quick.compress-selected-images") &&
                trayOptionIds.at(28) == QStringLiteral("quick.translate-selected-text") &&
                trayOptionIds.at(29 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("quick.toggle-global-hotkeys") &&
                trayOptionIds.at(30 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("quick.toggle-global-mouse") &&
                trayOptionIds.at(31 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("quick.toggle-disable-on-focused-fullscreen-window") &&
                trayOptionIds.at(32 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("tray.window-grouping") &&
                trayGroups.at(4).options.at(0).kind ==
                    settings::SettingsTrayMenuOptionKind::WindowGrouping &&
                trayOptionIds.at(33 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("tray.show-main-window") &&
                trayOptionIds.at(34 + WINDOW_TOPMOST_ACTION_COUNT) ==
                    QStringLiteral("tray.restart-app") &&
                trayGroups.at(4).options.at(2).kind ==
                    settings::SettingsTrayMenuOptionKind::RestartApp &&
                trayGroups.at(4).options.at(2).iconFactory &&
                trayGroups.at(4).options.at(2).iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::Restart() &&
                trayOptionIds.at(35 + WINDOW_TOPMOST_ACTION_COUNT) == QStringLiteral("tray.exit") &&
                trayMenuSchema != nullptr && trayMenuSchema->allowedStringValues == trayOptionIds,
            "tray menu options must derive all global-hotkey groups and append system commands");

    const QJsonArray allTrayOptions = QJsonArray::fromStringList(trayOptionIds);
    const auto normalizedAllTrayOptions = storage::ConfigurationSchema::normalize(
        QStringLiteral("tray/menu_options"), allTrayOptions);
    require(normalizedAllTrayOptions.valid && !normalizedAllTrayOptions.changed &&
                normalizedAllTrayOptions.value.toArray() == allTrayOptions,
            "selecting every catalog tray option must preserve Restart App and Exit");

    for (const auto& id :
         {QStringLiteral("quick.open-pin-to-screen-management"),
          QStringLiteral("quick.hide-show-all-windows"), QStringLiteral("quick.radial-menu"),
          QStringLiteral("quick.global-canvas"), QStringLiteral("quick.stitch-selected-images"),
          QStringLiteral("quick.split-selected-images"),
          QStringLiteral("quick.edit-selected-images"),
          QStringLiteral("quick.toggle-global-mouse")}) {
        require(!trayMenuSchema->defaultValue.toArray().contains(id),
                "optional tray actions must remain hidden by default");
        const auto normalized = storage::ConfigurationSchema::normalize(
            QStringLiteral("tray/menu_options"), QJsonArray{id});
        require(normalized.value.toArray().contains(id),
                "optional tray selections must survive normalization");
    }

    require(!trayMenuSchema->defaultValue.toArray().contains(QStringLiteral("tray.restart-app")),
            "Restart App must remain unchecked in the default tray customization");

    const settings::SettingsTrayMenuOptionDefinition* shortcutToggleTrayOption = nullptr;
    for (const auto& group : trayGroups) {
        for (const auto& option : group.options) {
            if (option.id == QStringLiteral("quick.toggle-global-hotkeys")) {
                shortcutToggleTrayOption = &option;
            }
        }
    }
    const auto* shortcutToggleItem =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("other"),
                      QStringLiteral("quick.toggle-global-hotkeys")});
    require(
        shortcutToggleTrayOption != nullptr && shortcutToggleItem != nullptr &&
            shortcutToggleItem->title.source != nullptr &&
            QString::fromLatin1(shortcutToggleItem->title.source) ==
                QStringLiteral("Disable/enable global shortcuts") &&
            shortcutToggleTrayOption->kind == settings::SettingsTrayMenuOptionKind::QuickAction &&
            shortcutToggleTrayOption->label.source != nullptr &&
            QString::fromLatin1(shortcutToggleTrayOption->label.source) ==
                QStringLiteral("Disable global shortcuts") &&
            shortcutToggleTrayOption->checkable &&
            checkableOptionIds ==
                QStringList{QStringLiteral("quick.toggle-global-hotkeys"),
                            QStringLiteral("quick.toggle-global-mouse"),
                            QStringLiteral("quick.toggle-disable-on-focused-fullscreen-window")},
        "the tray must keep the historical label and toggle checkmark for the hotkey switch");

    const auto* delaySchema =
        storage::ConfigurationSchema::entry(QStringLiteral("screenshot/delay_seconds"));
    require(delaySchema != nullptr &&
                delaySchema->valueKind == storage::ConfigurationValueKind::Integer &&
                delaySchema->defaultValue.toInt() == 3 && delaySchema->integerRange.has_value() &&
                delaySchema->integerRange->minimum == 1 && delaySchema->integerRange->maximum == 10,
            "delayed screenshots must use the persisted 3-second default and 1-10 second range");

    const auto* toggleSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/toggle_global_hotkeys"));
    require(toggleSchema != nullptr &&
                toggleSchema->valueKind == storage::ConfigurationValueKind::ShortcutList &&
                toggleSchema->defaultValue.toArray().isEmpty() &&
                toggleSchema->maximumListItems == 2,
            "the global-hotkey toggle must ship without a default binding");
    const auto* mouseToggle = catalog.itemForShortcut(Action::ToggleGlobalMouse);
    const auto* mouseToggleSchema =
        storage::ConfigurationSchema::entry(QStringLiteral("global_shortcuts/toggle_global_mouse"));
    require(mouseToggle && mouseToggleSchema &&
                mouseToggleSchema->defaultValue.toArray().isEmpty() &&
                mouseToggle->title.translated() == QStringLiteral("Disable/enable global mouse"),
            "the global mouse toggle uses the requested title and starts unassigned");

    const auto* fullscreenToggleSchema = storage::ConfigurationSchema::entry(
        QStringLiteral("global_shortcuts/toggle_disable_on_focused_fullscreen_window"));
    require(fullscreenToggleSchema != nullptr &&
                fullscreenToggleSchema->valueKind ==
                    storage::ConfigurationValueKind::ShortcutList &&
                fullscreenToggleSchema->defaultValue.toArray().isEmpty() &&
                fullscreenToggleSchema->maximumListItems == 2,
            "the fullscreen suppression toggle must ship without a default binding");

    const auto* ocrItem =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screenshot"),
                      QStringLiteral("quick.screenshot-ocr")});
    const auto* ocrShortcut =
        ocrItem != nullptr
            ? std::get_if<settings::SettingsShortcutActionDefinition>(&ocrItem->payload)
            : nullptr;
    require(ocrShortcut != nullptr && ocrShortcut->iconFactory &&
                ocrShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::TextRecognition(),
            "Text recognition quick action must use the screenshot toolbar OCR icon");
    const auto* translationItem =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screenshot"),
                      QStringLiteral("quick.screenshot-translation")});
    const auto* translationShortcut =
        translationItem != nullptr
            ? std::get_if<settings::SettingsShortcutActionDefinition>(&translationItem->payload)
            : nullptr;
    const auto* screenshotSection =
        catalog.section(QStringLiteral("global-hotkeys"), QStringLiteral("screenshot"));
    require(screenshotSection != nullptr && screenshotSection->items.size() >= 11 &&
                screenshotSection->items.at(6).id == QStringLiteral("quick.screenshot-scrolling") &&
                screenshotSection->items.at(7).id == QStringLiteral("quick.screenshot-copy") &&
                screenshotSection->items.at(8).id == QStringLiteral("quick.screenshot-save") &&
                screenshotSection->items.at(9).id ==
                    QStringLiteral("quick.screenshot-quick-save") &&
                screenshotSection->items.at(10).id ==
                    QStringLiteral("quick.screenshot-pin-window-to-screen") &&
                screenshotSection->items.at(10).title.translated() ==
                    QStringLiteral("Pin window to screen"),
            "Pin window to screen must immediately follow Quick save");
    const auto* scrolling = catalog.itemForShortcut(Action::ScreenshotScrolling);
    const auto* scrollingSchema = storage::ConfigurationSchema::entry(scrolling->configurationKey);
    const auto& scrollingShortcut =
        std::get<settings::SettingsShortcutActionDefinition>(scrolling->payload);
    require(scrolling->title.translated() == QStringLiteral("Scrolling screenshot") &&
                scrollingSchema &&
                scrollingSchema->valueKind == storage::ConfigurationValueKind::ShortcutList &&
                scrollingSchema->maximumListItems == 2 &&
                scrollingSchema->defaultValue.toArray().isEmpty() &&
                scrollingShortcut.iconFactory &&
                scrollingShortcut.iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::ScrollingScreenshot(),
            "scrolling screenshot reuses its toolbar icon and supports two unset shortcuts");
    for (const auto action : {Action::ScreenshotSave, Action::ScreenshotQuickSave}) {
        const auto* item = catalog.itemForShortcut(action);
        const auto* schema = storage::ConfigurationSchema::entry(item->configurationKey);
        const auto& shortcut = std::get<settings::SettingsShortcutActionDefinition>(item->payload);
        require(schema && schema->valueKind == storage::ConfigurationValueKind::ShortcutList &&
                    schema->maximumListItems == 2 && schema->defaultValue.toArray().isEmpty(),
                "save shortcuts support two bindings and start unset");
        const bool saveAsFile = action == Action::ScreenshotSave;
        require(
            item->title.translated() ==
                    (saveAsFile ? QStringLiteral("Save as file") : QStringLiteral("Quick save")) &&
                shortcut.iconFactory &&
                shortcut.iconFactory() ==
                    (saveAsFile ? snow_shot::presentation::icons::custom::outlined::Save()
                                : snow_shot::presentation::icons::custom::outlined::QuickSave()),
            "save shortcuts reuse the screenshot save labels and icons");
    }
    require(translationItem != nullptr && translationItem->title.source != nullptr &&
                QString::fromLatin1(translationItem->title.source) ==
                    QStringLiteral("Text translation") &&
                translationShortcut != nullptr && translationShortcut->iconFactory &&
                translationShortcut->iconFactory() == adqt::icons::antd::outlined::Translation() &&
                screenshotSection != nullptr && screenshotSection->items.size() >= 5 &&
                screenshotSection->items.at(3).id == QStringLiteral("quick.screenshot-ocr") &&
                screenshotSection->items.at(4).id == QStringLiteral("quick.screenshot-ocr-copy") &&
                screenshotSection->items.at(5).id == QStringLiteral("quick.screenshot-translation"),
            "Copy after text recognition must follow Text recognition, then Text translation");

    const auto* recordingSection =
        catalog.section(QStringLiteral("global-hotkeys"), QStringLiteral("screen-recording"));
    require(recordingSection != nullptr && recordingSection->title.source != nullptr &&
                QString::fromLatin1(recordingSection->title.source) ==
                    QStringLiteral("Screen recording") &&
                recordingSection->items.size() == 3,
            "Screen recording must expose exactly its three quick actions");

    const auto* screenRecord =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screen-recording"),
                      QStringLiteral("quick.screen-record")});
    const auto* screenRecordCopy =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screen-recording"),
                      QStringLiteral("quick.screen-record-copy")});
    const auto* openRecordingFolder =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screen-recording"),
                      QStringLiteral("quick.open-screen-recording-folder")});
    const auto* openHistory =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("screenshot"),
                      QStringLiteral("quick.open-capture-history")});
    require(openHistory != nullptr && openHistory == &screenshotSection->items.constLast(),
            "Screenshot history must be the last Screenshot quick action");
    const auto* pinClipboard =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("quick.pin-clipboard-content")});
    const auto* pinSelectedFiles =
        catalog.item({QStringLiteral("global-hotkeys"), QStringLiteral("pin-to-screen"),
                      QStringLiteral("quick.pin-selected-files")});
    const auto* otherShortcuts =
        catalog.section(QStringLiteral("global-hotkeys"), QStringLiteral("other"));
    require(otherShortcuts != nullptr &&
                otherShortcuts->items.size() == 10 + WINDOW_TOPMOST_ACTION_COUNT &&
                otherShortcuts->items.at(0).id == QStringLiteral("quick.radial-menu") &&
                otherShortcuts->items.at(1).id == QStringLiteral("quick.global-canvas") &&
                otherShortcuts->items.at(2).id == QStringLiteral("quick.stitch-selected-images") &&
                otherShortcuts->items.at(3).id == QStringLiteral("quick.split-selected-images") &&
                otherShortcuts->items.at(4).id == QStringLiteral("quick.edit-selected-images") &&
                otherShortcuts->items.at(5).id ==
                    QStringLiteral("quick.compress-selected-images") &&
                otherShortcuts->items.at(6).id == QStringLiteral("quick.translate-selected-text") &&
                otherShortcuts->items.at(7 + WINDOW_TOPMOST_ACTION_COUNT).id ==
                    QStringLiteral("quick.toggle-global-hotkeys") &&
                otherShortcuts->items.at(8 + WINDOW_TOPMOST_ACTION_COUNT).id ==
                    QStringLiteral("quick.toggle-global-mouse") &&
                otherShortcuts->items.at(9 + WINDOW_TOPMOST_ACTION_COUNT).id ==
                    QStringLiteral("quick.toggle-disable-on-focused-fullscreen-window"),
            "Other quick actions preserve their order after moving Screenshot history");
#ifdef Q_OS_WIN
    const auto* windowTopmost = catalog.itemForShortcut(Action::ToggleWindowUnderCursorAlwaysOnTop);
    require(windowTopmost && otherShortcuts->items.at(7).id == windowTopmost->id &&
                windowTopmost->title.translated() ==
                    QStringLiteral("Toggle always on top for the window under the cursor") &&
                trayOptionIds.at(29) == windowTopmost->id &&
                !trayMenuSchema->defaultValue.toArray().contains(windowTopmost->id),
            "window-under-cursor topmost follows translation and starts hidden in the tray");
    const settings::SettingsSearchIndex topmostSearch(settings::builtInSettingsRegistry());
    const auto topmostResults = topmostSearch.search(QStringLiteral("Window Under the Cursor"));
    require(std::any_of(
                topmostResults.cbegin(), topmostResults.cend(),
                [&](const auto& result) { return result.location.itemId == windowTopmost->id; }),
            "the window-under-cursor topmost action is searchable");
#else
    require(!catalog.itemForShortcut(Action::ToggleWindowUnderCursorAlwaysOnTop) &&
                !storage::ConfigurationSchema::contains(
                    QStringLiteral("global_shortcuts/toggle_window_under_cursor_always_on_top")) &&
                !trayOptionIds.contains(
                    QStringLiteral("quick.toggle-window-under-cursor-always-on-top")),
            "other platforms omit the window-under-cursor topmost setting and tray option");
#endif
    const auto* pinSection =
        catalog.section(QStringLiteral("global-hotkeys"), QStringLiteral("pin-to-screen"));
    require(
        pinSection != nullptr && pinSection->title.source != nullptr &&
            QString::fromLatin1(pinSection->title.source) == QStringLiteral("Pin to screen") &&
            pinSection->reset == settings::SettingsSectionReset::GlobalPinToScreenShortcuts &&
            pinSection->items.size() == 6 &&
            pinSection->items.at(0).id == QStringLiteral("quick.pin-clipboard-content") &&
            pinSection->items.at(1).id == QStringLiteral("quick.pin-selected-files") &&
            pinSection->items.at(2).id == QStringLiteral("quick.restore-last-closed-windows") &&
            pinSection->items.at(3).id == QStringLiteral("quick.hide-show-all-windows") &&
            pinSection->items.at(4).id == QStringLiteral("quick.switch-window-group") &&
            pinSection->items.at(5).id == QStringLiteral("quick.open-pin-to-screen-management") &&
            pinSection->items.at(2).title.translated() ==
                QStringLiteral("Restore last closed window") &&
            pinSection->items.at(3).title.translated() == QStringLiteral("Hide/show all windows") &&
            storage::ConfigurationSchema::defaultValue(
                QStringLiteral("global_shortcuts/hide_show_all_windows"))
                .toArray()
                .isEmpty(),
        "Pin to screen quick actions must form their own resettable category");
    const auto shortcutPayload = [](const settings::SettingsItemDefinition* item) {
        return item != nullptr
                   ? std::get_if<settings::SettingsShortcutActionDefinition>(&item->payload)
                   : nullptr;
    };
    const auto* screenRecordShortcut = shortcutPayload(screenRecord);
    const auto* screenRecordCopyShortcut = shortcutPayload(screenRecordCopy);
    const auto* openRecordingFolderShortcut = shortcutPayload(openRecordingFolder);
    const auto* openHistoryShortcut = shortcutPayload(openHistory);
    const auto* pinClipboardShortcut = shortcutPayload(pinClipboard);
    const auto* pinSelectedFilesShortcut = shortcutPayload(pinSelectedFiles);
    require(screenRecord != nullptr && screenRecord->title.source != nullptr &&
                QString::fromLatin1(screenRecord->title.source) ==
                    QStringLiteral("Screen recording") &&
                screenRecordShortcut != nullptr && screenRecordShortcut->iconFactory &&
                screenRecordShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::RecordScreen(),
            "Screen recording must use the screenshot toolbar recording icon");
    require(screenRecordCopy != nullptr && screenRecordCopy->title.source != nullptr &&
                QString::fromLatin1(screenRecordCopy->title.source) ==
                    QStringLiteral("Record/copy video") &&
                screenRecordCopyShortcut != nullptr && screenRecordCopyShortcut->iconFactory &&
                screenRecordCopyShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::ScreenshotCopy(),
            "recording toggle must use the exact screenshot-copy icon");
    require(openRecordingFolder != nullptr && openRecordingFolder->title.source != nullptr &&
                QString::fromLatin1(openRecordingFolder->title.source) ==
                    QStringLiteral("Screen recording folder") &&
                openRecordingFolderShortcut != nullptr &&
                openRecordingFolderShortcut->iconFactory &&
                openRecordingFolderShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::RecordingFolder(),
            "Screen recording folder must use the recording toolbar folder icon");
    require(openHistory != nullptr && openHistory->title.source != nullptr &&
                QString::fromLatin1(openHistory->title.source) ==
                    QStringLiteral("Screenshot history") &&
                openHistoryShortcut != nullptr && openHistoryShortcut->iconFactory &&
                openHistoryShortcut->iconFactory() == adqt::icons::antd::outlined::History(),
            "Screenshot history must use the History outlined icon");
    require(pinClipboard != nullptr && pinClipboard->title.source != nullptr &&
                QString::fromLatin1(pinClipboard->title.source) ==
                    QStringLiteral("Pin clipboard content to screen") &&
                pinClipboardShortcut != nullptr && pinClipboardShortcut->iconFactory &&
                pinClipboardShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::PinClipboard(),
            "clipboard pinning must use the pin-clipboard outlined icon");
    require(pinSelectedFiles != nullptr && pinSelectedFiles->title.source != nullptr &&
                QString::fromLatin1(pinSelectedFiles->title.source) ==
                    QStringLiteral("Pin selected files to screen") &&
                pinSelectedFilesShortcut != nullptr && pinSelectedFilesShortcut->iconFactory &&
                pinSelectedFilesShortcut->iconFactory() ==
                    snow_shot::presentation::icons::custom::outlined::Select(),
            "selected-file pinning must use the select outlined icon");
}

void compactTrayManifestMatchesRegistryCatalog() {
    const settings::TrayCommandManifest compact = settings::builtInTrayCommandManifest();
    const auto& catalog = settings::builtInSettingsRegistry().catalog();
    const auto projectedGroups = catalog.trayMenuGroups();

    const auto* trayMenuSchema =
        storage::ConfigurationSchema::entry(QStringLiteral("tray/menu_options"));
    require(trayMenuSchema != nullptr, "the tray menu schema must exist");
    QStringList defaultOptionIds;
    QSet<QString> defaultOptionSet;
    for (const QJsonValue& value : trayMenuSchema->defaultValue.toArray()) {
        defaultOptionIds.push_back(value.toString());
        defaultOptionSet.insert(value.toString());
    }
    QStringList orderedManifestDefaults;
    for (const auto& group : compact.groups) {
        for (const auto& option : group.options) {
            if (defaultOptionSet.contains(option.id)) {
                orderedManifestDefaults.push_back(option.id);
            }
        }
    }
    require(defaultOptionIds == orderedManifestDefaults,
            "tray defaults must follow the canonical manifest order");

    require(compact.groups.size() == projectedGroups.size(),
            "the compact tray manifest must preserve catalog group count");
    for (int groupIndex = 0; groupIndex < compact.groups.size(); ++groupIndex) {
        const auto& compactGroup = compact.groups.at(groupIndex);
        const auto& projectedGroup = projectedGroups.at(groupIndex);
        require(compactGroup.id == projectedGroup.id &&
                    compactGroup.options.size() == projectedGroup.options.size(),
                "the compact tray manifest must preserve group and option ordering");
        for (int optionIndex = 0; optionIndex < compactGroup.options.size(); ++optionIndex) {
            const auto& compactOption = compactGroup.options.at(optionIndex);
            const auto& projectedOption = projectedGroup.options.at(optionIndex);
            const bool optionMatches =
                compactOption.id == projectedOption.id &&
                compactOption.kind == projectedOption.kind &&
                compactOption.shortcutAction == projectedOption.shortcutAction &&
                compactOption.checkable == projectedOption.checkable &&
                QString::fromLatin1(compactOption.label.context) ==
                    QString::fromLatin1(projectedOption.label.context) &&
                QString::fromLatin1(compactOption.label.source) ==
                    QString::fromLatin1(projectedOption.label.source) &&
                compactOption.label.translated() == projectedOption.label.translated() &&
                compactOption.iconFactory && projectedOption.iconFactory &&
                compactOption.iconFactory() == projectedOption.iconFactory();
            require(optionMatches,
                    "the compact tray manifest must preserve option behavior and presentation");
        }
    }

    for (const presentation::GlobalShortcutAction action :
         {presentation::GlobalShortcutAction::Screenshot,
          presentation::GlobalShortcutAction::ScreenshotDelay,
          presentation::GlobalShortcutAction::ScreenshotPinToScreen,
          presentation::GlobalShortcutAction::ScreenshotOcr,
          presentation::GlobalShortcutAction::ScreenshotTranslation,
          presentation::GlobalShortcutAction::ScreenshotScrolling,
          presentation::GlobalShortcutAction::ScreenshotCopy,
          presentation::GlobalShortcutAction::ScreenshotFullScreen,
          presentation::GlobalShortcutAction::ScreenshotFocusedWindow,
          presentation::GlobalShortcutAction::ScreenshotRepeatLastCapture,
          presentation::GlobalShortcutAction::ScreenRecord,
          presentation::GlobalShortcutAction::ScreenRecordCopy,
          presentation::GlobalShortcutAction::OpenScreenRecordingFolder,
          presentation::GlobalShortcutAction::OpenCaptureHistory,
          presentation::GlobalShortcutAction::PinClipboardContent,
          presentation::GlobalShortcutAction::PinSelectedFiles,
          presentation::GlobalShortcutAction::TranslateSelectedText,
#ifdef Q_OS_WIN
          presentation::GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop,
#endif
          presentation::GlobalShortcutAction::ToggleGlobalShortcuts}) {
        require(compact.shortcutActionTitle(action, 0) == catalog.shortcutActionTitle(action, 0) &&
                    compact.shortcutActionTitle(action, 99) ==
                        catalog.shortcutActionTitle(action, 99),
                "compact tray titles must match catalog titles and clamp runtime values");
    }
}

void structuredFallbackIsDeterministic() {
    const settings::SettingsCatalog& catalog = settings::builtInSettingsRegistry().catalog();
    require(catalog.resolveLocation({QStringLiteral("general-appearance"), {}, {}}) ==
                settings::SettingsLocation{
                    QStringLiteral("general-appearance"), QStringLiteral("general"), {}},
            "page locations must reveal their first section");
    require(catalog.resolveLocation({QStringLiteral("files-history"), QStringLiteral("missing"),
                                     QStringLiteral("missing")}) ==
                settings::SettingsLocation{
                    QStringLiteral("files-history"), QStringLiteral("screenshots"), {}},
            "invalid section and item locations must fall back within their page");
    require(catalog.resolveLocation({QStringLiteral("files-history"), QStringLiteral("history"),
                                     QStringLiteral("missing")}) ==
                settings::SettingsLocation{
                    QStringLiteral("files-history"), QStringLiteral("history"), {}},
            "invalid item locations must retain their valid section");
    require(catalog.resolveLocation({QStringLiteral("missing"), {}, {}}) ==
                catalog.defaultLocation(),
            "invalid page locations must use the configured default location");
    require(catalog.resolveLocation({QStringLiteral("screenshot-history"), {}, {}}) ==
                settings::SettingsLocation{QStringLiteral("screenshot-history"), {}, {}},
            "custom pages without generated sections must retain their route location");
}

void invalidCatalogReportsAllConformanceErrors() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    QVector<settings::SettingsNavigationNode> navigation = builtIn.navigation();

    const auto mutablePage = [&pages](const QString& id) -> settings::SettingsPageDefinition& {
        const auto found = std::find_if(pages.begin(), pages.end(),
                                        [&id](const auto& page) { return page.id == id; });
        require(found != pages.end(), "validation fixture page must exist");
        return *found;
    };
    auto& interfacePage = mutablePage(QStringLiteral("general-appearance"));
    auto& storagePage = mutablePage(QStringLiteral("files-history"));
    interfacePage.route = pages[0].route;
    interfacePage.sections[0].items[0].configurationKey = QStringLiteral("interface/language");
    interfacePage.sections[0].items[1].id = QStringLiteral("interface-theme");
    storagePage.sections[0].items[1].configurationKey = QStringLiteral("missing/key");
    const auto statusSection = std::find_if(
        storagePage.sections.begin(), storagePage.sections.end(),
        [](const auto& section) { return section.id == QStringLiteral("storage-status"); });
    require(statusSection != storagePage.sections.end(), "storage status fixture must exist");
    const auto statusItem =
        std::find_if(statusSection->items.begin(), statusSection->items.end(),
                     [](const auto& item) { return item.id == u"storage.status"; });
    require(statusItem != statusSection->items.end(), "storage status fixture item must exist");
    auto& custom = std::get<settings::SettingsCustomDefinition>(statusItem->payload);
    custom.renderer = static_cast<settings::SettingsCustomRenderer>(999);
    pages.push_back({QStringLiteral("empty-page"),
                     QStringLiteral("relative-route"),
                     text("Empty Page"),
                     text("Empty page description"),
                     {}});

    settings::SettingsNavigationGroupDefinition* group = nullptr;
    for (auto& node : navigation) {
        if (auto* candidate = std::get_if<settings::SettingsNavigationGroupDefinition>(&node);
            candidate != nullptr && candidate->id == QStringLiteral("nav.settings")) {
            group = candidate;
            break;
        }
    }
    require(group != nullptr, "built-in Settings navigation group must exist");
    group->pages[0].pageId = QStringLiteral("missing-page");

    const settings::SettingsCatalog invalid(
        std::move(pages), std::move(navigation),
        {QStringLiteral("missing-page"), QStringLiteral("missing-section"), {}});
    const QString errors = invalid.validationErrors().join(u'\n');
    require(errors.contains(QStringLiteral("duplicate route")),
            "catalog validation must report route uniqueness errors");
    require(errors.contains(QStringLiteral("generated object name")),
            "catalog validation must report generated object-name collisions");
    require(errors.contains(QStringLiteral("select binding is incompatible")),
            "catalog validation must report binding-to-schema incompatibility");
    require(errors.contains(QStringLiteral("unknown configuration key")),
            "catalog validation must report unknown persistence keys");
    require(errors.contains(QStringLiteral("custom item is incomplete")),
            "catalog validation must report unsupported custom renderers");
    require(errors.contains(QStringLiteral("page has no sections")) &&
                errors.contains(QStringLiteral("page route must be absolute")),
            "catalog validation must report invalid hierarchy metadata");
    require(errors.contains(QStringLiteral("navigation references unknown page")) &&
                errors.contains(QStringLiteral("page is absent from navigation")),
            "catalog validation must report unresolved navigation references");
    require(errors.contains(QStringLiteral("invalid default location")),
            "catalog validation must report an invalid default location");
}

void searchIndexIsGeneratedAndRanked() {
    settings::SettingsSearchIndex index(settings::builtInSettingsRegistry());
    const auto& registry = settings::builtInSettingsRegistry();
    qsizetype expectedNodes = registry.pages().size() + registry.fields().size();
    for (const auto& page : registry.pages()) {
        expectedNodes += page.sections.size();
    }
    require(index.entries().size() == expectedNodes &&
                index.search(QString()).size() == expectedNodes,
            "search must generate all visible catalog nodes in catalog order");
    const auto floating = index.search(QStringLiteral("Floating toolbar"));
    const auto hasFloatingSection = [&](const QString& page, const QString& section) {
        return std::any_of(floating.cbegin(), floating.cend(), [&](const auto& result) {
            return result.location.pageId == page && result.location.sectionId == section;
        });
    };
    require(hasFloatingSection(QStringLiteral("desktop-tools"), QStringLiteral("floating-toolbar")),
            "settings search finds the unified floating toolbar section");
    const auto pdfPaper = index.search(QStringLiteral("A4"));
    require(!pdfPaper.isEmpty() && pdfPaper.constFirst().location.itemId ==
                                       QStringLiteral("screenshot-output.pdf-page-size"),
            "PDF paper options must be discoverable through settings search");
    const auto selectedFiles = index.search(QStringLiteral("Pin selected files to screen"));
    require(!selectedFiles.isEmpty() &&
                selectedFiles.first().location.itemId == QStringLiteral("quick.pin-selected-files"),
            "selected-file pinning must be searchable by its action title");
    const auto stitch = index.search(QStringLiteral("Stitch selected images"));
    require(!stitch.isEmpty() &&
                stitch.first().location.itemId == QStringLiteral("quick.stitch-selected-images"),
            "selected-image stitching is searchable by its action title");
    const auto split = index.search(QStringLiteral("Split selected images"));
    require(!split.isEmpty() &&
                split.first().location.itemId == QStringLiteral("quick.split-selected-images"),
            "selected-image splitting is searchable by its action title");
    const auto edit = index.search(QStringLiteral("Edit selected images"));
    require(!edit.isEmpty() &&
                edit.first().location.itemId == QStringLiteral("quick.edit-selected-images"),
            "selected-image editing is searchable by its action title");
    const auto updates = index.search(QStringLiteral("Software updates"));
    require(!updates.isEmpty() &&
                updates.constFirst().location.itemId == QStringLiteral("updates.mode"),
            "update policy is directly discoverable through settings search");
    const auto nextLaunchUpdates = index.search(QStringLiteral("Auto-update on next launch"));
    require(!nextLaunchUpdates.isEmpty() &&
                nextLaunchUpdates.constFirst().location.itemId == QStringLiteral("updates.mode"),
            "next-launch updates must be searchable by their option label");
    const auto shortcutResult = [&](const QString& query, const QString& section,
                                    const QString& item) {
        const auto results = index.search(query);
        return std::any_of(results.cbegin(), results.cend(), [&](const auto& result) {
            return result.location ==
                   settings::SettingsLocation{QStringLiteral("shortcuts-mouse"), section, item};
        });
    };
    require(shortcutResult(QStringLiteral("General action shortcut"),
                           QStringLiteral("general-shortcuts"),
                           QStringLiteral("general-shortcut.print")) &&
                shortcutResult(QStringLiteral("Image recognition shortcut"),
                               QStringLiteral("image-recognition-shortcuts"),
                               QStringLiteral("image-recognition-shortcut.text_recognition")) &&
                shortcutResult(QStringLiteral("Annotation shortcut"),
                               QStringLiteral("annotation-shortcuts"),
                               QStringLiteral("annotation-shortcut.undo")) &&
                shortcutResult(QStringLiteral("Stop recording"),
                               QStringLiteral("screen-recording-shortcuts"),
                               QStringLiteral("screen-recording-shortcut.export")),
            "search resolves local action names and aliases to their current categories");
    const auto selectedText = index.search(QStringLiteral("Translate selected text"));
    require(!selectedText.isEmpty() &&
                selectedText.constFirst().location ==
                    settings::SettingsLocation{QStringLiteral("global-hotkeys"),
                                               QStringLiteral("other"),
                                               QStringLiteral("quick.translate-selected-text")},
            "search navigates directly to the selected text shortcut under Other");
    for (const QString& label : {QStringLiteral("Reset zoom"), QStringLiteral("Destroy")}) {
        const auto actions = index.search(label);
        require(std::any_of(actions.cbegin(), actions.cend(),
                            [](const auto& result) {
                                return result.location.pageId ==
                                           QStringLiteral("mouse-operations") &&
                                       result.location.sectionId == QStringLiteral("pin-to-screen");
                            }),
                "search finds the pinned mouse action by name");
    }
    const auto translation =
        index.search(QStringLiteral("Show translation on the original image by default"));
    require(!translation.isEmpty() && translation.constFirst().location.itemId ==
                                          QStringLiteral("translation.original-image"),
            "search should navigate directly to the original image translation toggle");
    const auto recognition = index.search(QStringLiteral("Export recognition result as image"));
    require(!recognition.isEmpty() &&
                recognition.constFirst().location.itemId ==
                    QStringLiteral("text-recognition.save-recognition-result-as-image"),
            "search should navigate directly to the recognition image saving toggle");
    const auto recognitionPreview = index.search(QStringLiteral("Show original image preview"));
    require(!recognitionPreview.isEmpty() &&
                recognitionPreview.constFirst().location ==
                    settings::SettingsLocation{
                        QStringLiteral("text-recognition-translation"),
                        QStringLiteral("text-recognition-settings"),
                        QStringLiteral("text-recognition.show-original-image-preview")},
            "search should navigate directly to the original image preview toggle");

    int pages = 0;
    int sections = 0;
    int items = 0;
    QSet<QString> ids;
    for (const auto& entry : index.entries()) {
        require(!entry.id.isEmpty() && insertUnique(&ids, entry.id),
                "generated search ids must be stable and unique");
        require(!entry.title.contains(QStringLiteral("%1")) &&
                    !entry.description.contains(QStringLiteral("%1")) &&
                    !entry.path.contains(QStringLiteral("%1")),
                "search display fields must never expose unresolved placeholders");
        switch (entry.kind) {
        case settings::SettingsSearchNodeKind::Page:
            ++pages;
            require(entry.path == QStringLiteral("Pages"),
                    "page search results must use the Pages path");
            break;
        case settings::SettingsSearchNodeKind::Section:
            ++sections;
            break;
        case settings::SettingsSearchNodeKind::Item:
            ++items;
            break;
        }
    }
    const auto expectedPages = registry.pages().size();
    qsizetype expectedSections = 0;
    for (const auto& page : registry.pages())
        expectedSections += page.sections.size();
    require(pages == expectedPages && sections == expectedSections &&
                items == expectedNodes - pages - sections,
            "search node counts must match catalog page, section, and item counts");

    const auto captureCursor = index.search(QStringLiteral("Show cursor"));
    require(!captureCursor.isEmpty() && captureCursor.constFirst().location.itemId ==
                                            QStringLiteral("screenshot.capture-cursor"),
            "search must find the cursor capture setting");

    const auto theme = index.search(QStringLiteral("theme"));
    require(!theme.isEmpty() && theme.constFirst().id == QStringLiteral("item:interface.theme"),
            "exact item titles must rank ahead of descriptions and paths");
    const auto preferences = index.search(QStringLiteral("preferences"));
    require(std::none_of(preferences.cbegin(), preferences.cend(),
                         [&](const auto& result) {
                             const auto* item = registry.catalog().item(result.location);
                             const auto* shortcut =
                                 item != nullptr
                                     ? std::get_if<settings::SettingsShortcutActionDefinition>(
                                           &item->payload)
                                     : nullptr;
                             return shortcut != nullptr &&
                                    shortcut->shortcutAction ==
                                        presentation::GlobalShortcutAction::OpenSettings;
                         }),
            "removed global shortcuts must not remain in search");
    const auto option = index.search(QStringLiteral("dark"));
    require(std::any_of(option.cbegin(), option.cend(),
                        [](const auto& result) {
                            return result.location.itemId == QStringLiteral("interface.theme");
                        }),
            "select option labels must be indexed");
    const auto windowElementApi = index.search(QStringLiteral("UIA"));
#ifdef Q_OS_MACOS
    require(windowElementApi.isEmpty(), "macOS search must omit Windows-only backend choices");
#else
    require(!windowElementApi.isEmpty() && windowElementApi.constFirst().location.itemId ==
                                               QStringLiteral("screenshot.window-element-api"),
            "window element API options must find the system Screenshot setting");
#endif
    const auto ocrModel = index.search(QStringLiteral("Ultra Small V6 OCR model"));
    require(!ocrModel.isEmpty() && ocrModel.constFirst().location.itemId ==
                                       QStringLiteral("text-recognition.model-type"),
            "OCR model labels and aliases must find the Model Type setting");
    for (const auto& query : {QStringLiteral("Text detection processing"),
                              QStringLiteral("Accuracy first"), QStringLiteral("Speed first")}) {
        const auto processing = index.search(query);
        require(!processing.isEmpty() &&
                    processing.constFirst().location.itemId ==
                        QStringLiteral("text-recognition.text-detection-processing"),
                "OCR processing title and option labels must find its setting");
    }
    const auto multipleTokens = index.search(QStringLiteral("storage error"));
    require(!multipleTokens.isEmpty() &&
                multipleTokens.constFirst().location.itemId == QStringLiteral("storage.status"),
            "every query token must match an indexed field");
    require(index.search(QStringLiteral("storage nonexistent-token")).isEmpty(),
            "a query must be rejected when any token does not match");
    const auto drawingToolbar = index.search(QStringLiteral("stack annotation tools"));
    require(!drawingToolbar.isEmpty() &&
                drawingToolbar.constFirst().location.itemId ==
                    QStringLiteral("interface.toolbar.drawing-toolbar-editor"),
            "drawing toolbar position and stack terminology must be indexed");
    const auto pinnedToolbar = index.search(QStringLiteral("custom pinned toolbar"));
    require(!pinnedToolbar.isEmpty() &&
                pinnedToolbar.constFirst().location.itemId ==
                    QStringLiteral("interface.pin-to-screen.pinned-toolbar-editor"),
            "pinned toolbar customization must be indexed");
    const auto screenshotToolbar = index.search(QStringLiteral("custom screenshot toolbar"));
    require(!screenshotToolbar.isEmpty() &&
                screenshotToolbar.constFirst().location.sectionId ==
                    QStringLiteral("screenshot-action-toolbar") &&
                screenshotToolbar.constFirst().location.itemId ==
                    QStringLiteral("interface.screenshot.screenshot-toolbar-editor"),
            "screenshot toolbar customization terminology must be indexed");
    const auto recordingToolbar = index.search(QStringLiteral("custom recording toolbar"));
    require(!recordingToolbar.isEmpty() &&
                recordingToolbar.constFirst().location.pageId ==
                    QStringLiteral("screen-recording") &&
                recordingToolbar.constFirst().location.sectionId ==
                    QStringLiteral("screen-recording-action-toolbar") &&
                recordingToolbar.constFirst().location.itemId ==
                    QStringLiteral("interface.screen-recording.recording-toolbar-editor"),
            "recording toolbar customization must find its dedicated category");
    for (const auto& query :
         {QStringLiteral("auto-hide toolbar"), QStringLiteral("hover edge control")}) {
        const auto autoHide = index.search(query);
        require(!autoHide.isEmpty() &&
                    autoHide.constFirst().location.pageId == QStringLiteral("screen-recording") &&
                    autoHide.constFirst().location.sectionId ==
                        QStringLiteral("screen-recording-interaction") &&
                    autoHide.constFirst().location.itemId ==
                        QStringLiteral("screen-recording.auto-hide-toolbar"),
                "toolbar auto-hide and hover-reveal guidance must be searchable");
    }

    const settings::SettingsSearchIndex delayedIndex(settings::builtInSettingsRegistry(), {7});
    const auto delayedScreenshot = delayedIndex.search(QStringLiteral("run after 7 seconds"));
    require(!delayedScreenshot.isEmpty() &&
                delayedScreenshot.constFirst().id ==
                    QStringLiteral("item:quick.screenshot-delay") &&
                delayedScreenshot.constFirst().title == QStringLiteral("Run after 7 seconds") &&
                !delayedScreenshot.constFirst().title.contains(QStringLiteral("%1")),
            "search must resolve runtime placeholders before indexing and displaying item titles");
}

void searchIndexRebuildsLocalizedFields() {
    CatalogTranslator translator;
    require(QCoreApplication::installTranslator(&translator), "test translator must install");
    const settings::SettingsSearchIndex index(settings::builtInSettingsRegistry());
    const auto localizedModel = index.search(QStringLiteral("Localized Small V6"));
    require(!localizedModel.isEmpty() && localizedModel.constFirst().location.itemId ==
                                             QStringLiteral("text-recognition.model-type"),
            "language changes must refresh versioned OCR model options in search");
    require(!index.search(QStringLiteral("localized theme")).isEmpty() &&
                index.search(QStringLiteral("localized theme")).constFirst().id ==
                    QStringLiteral("item:interface.theme"),
            "search rebuilds must replace localized titles");
    require(!index.search(QStringLiteral("night mode")).isEmpty() &&
                index.search(QStringLiteral("night mode")).constFirst().id ==
                    QStringLiteral("item:interface.theme"),
            "search rebuilds must replace localized select-option labels");
    const auto appearanceResults = index.search(QStringLiteral("visual style"));
    require(!appearanceResults.isEmpty() &&
                appearanceResults.constFirst().id == QStringLiteral("page:general-appearance") &&
                std::any_of(appearanceResults.cbegin(), appearanceResults.cend(),
                            [](const auto& result) {
                                return result.id == QStringLiteral("item:interface.theme");
                            }),
            "localized page titles rank first while localized item aliases remain searchable");
    const auto zoom = index.search(QStringLiteral("Localized Zoom Reset"));
    require(std::any_of(zoom.cbegin(), zoom.cend(),
                        [](const auto& item) {
                            return item.location.itemId ==
                                   QStringLiteral("mouse.pinned.reset_zoom");
                        }),
            "language changes refresh mouse action names in search");
    for (const QString& query : {QStringLiteral("Localized Automatic Selection"),
                                 QStringLiteral("Localized Child Target")}) {
        const auto results = index.search(query);
        require(!results.isEmpty() &&
                    results.first().location.itemId == QStringLiteral("screenshot.smart-selection"),
                "language changes must refresh smart-selection titles and options");
    }
    const auto cancellation = index.search(QStringLiteral("Localized Capture Cancellation"));
    require(std::any_of(cancellation.begin(), cancellation.end(),
                        [](const auto& result) {
                            return result.location.itemId ==
                                   QStringLiteral("mouse.screenshot.cancel");
                        }),
            "screenshot cancellation is searchable in the new category");
    QCoreApplication::removeTranslator(&translator);
    const settings::SettingsSearchIndex restored(settings::builtInSettingsRegistry());
    require(restored.search(QStringLiteral("localized theme")).isEmpty(),
            "removing a translator must remove stale normalized search fields");
}

void addingCatalogNodesAutomaticallyExpandsSearch() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    settings::SettingsSelectDefinition select;
    select.options = {
        {QStringLiteral("system"), text("Follow system")},
        {QStringLiteral("light"), text("Light")},
        {QStringLiteral("dark"), text("Dark")},
    };
    pages.push_back({
        QStringLiteral("extra-page"),
        QStringLiteral("/extra"),
        text("Extra Page"),
        text("Extra page description"),
        {{QStringLiteral("extra-section"),
          text("Extra Section"),
          text("Extra section description"),
          settings::SettingsSectionReset::None,
          {{QStringLiteral("extra.item"),
            text("Extra Item"),
            text("Extra item description"),
            {},
            QStringLiteral("interface/theme_mode"),
            select}}}},
    });
    QVector<settings::SettingsNavigationNode> navigation = builtIn.navigation();
    navigation.push_back(settings::SettingsNavigationPageDefinition{
        QStringLiteral("nav.extra-page"),
        QStringLiteral("extra-page"),
        // This search fixture also links against the production icon subset.
        []() { return adqt::icons::antd::outlined::Setting(); },
    });
    const settings::SettingsCatalog expanded(std::move(pages), std::move(navigation),
                                             builtIn.defaultLocation());
    require(expanded.validationErrors().isEmpty(),
            "a normal additional catalog page must validate without consumer changes");
    const auto registry =
        settings::SettingsRegistry::fromCatalog(expanded, QStringLiteral("search-substring"));
    settings::SettingsSearchIndex index(registry);
    settings::SettingsSearchIndex builtInIndex(settings::builtInSettingsRegistry());
    require(index.entries().size() == builtInIndex.entries().size() + 3,
            "adding one page, section, and item must automatically add three search entries");
    require(index.search(QStringLiteral("extra item")).constFirst().location ==
                settings::SettingsLocation{QStringLiteral("extra-page"),
                                           QStringLiteral("extra-section"),
                                           QStringLiteral("extra.item")},
            "new catalog items must be searchable without consumer changes");
}

void searchIndexPreservesInteriorSubstringMatches() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    settings::SettingsTextDefinition textDefinition;
    textDefinition.binding = settings::SettingsTextBinding::ScreenshotManualFilenameFormat;
    pages.push_back({QStringLiteral("substring-page"),
                     QStringLiteral("/substring"),
                     text("Substring Page"),
                     text("Substring search fixture"),
                     {{QStringLiteral("substring-section"),
                       text("Substring"),
                       text("Substring"),
                       settings::SettingsSectionReset::None,
                       {{QStringLiteral("substring.item"),
                         text("Restore format"),
                         text("A value containing the search token in the middle"),
                         {},
                         QStringLiteral("screenshot/manual_save_filename_format"),
                         textDefinition}}}}});
    QVector<settings::SettingsNavigationNode> navigation = builtIn.navigation();
    navigation.push_back(settings::SettingsNavigationPageDefinition{
        QStringLiteral("nav.substring-page"), QStringLiteral("substring-page"),
        []() { return adqt::icons::antd::outlined::Search(); }});
    const settings::SettingsCatalog expanded(std::move(pages), std::move(navigation),
                                             builtIn.defaultLocation());
    require(expanded.validationErrors().isEmpty(),
            "substring search fixture must satisfy catalog validation");
    const auto registry =
        settings::SettingsRegistry::fromCatalog(expanded, QStringLiteral("search-extra"));
    settings::SettingsSearchIndex index(registry);
    const auto result = index.search(QStringLiteral("store"));
    require(std::any_of(result.cbegin(), result.cend(),
                        [](const auto& entry) {
                            return entry.location.itemId == QStringLiteral("substring.item");
                        }),
            "indexed search must retain interior substring matches that are not prefixes");
    const auto punctuationResult = index.search(QStringLiteral("idd"));
    const bool descriptionMatch =
        std::any_of(punctuationResult.cbegin(), punctuationResult.cend(), [](const auto& entry) {
            return entry.location.itemId == QStringLiteral("substring.item");
        });
    require(descriptionMatch,
            "indexed search must retain matches found in descriptions alongside other fields");
}

void sectionIdsMayRepeatAcrossPages() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    const auto mousePage = std::find_if(pages.begin(), pages.end(), [](const auto& page) {
        return page.id == QStringLiteral("global-mouse");
    });
    require(mousePage != pages.end() && !mousePage->sections.isEmpty(),
            "global mouse fixture must contain a section");
    mousePage->sections[0].id = pages[0].sections[0].id;
    const settings::SettingsCatalog expanded(std::move(pages), builtIn.navigation(),
                                             builtIn.defaultLocation());
    require(
        !expanded.validationErrors().join(u'\n').contains(QStringLiteral("duplicate section id")),
        "section IDs must be scoped to their containing page");
}

void catalogRejectsReservedIndexDelimiters() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    pages[0].id = QStringLiteral("invalid\x1fpage");
    const settings::SettingsCatalog invalid(std::move(pages), builtIn.navigation(),
                                            builtIn.defaultLocation());
    require(invalid.validationErrors().join(u'\n').contains(
                QStringLiteral("reserved settings index delimiter")),
            "catalog validation must reject IDs that corrupt indexed hierarchy keys");
}

bool descriptorBelongsTo(const settings::SettingsRegistry& registry,
                         const settings::SettingsFieldDescriptor& descriptor) {
    const auto* item =
        registry.catalog().item({descriptor.pageId, descriptor.sectionId, descriptor.id});
    return item != nullptr && descriptor.definition == item;
}

void registryCompilesOwnedIndexesAndProviderPlans() {
    const settings::SettingsRegistry registry = settings::builtInSettingsRegistry();
    require(registry.isValid(), "the built-in settings registry must validate");
    require(registry.providerIds() == QStringList{QStringLiteral("built-in")},
            "the built-in registry must retain its provider ownership");
    require(registry.providerIdForPage(QStringLiteral("global-hotkeys")) ==
                QStringLiteral("built-in"),
            "page plans must expose their contributing provider");
    require(registry.providerIdForPage(QStringLiteral("missing-page")).isEmpty(),
            "unknown page plans must not report a provider");
    qsizetype catalogFieldCount = 0;
    for (const settings::SettingsPageDefinition& page : registry.catalog().pages()) {
        for (const settings::SettingsSectionDefinition& section : page.sections) {
            catalogFieldCount += section.items.size();
        }
    }
    require(registry.fields().size() == catalogFieldCount,
            "the registry must compile one descriptor for every catalog item");

    for (const settings::SettingsFieldDescriptor& descriptor : registry.fields()) {
        require(descriptorBelongsTo(registry, descriptor),
                "field descriptors must point into their owning catalog");
        if (!descriptor.configurationKey.isEmpty()) {
            require(descriptor.defaultValue ==
                        storage::ConfigurationSchema::defaultValue(descriptor.configurationKey),
                    "descriptor defaults must come from ConfigurationSchema");
            require(registry.fieldForConfigurationKey(descriptor.configurationKey) != nullptr,
                    "every persistence key must be indexed");
        }
        const auto* plan = registry.pagePlan(descriptor.pageId);
        require(plan != nullptr && plan->providerId == descriptor.providerId &&
                    plan->fieldIndexes.contains(&descriptor - registry.fields().constData()),
                "page plans must own each descriptor index");

        switch (descriptor.kind) {
        case settings::SettingsFieldKind::Select:
            require(registry.fieldForSelect(
                        std::get<settings::SettingsSelectDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "select bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Switch:
            require(registry.fieldForSwitch(
                        std::get<settings::SettingsSwitchDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "switch bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Integer:
            require(registry.fieldForInteger(std::get<settings::SettingsIntegerDefinition>(
                                                 descriptor.definition->payload)
                                                 .binding) == &descriptor,
                    "integer bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::MultiSelect:
            require(registry.fieldForMultiSelect(std::get<settings::SettingsMultiSelectDefinition>(
                                                     descriptor.definition->payload)
                                                     .binding) == &descriptor,
                    "multi-select bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Slider:
            require(registry.fieldForSlider(
                        std::get<settings::SettingsSliderDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "slider bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Color:
            require(registry.fieldForColor(
                        std::get<settings::SettingsColorDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "color bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::ColorPalette:
            require(
                registry.fieldForColorPalette(std::get<settings::SettingsColorPaletteDefinition>(
                                                  descriptor.definition->payload)
                                                  .binding) == &descriptor,
                "color palette bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::NumericPresets:
            require(registry.fieldForNumericPresets(
                        std::get<settings::SettingsNumericPresetsDefinition>(
                            descriptor.definition->payload)
                            .binding) == &descriptor,
                    "numeric presets resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Radio:
            require(registry.fieldForRadio(
                        std::get<settings::SettingsRadioDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "radio bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::FilePath:
            require(registry.fieldForFilePath(std::get<settings::SettingsFilePathDefinition>(
                                                  descriptor.definition->payload)
                                                  .binding) == &descriptor,
                    "file path bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::DirectoryPath:
            require(
                registry.fieldForDirectoryPath(std::get<settings::SettingsDirectoryPathDefinition>(
                                                   descriptor.definition->payload)
                                                   .binding) == &descriptor,
                "directory path bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Text:
            require(registry.fieldForText(
                        std::get<settings::SettingsTextDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "text bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::ShortcutAction: {
            const auto& payload = std::get<settings::SettingsShortcutActionDefinition>(
                descriptor.definition->payload);
            require(registry.fieldForShortcut(payload.shortcutAction) == &descriptor,
                    "global shortcut bindings must resolve through the registry index");
            break;
        }
        case settings::SettingsFieldKind::LocalShortcut: {
            const auto& payload =
                std::get<settings::SettingsLocalShortcutDefinition>(descriptor.definition->payload);
            require(registry.fieldForLocalShortcut(payload.category, payload.shortcutId) ==
                            &descriptor &&
                        registry.fieldForConfigurationKey(descriptor.configurationKey) ==
                            &descriptor,
                    "local shortcut and configuration lookups must resolve to the same field");
            break;
        }
        case settings::SettingsFieldKind::MouseOperation:
            require(registry.fieldForConfigurationKey(descriptor.configurationKey) == &descriptor,
                    "mouse operation bindings must resolve through their configuration key");
            break;
        case settings::SettingsFieldKind::GlobalMouseAction: {
            const auto& payload = std::get<settings::SettingsGlobalMouseActionDefinition>(
                descriptor.definition->payload);
            require(registry.fieldForGlobalMouseAction(payload.action) == &descriptor,
                    "global mouse bindings must resolve through the registry index");
            break;
        }
        case settings::SettingsFieldKind::Action:
            require(registry.fieldForAction(
                        std::get<settings::SettingsActionDefinition>(descriptor.definition->payload)
                            .binding) == &descriptor,
                    "action bindings must resolve through the registry index");
            break;
        case settings::SettingsFieldKind::Custom:
            require(registry.fieldForCustom(
                        std::get<settings::SettingsCustomDefinition>(descriptor.definition->payload)
                            .renderer) == &descriptor,
                    "custom renderers must resolve through the registry index");
            break;
        }
    }

    for (const settings::SettingsPersistenceSpec& spec : registry.persistence()) {
        const auto* descriptor = registry.field(spec.fieldId);
        require(descriptor != nullptr && descriptor->configurationKey == spec.key &&
                    descriptor->defaultValue == spec.defaultValue,
                "persistence specs must retain their descriptor and schema default");
    }
    for (const settings::SettingsSectionReset reset : {
             settings::SettingsSectionReset::ScreenshotShortcuts,
             settings::SettingsSectionReset::GlobalMouseScreenshot,
             settings::SettingsSectionReset::GlobalMouseScreenRecording,
             settings::SettingsSectionReset::GlobalMouseOther,
             settings::SettingsSectionReset::GeneralSettings,
             settings::SettingsSectionReset::HistoryPolicy,
             settings::SettingsSectionReset::Tray,
         }) {
        for (const int index : registry.fieldsForReset(reset)) {
            require(index >= 0 && index < registry.fields().size() &&
                        registry.fields().at(index).reset == reset,
                    "reset indexes must contain only fields from their reset group");
        }
    }

    for (const settings::SettingsPagePlan& plan : registry.pagePlans()) {
        const auto* page = registry.catalog().page(plan.id);
        require(page != nullptr && plan.pageIndex >= 0 &&
                    plan.pageIndex < registry.catalog().pages().size() &&
                    &registry.catalog().pages().at(plan.pageIndex) == page &&
                    plan.sectionPlans.size() == page->sections.size(),
                "page plans must retain one ordered section plan per catalog section");
        for (int sectionPlanIndex = 0; sectionPlanIndex < plan.sectionPlans.size();
             ++sectionPlanIndex) {
            const settings::SettingsSectionPlan& sectionPlan =
                plan.sectionPlans.at(sectionPlanIndex);
            require(sectionPlan.sectionIndex >= 0 &&
                        sectionPlan.sectionIndex < page->sections.size(),
                    "section plans must contain valid catalog section indexes");
            const auto& section = page->sections.at(sectionPlan.sectionIndex);
            require(sectionPlan.sectionIndex == sectionPlanIndex && sectionPlan.id == section.id &&
                        sectionPlan.reset == section.reset &&
                        sectionPlan.itemLayout == section.itemLayout &&
                        sectionPlan.fieldIndexes.size() == section.items.size(),
                    "section plans must preserve catalog order and section metadata");
            for (int itemIndex = 0; itemIndex < sectionPlan.fieldIndexes.size(); ++itemIndex) {
                const int fieldIndex = sectionPlan.fieldIndexes.at(itemIndex);
                require(fieldIndex >= 0 && fieldIndex < registry.fields().size() &&
                            registry.fields().at(fieldIndex).pageId == plan.id &&
                            registry.fields().at(fieldIndex).sectionId == section.id &&
                            registry.fields().at(fieldIndex).definition ==
                                &section.items.at(itemIndex),
                        "section plans must point to their owning compiled descriptors");
            }
        }
    }
}

void registryCopiesAndMovesRebaseDescriptorPointers() {
    const settings::SettingsRegistry original = settings::builtInSettingsRegistry();
    settings::SettingsRegistry copied = original;
    settings::SettingsRegistry moved = std::move(copied);
    settings::SettingsRegistry assigned;
    assigned = original;
    settings::SettingsRegistry moveAssigned;
    moveAssigned = std::move(assigned);

    const QVector<const settings::SettingsRegistry*> registries{&original, &moved, &moveAssigned};
    for (const settings::SettingsRegistry* registry : registries) {
        require(registry->isValid() && registry->fields().size() == original.fields().size(),
                "copied and moved registries must preserve compiled contents");
        for (const settings::SettingsFieldDescriptor& descriptor : registry->fields()) {
            require(descriptorBelongsTo(*registry, descriptor),
                    "copy and move operations must rebase descriptor pointers");
        }
    }
}

void registryReportsDuplicatesDeterministically() {
    const settings::SettingsCatalog& builtIn = settings::builtInSettingsRegistry().catalog();
    QVector<settings::SettingsPageDefinition> pages = builtIn.pages();
    auto duplicateItem = pages[0].sections[0].items.at(0);
    duplicateItem.id = QStringLiteral("duplicate-theme");
    pages[0].sections[0].items.push_back(duplicateItem);
    const settings::SettingsCatalog duplicateCatalog(std::move(pages), builtIn.navigation(),
                                                     builtIn.defaultLocation());
    const settings::SettingsRegistry duplicateRegistry =
        settings::SettingsRegistry::fromCatalog(duplicateCatalog, QStringLiteral("test"));
    const QString errors = duplicateRegistry.validationErrors().join(u'\n');
    require(errors.contains(QStringLiteral("duplicate settings persistence key")) &&
                errors.contains(QStringLiteral("duplicate shortcut action")) &&
                duplicateRegistry.fieldForShortcut(presentation::GlobalShortcutAction::Screenshot)
                        ->id == QStringLiteral("quick.screenshot"),
            "duplicate indexes must report diagnostics while preserving first-entry lookup");

    settings::SettingsRegistryBuilder builder;
    builder.addCatalog(builtIn, QStringLiteral("duplicate-provider"));
    builder.addCatalog(builtIn, QStringLiteral("duplicate-provider"));
    const settings::SettingsRegistry duplicateProviders = builder.build();
    require(builder.validationErrors().join(u'\n').contains(
                QStringLiteral("duplicate settings provider id")) &&
                duplicateProviders.validationErrors().join(u'\n').contains(
                    QStringLiteral("duplicate settings page plan id")),
            "duplicate providers and their page plans must be diagnosed");
}

void emptyRegistryBuilderIsExplicitlyInvalid() {
    const settings::SettingsRegistryBuilder builder;
    const QString expected = QStringLiteral("settings registry requires at least one provider");
    require(builder.validationErrors() == QStringList{expected},
            "an empty registry builder must expose one deterministic validation error");
    const settings::SettingsRegistry registry = builder.build();
    require(!registry.isValid() && registry.validationErrors().contains(expected) &&
                registry.pages().isEmpty() && registry.fields().isEmpty(),
            "building without providers must produce an invalid, empty registry");
}
void fullscreenWindowFilterHasStableContract() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto& catalog = registry.catalog();
    const settings::SettingsSearchIndex search(registry);
    require(registry.validationErrors().isEmpty(),
            "fullscreen filter conforms to the settings registry");
    const auto* fullscreen =
        registry.fieldForSwitch(settings::SettingsSwitchBinding::FocusedWindowRulesEnabled);
    const auto* filter =
        registry.fieldForSelect(settings::SettingsSelectBinding::FullscreenWindowFilter);
    const auto* apps = registry.fieldForCustom(settings::SettingsCustomRenderer::SpecificApps);
    const auto* scope =
        registry.fieldForMultiSelect(settings::SettingsMultiSelectBinding::WindowDisableScope);
    const auto* automatic =
        catalog.section(QStringLiteral("global-hotkeys"), QStringLiteral("global-hotkeys"));
    require(fullscreen && filter && apps && scope && automatic && automatic->items.size() == 4 &&
                automatic->items.at(0).id == fullscreen->id &&
                automatic->items.at(1).id == filter->id && automatic->items.at(2).id == apps->id &&
                automatic->items.at(3).id == scope->id &&
                filter->reset == settings::SettingsSectionReset::GlobalShortcuts &&
                filter->configurationKey ==
                    QStringLiteral("global_shortcuts/fullscreen_window_filter") &&
                filter->defaultValue == QJsonValue(QStringLiteral("game_windows")),
            "the default game filter immediately follows fullscreen suppression in the same reset "
            "scope");
    const auto& filterSelect =
        std::get<settings::SettingsSelectDefinition>(filter->definition->payload);
    require(filterSelect.options.size() == 3 &&
                filterSelect.options.at(0).value == QStringLiteral("all_windows") &&
                filterSelect.options.at(0).label.translated() == QStringLiteral("All windows") &&
                filterSelect.options.at(1).value == QStringLiteral("game_windows") &&
                filterSelect.options.at(1).label.translated() == QStringLiteral("Game windows") &&
                filterSelect.options.at(2).value == QStringLiteral("none") &&
                filterSelect.options.at(2).label.translated() == QStringLiteral("None"),
            "the fullscreen filter supports disabling just the fullscreen rule");
    require(apps->reset == settings::SettingsSectionReset::GlobalShortcuts &&
                apps->configurationKey == QStringLiteral("global_shortcuts/specific_apps") &&
                apps->defaultValue == QJsonValue(QJsonArray{}),
            "the specific apps list starts empty and resets with the other rules");
    const auto& scopeSelect =
        std::get<settings::SettingsMultiSelectDefinition>(scope->definition->payload);
    require(scope->reset == settings::SettingsSectionReset::GlobalShortcuts &&
                scope->defaultValue.toArray() == QJsonArray{QStringLiteral("global_shortcuts")} &&
                scopeSelect.options.size() == 2 &&
                scopeSelect.options.at(0).value == QStringLiteral("global_shortcuts") &&
                scopeSelect.options.at(0).label.translated() ==
                    QStringLiteral("Global shortcuts") &&
                scopeSelect.options.at(1).value == QStringLiteral("global_mouse") &&
                scopeSelect.options.at(1).label.translated() == QStringLiteral("Global mouse"),
            "disable scope offers both inputs and defaults to shortcuts only");
    for (const auto* field : {fullscreen, filter, apps}) {
        const auto hits = search.search(field->definition->title.translated());
        require(!hits.isEmpty() && hits.first().location.itemId == field->id,
                "search locates each focused window rule by its title");
    }
}

void featureNavigationAndSearchAreConsistent() {
    const auto& registry = settings::builtInSettingsRegistry();
    const auto& catalog = registry.catalog();
    const settings::SettingsSearchIndex search(registry);
    struct Destination {
        const char* query;
        const char* item;
        const char* page;
    };
    for (const auto& expected :
         {Destination{"Mouse pointer", "screenshot.capture-cursor", "screenshots"},
          Destination{"Screenshot folder", "screenshot-output.image-save-directory",
                      "files-history"},
          Destination{"Autostart", "system.auto-start-at-boot", "general"},
          Destination{"Image editing toolbar settings",
                      "interface.image-editing.image-editing-toolbar-editor", "desktop-tools"},
          Destination{"GIF frame rate", "screen-recording.animated-image-frame-rate",
                      "screen-recording"}}) {
        const auto hits = search.search(QString::fromLatin1(expected.query));
        require(!hits.isEmpty() &&
                    hits.first().location.itemId == QString::fromLatin1(expected.item) &&
                    hits.first().location.pageId == QString::fromLatin1(expected.page),
                "everyday search terms prioritize the exact setting over matching categories");
    }
    const auto* language = registry.fieldForSelect(settings::SettingsSelectBinding::Language);
    const auto* theme = registry.fieldForSelect(settings::SettingsSelectBinding::Theme);
    require(language != nullptr && theme != nullptr &&
                language->pageId == QStringLiteral("general") &&
                language->sectionId == QStringLiteral("language") &&
                language->reset == settings::SettingsSectionReset::Language &&
                theme->pageId == QStringLiteral("general-appearance") &&
                theme->reset != language->reset &&
                registry.fieldsForReset(language->reset).size() == 1 &&
                registry.fieldsForReset(theme->reset).size() == 4,
            "language and appearance have separate destinations and reset scopes");
    require(catalog.section(QStringLiteral("general"), QStringLiteral("configuration")) ==
                    nullptr &&
                catalog.section(QStringLiteral("files-history"), QStringLiteral("configuration")) ==
                    nullptr,
            "backup and restore no longer has an independent settings category");
    for (const QString& id :
         {QStringLiteral("configuration.export"), QStringLiteral("configuration.import")}) {
        const auto* field = registry.field(id);
        require(field && field->pageId == QStringLiteral("files-history") &&
                    field->sectionId == QStringLiteral("storage-status"),
                "backup and restore fields belong to the data storage category");
        const auto hits = search.search(field->definition->title.translated());
        require(!hits.isEmpty() && hits.first().location.itemId == id &&
                    hits.first().location.pageId == field->pageId &&
                    hits.first().location.sectionId == field->sectionId,
                "search locates backup and restore in data storage");
    }
    const auto* fullscreen =
        registry.fieldForSwitch(settings::SettingsSwitchBinding::FocusedWindowRulesEnabled);
    require(fullscreen != nullptr && fullscreen->pageId == QStringLiteral("global-hotkeys") &&
                fullscreen->sectionId == QStringLiteral("global-hotkeys") &&
                fullscreen->reset == settings::SettingsSectionReset::GlobalShortcuts &&
                fullscreen->configurationKey ==
                    QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window") &&
                catalog.section(QStringLiteral("shortcuts-mouse"),
                                QStringLiteral("global-hotkeys")) == nullptr,
            "full-screen suppression moves to Global Hotkeys with its original setting and reset");
    const auto fullscreenHits =
        search.search(QStringLiteral("Automatically disable based on the focused window"));
    require(!fullscreenHits.isEmpty() && fullscreenHits.first().location.itemId == fullscreen->id &&
                fullscreenHits.first().location.pageId == QStringLiteral("global-hotkeys"),
            "search navigates to the relocated full-screen control");
    fullscreenWindowFilterHasStableContract();
    for (const auto& node : catalog.navigation()) {
        const auto* group = std::get_if<settings::SettingsNavigationGroupDefinition>(&node);
        if (group == nullptr || group->id != QStringLiteral("nav.settings"))
            continue;
        for (const auto& entry : group->pages) {
            const auto* page = catalog.page(entry.pageId);
            require(page != nullptr && (!entry.title.isValid() ||
                                        entry.title.translated() == page->title.translated()),
                    "Settings sidebar labels match their page titles");
        }
    }
    const auto oldName = search.search(QStringLiteral("Function settings"));
    require(!oldName.isEmpty() && oldName.first().location.pageId == QStringLiteral("screenshots"),
            "legacy category names remain searchable after reorganization");
    for (const auto& page : catalog.pages()) {
        for (const auto& section : page.sections) {
            require(!section.collapsedByDefault, "all built-in settings categories start expanded");
        }
        for (const auto& link : page.relatedLinks) {
            const auto resolved = catalog.resolveLocation(link.location);
            require(resolved.pageId == link.location.pageId &&
                        (link.location.sectionId.isEmpty() ||
                         resolved.sectionId == link.location.sectionId),
                    "every related link reaches its intended page and section");
        }
    }
    const auto* tray = catalog.section(QStringLiteral("desktop-tools"), QStringLiteral("tray"));
    const auto* floating =
        catalog.section(QStringLiteral("desktop-tools"), QStringLiteral("floating-toolbar"));
    require(tray && floating && tray->reset == settings::SettingsSectionReset::Tray &&
                floating->reset == settings::SettingsSectionReset::FloatingToolbar &&
                registry.fieldsForReset(tray->reset).size() == 8 &&
                registry.fieldsForReset(floating->reset).size() == 4,
            "merged desktop categories include every control in their reset scopes");
    require(floating->items[0].id == QStringLiteral("floating-toolbar.enabled") &&
                floating->items[1].id == QStringLiteral("floating-toolbar.drop-behavior"),
            "toolbar drop behavior is immediately below Show toolbar");
    const auto* desktop = catalog.page(QStringLiteral("desktop-tools"));
    const auto* editor =
        registry.fieldForCustom(settings::SettingsCustomRenderer::ImageEditingToolbarEditor);
    require(desktop && desktop->sections.size() == 4 && editor &&
                desktop->sections[0].id == QStringLiteral("tray") &&
                desktop->sections[1].id == QStringLiteral("image-editing-action-toolbar") &&
                desktop->sections[1].title.translated() ==
                    QStringLiteral("Image editing action toolbar") &&
                desktop->sections[2].id == QStringLiteral("floating-toolbar") &&
                editor->sectionId == desktop->sections[1].id &&
                editor->configurationKey == QStringLiteral("image_editing/action_tools_layout") &&
                editor->reset == settings::SettingsSectionReset::ImageEditingActionToolbar &&
                registry.fieldsForReset(editor->reset).size() == 1,
            "the image editing toolbar follows Tray and resets only its own layout");
    const auto* wheel = registry.fieldForCustom(settings::SettingsCustomRenderer::RadialMenuEditor);
    const auto* buttonSize =
        registry.fieldForSelect(settings::SettingsSelectBinding::RadialMenuButtonSize);
    require(desktop && desktop->title.translated() == QStringLiteral("Tray and Auxiliary Tools") &&
                desktop->sections.constLast().id == QStringLiteral("wheel-menu") &&
                desktop->sections.constLast().title.translated() == QStringLiteral("Wheel Menu") &&
                wheel && wheel->configurationKey == storage::radialMenuLayoutKey() &&
                wheel->reset == settings::SettingsSectionReset::RadialMenu && buttonSize &&
                buttonSize->configurationKey == storage::radialMenuButtonSizeKey() &&
                buttonSize->reset == wheel->reset &&
                registry.fieldsForReset(wheel->reset).size() == 2 &&
                desktop->sections.constLast().items.at(0).id == buttonSize->id &&
                desktop->sections.constLast().items.at(1).id == wheel->id,
            "button size precedes the wheel editor and shares its section reset");
    for (const auto& traits : presentation::globalActionTraitsCatalog) {
        if (!presentation::auxiliaryGlobalToolId(traits.action,
                                                 presentation::AuxiliaryToolSurface::WheelMenu))
            continue;
        const auto* tool = settings::builtInShortcutTool(traits.action);
        require(catalog.itemForShortcut(traits.action) && tool && !tool->title(3).isEmpty() &&
                    tool->iconFactory().isValid(),
                "assignable global actions have a label and icon from the shortcut catalog");
    }
    auto pages = catalog.pages();
    auto page = std::find_if(pages.begin(), pages.end(), [](const auto& definition) {
        return definition.id == QStringLiteral("screenshots");
    });
    require(page != pages.end() && !page->relatedLinks.isEmpty(), "screenshot related links exist");
    page->relatedLinks.first().location.sectionId = QStringLiteral("missing-section");
    const settings::SettingsCatalog invalid(pages, catalog.navigation(), catalog.defaultLocation());
    require(invalid.validationErrors().contains(
                QStringLiteral("invalid related settings link: screenshots")),
            "broken related links must fail catalog validation instead of falling back silently");
}
void memoryOptimizationPolicyCatalog() {
    const QString key = QStringLiteral("system/memory_optimization_policy");
    const QString id = QStringLiteral("system.memory-optimization-policy");
    const auto* schema = storage::ConfigurationSchema::entry(key);
    require(schema != nullptr && schema->valueKind == storage::ConfigurationValueKind::String &&
                schema->defaultValue == QStringLiteral("smart_control") &&
                schema->allowedStringValues ==
                    QStringList{QStringLiteral("smart_control"), QStringLiteral("disabled")},
            "memory policy has a shared Smart Control default and two exact wire values");
    require(storage::ConfigurationSchema::normalize(key, QStringLiteral("smart_control")).valid &&
                storage::ConfigurationSchema::normalize(key, QStringLiteral("disabled")).valid &&
                !storage::ConfigurationSchema::normalize(key, QStringLiteral("unknown")).valid &&
                !storage::ConfigurationSchema::normalize(key, false).valid,
            "memory policy rejects unsupported values and non-string values");
    const auto& registry = settings::builtInSettingsRegistry();
    const auto& catalog = registry.catalog();
    require(registry.isValid(), "the memory policy must retain a valid settings registry");
    const auto* item = catalog.item({QStringLiteral("general"), QStringLiteral("core"), id});
    const settings::SettingsSearchIndex index(registry);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    const auto* section = catalog.section(QStringLiteral("general"), QStringLiteral("core"));
    require(section != nullptr && !section->items.isEmpty() && section->items.last().id == id &&
                section->reset == settings::SettingsSectionReset::SystemSettings &&
                item != nullptr && item->configurationKey == key &&
                item->title.translated() == QStringLiteral("Memory optimization policy"),
            "supported platforms expose memory policy last in Application performance");
    require(item->description.translated() ==
                QStringLiteral("Smart control releases unused heap memory while the app is "
                               "idle. Active captures and pinned images are kept"),
            "supported platforms describe idle heap reclamation");
#ifdef Q_OS_MACOS
    require(section->items.size() == 2 &&
                section->items.first().id == QStringLiteral("system.application-qos"),
            "macOS exposes memory policy after QoS");
#else
    require(section->items.size() == 3 &&
                section->items.first().id == QStringLiteral("system.application-priority") &&
                section->items.at(1).id == QStringLiteral("system.power-qos"),
            "Windows exposes memory policy after Power QoS");
#endif
    const auto* select = std::get_if<settings::SettingsSelectDefinition>(&item->payload);
    require(select != nullptr &&
                select->binding == settings::SettingsSelectBinding::MemoryOptimizationPolicy &&
                select->source == settings::SettingsSelectSource::Fixed &&
                select->options.size() == 2 &&
                select->options[0].value == QStringLiteral("smart_control") &&
                select->options[0].label.translated() == QStringLiteral("Smart control") &&
                select->options[1].value == QStringLiteral("disabled") &&
                select->options[1].label.translated() == QStringLiteral("Disabled"),
            "memory policy presents the requested fixed labels and option order");
    const auto* field = registry.field(id);
    require(field != nullptr && field->pageId == QStringLiteral("general") &&
                field->sectionId == QStringLiteral("core") && field->configurationKey == key &&
                field->defaultValue == QStringLiteral("smart_control") &&
                registry.fieldForSelect(
                    settings::SettingsSelectBinding::MemoryOptimizationPolicy) == field &&
                !index.search(QStringLiteral("Memory optimization policy")).isEmpty() &&
                !index.search(QStringLiteral("Smart control")).isEmpty(),
            "registry and search expose the memory policy with the schema default");
#else
    require(item == nullptr && registry.field(id) == nullptr &&
                registry.fieldForSelect(
                    settings::SettingsSelectBinding::MemoryOptimizationPolicy) == nullptr &&
                index.search(QStringLiteral("Memory optimization policy")).isEmpty(),
            "unsupported platforms omit the memory policy from settings and search");
#endif
}
} // namespace

void captureApiCatalog() {
    {
        const bool supported = snow_shot::platform::supportsWindowCaptureExclusion();
        const auto registry = settings::buildBuiltInSettingsRegistry();
        require(registry.isValid(), "capture support must leave a valid settings registry");
        for (const auto binding :
             {settings::SettingsSwitchBinding::ScreenRecordingCaptureToolbar,
              settings::SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot}) {
            require((registry.fieldForSwitch(binding) != nullptr) == supported,
                    "only supported systems expose capture exclusion options");
        }
        require(registry.field(QStringLiteral("screenshot.capture-cursor")),
                "cursor capture remains available independently of window exclusion");
#ifdef Q_OS_WIN
        require(registry.field(QStringLiteral("screen-recording.api-mode")),
                "older Windows systems retain the recording API selector");
#endif
    }
    const auto& catalog = settings::builtInSettingsRegistry().catalog();
    const auto* screenshot =
        catalog.item({QStringLiteral("screenshots"), QStringLiteral("capture-compatibility"),
                      QStringLiteral("screenshot.api-mode")});
    const auto* recording = catalog.item({QStringLiteral("screen-recording"),
                                          QStringLiteral("screen-recording-capture"),
                                          QStringLiteral("screen-recording.api-mode")});
#ifdef Q_OS_MACOS
    require(!screenshot && !recording, "macOS must omit Windows capture API settings");
#else
    require(screenshot && recording, "Windows capture API settings must be present");
    const auto& screenshotSelect =
        std::get<settings::SettingsSelectDefinition>(screenshot->payload);
    require(screenshotSelect.binding == settings::SettingsSelectBinding::ScreenshotApiMode &&
                screenshotSelect.options.size() == 4 &&
                storage::ConfigurationSchema::defaultValue(screenshot->configurationKey) ==
                    QStringLiteral("auto") &&
                QString::fromUtf8(screenshot->description.source) ==
                    QStringLiteral("Choose the preferred API for screenshots and current-monitor "
                                   "captures; auto uses WGC on HDR displays and GDI otherwise"),
            "screenshot API must retain Auto and describe the shared current-monitor HDR policy");
    const auto& recordingSelect = std::get<settings::SettingsSelectDefinition>(recording->payload);
    require(recordingSelect.binding == settings::SettingsSelectBinding::ScreenRecordingApiMode &&
                recordingSelect.options.size() == 3 &&
                recordingSelect.options[0].value == QStringLiteral("dxgi") &&
                recordingSelect.options[1].value == QStringLiteral("wgc") &&
                recordingSelect.options[2].value == QStringLiteral("gdi") &&
                storage::ConfigurationSchema::defaultValue(recording->configurationKey) ==
                    QStringLiteral("wgc"),
            "recording API must default to WGC and retain every manual preference");
#endif
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--export-tasks-only"))) {
        const auto& catalog = settings::builtInSettingsRegistry().catalog();
        const auto* section =
            catalog.section(QStringLiteral("files-history"), QStringLiteral("export-tasks"));
        require(section, "the settings catalog exposes the Export tasks section");
        exportTasksCatalog(*section);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--capture-api-only"))) {
        captureApiCatalog();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--screenshot-interaction-only"))) {
        screenshotInteractionCatalog();
        searchIndexRebuildsLocalizedFields();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-shake-only"))) {
        pinnedShakeSettingIsDiscoverable();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-batch-shortcuts-only"))) {
        const auto& catalog = settings::builtInSettingsRegistry().catalog();
        require(catalog.validationErrors().isEmpty(), "batch shortcuts preserve catalog validity");
        const auto* section = catalog.section(QStringLiteral("shortcuts-mouse"),
                                              QStringLiteral("pin-to-screen-shortcuts"));
        require(section && section->items.size() == 41,
                "pinned shortcuts expose all four batch commands");
        for (const auto& id :
             {QStringLiteral("batch_select_all"), QStringLiteral("batch_image_stitching"),
              QStringLiteral("batch_copy_files_to_clipboard"),
              QStringLiteral("batch_save_as_file")}) {
            const auto* item = catalog.item({QStringLiteral("shortcuts-mouse"),
                                             QStringLiteral("pin-to-screen-shortcuts"),
                                             QStringLiteral("pin-to-screen-shortcut.") + id});
            require(
                item && item->configurationKey == QStringLiteral("pin_to_screen_shortcuts/") + id &&
                    std::get<settings::SettingsLocalShortcutDefinition>(item->payload).category ==
                        snow_shot::shortcuts::LocalShortcutCategory::PinToScreen,
                "batch shortcut fields use the existing configurable pinned shortcut scope");
        }
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--tray-icons-only"))) {
        trayDarkIconSettingsHaveIndependentContracts();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--tray-click-actions-only"))) {
        trayClickActionSettingsRespectPlatformSupport();
        return 0;
    }
    if (snow_shot::app::distribution::isStoreManaged()) {
        const auto& registry = settings::builtInSettingsRegistry();
        require(registry.isValid(), "Store settings retain a valid registry");
        const auto* startup =
            registry.catalog().item({QStringLiteral("general"), QStringLiteral("system-general"),
                                     QStringLiteral("system.auto-start-at-boot")});
        require(startup && QString::fromUtf8(startup->description.source) ==
                               u"Start Snow Shot in the background when you log in",
                "Store startup description explains only the behavior of this setting");
        require(
            registry.fieldForSwitch(settings::SettingsSwitchBinding::AutoStartAtBoot) &&
                !registry.fieldForSwitch(settings::SettingsSwitchBinding::LaunchAsAdministrator) &&
                !registry.fieldForSelect(settings::SettingsSelectBinding::UpdateMode) &&
                registry.fieldForSelect(settings::SettingsSelectBinding::ContextMenuMode),
            "Store settings expose startup and context menu controls without elevation or updates");
        require(registry.field(QStringLiteral("windows-context-menu-shortcut.pin_to_screen")),
                "Store settings expose Explorer menu access keys");
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--translation-confidence-only"))) {
        translationConfidenceCatalog();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--global-hotkeys-only"))) {
        fullscreenWindowFilterHasStableContract();
        globalShortcutActionsHaveStableContracts();
        compactTrayManifestMatchesRegistryCatalog();
        searchIndexIsGeneratedAndRanked();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-highlighting-only"))) {
        ocrHighlightingCatalog();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--memory-optimization-only"))) {
        memoryOptimizationPolicyCatalog();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-text-options-only"))) {
        ocrDefaultOptionsShareToolbarSource(settings::buildBuiltInSettingsCatalog());
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--storage-directory-only"))) {
        const auto& catalog = settings::builtInSettingsRegistry().catalog();
        const auto* section =
            catalog.section(QStringLiteral("files-history"), QStringLiteral("storage-status"));
        require(section && section->items.size() == 6 &&
                    section->items.at(0).id == u"storage.cloud-settings-sync" &&
                    section->items.at(1).id == u"configuration.export" &&
                    section->items.at(2).id == u"configuration.import" &&
                    section->items.at(3).id == u"storage.status" &&
                    section->items.at(4).id == u"storage.export-logs" &&
                    section->items.at(5).id == u"storage.clear-recording-temp",
                "cloud settings sync leads the data storage category");
        require(!catalog.item({QStringLiteral("files-history"), QStringLiteral("storage-status"),
                               QStringLiteral("storage.clear-thumbnails")}),
                "retired thumbnail cache cleanup stays absent from the catalog");
        const auto& exportItem = section->items.at(4);
        const auto* exportAction =
            std::get_if<settings::SettingsActionDefinition>(&exportItem.payload);
        require(exportItem.title.translated() == u"Export logs" && exportAction &&
                    exportAction->binding == settings::SettingsActionBinding::ExportLogs &&
                    exportAction->buttonText.translated() == u"Copy" &&
                    exportAction->successMessage.has_value(),
                "log export has the standard Copy action and completion feedback");
        const auto matches = settings::SettingsSearchIndex(settings::builtInSettingsRegistry())
                                 .search(QStringLiteral("Export logs"));
        require(!matches.isEmpty() && matches.front().location.itemId == exportItem.id,
                "log export is discoverable by its title");
#ifdef Q_OS_WIN
        require(section->title.translated() == u"Data storage" &&
                    section->items.at(3).title.translated() == u"Data storage",
                "storage cleanup retains the Windows data-directory control");
#else
        require(section->title.translated() == u"Data storage", "storage cleanup is discoverable");
#endif
        return 0;
    }
    pinnedShakeSettingIsDiscoverable();
    ocrHighlightingCatalog();
    memoryOptimizationPolicyCatalog();
    const auto adminCatalog = settings::buildBuiltInSettingsCatalog();
    const auto* qos = adminCatalog.item({QStringLiteral("general"), QStringLiteral("core"),
                                         QStringLiteral("system.application-qos")});
    const auto* priority = adminCatalog.item({QStringLiteral("general"), QStringLiteral("core"),
                                              QStringLiteral("system.application-priority")});
    require(storage::ConfigurationSchema::defaultValue(QStringLiteral("system/application_qos")) ==
                QJsonValue(QStringLiteral("user_interactive")),
            "QoS defaults to Responsive on every platform's shared schema");
    require(!storage::ConfigurationSchema::normalize(QStringLiteral("system/application_qos"),
                                                     QStringLiteral("invalid"))
                 .valid,
            "invalid QoS is rejected by the schema");
#ifdef Q_OS_MACOS
    require(qos && !priority, "macOS replaces legacy priority with QoS");
    const auto& qosSelect = std::get<settings::SettingsSelectDefinition>(qos->payload);
    require(qosSelect.binding == settings::SettingsSelectBinding::ApplicationQoS &&
                qosSelect.options.size() == 5,
            "QoS has five native choices");
    const QStringList qosValues{QStringLiteral("user_interactive"),
                                QStringLiteral("user_initiated"), QStringLiteral("default"),
                                QStringLiteral("utility"), QStringLiteral("background")};
    for (qsizetype i = 0; i < qosValues.size(); ++i)
        require(qosSelect.options[i].value.toString() == qosValues[i],
                "QoS option order and wire values");
    const auto& qosRegistry = settings::builtInSettingsRegistry();
    require(qosRegistry.field(QStringLiteral("system.application-qos")) != nullptr &&
                qosRegistry.field(QStringLiteral("system.application-priority")) == nullptr,
            "registry exposes only the effective macOS scheduling control");
    const settings::SettingsSearchIndex qosIndex(qosRegistry);
    require(!qosIndex.search(QStringLiteral("QoS")).isEmpty() &&
                qosIndex.search(QStringLiteral("Application priority")).isEmpty(),
            "macOS search exposes QoS and omits legacy priority");
#else
    require(priority && !qos, "other platforms retain application priority");
#endif

#ifdef Q_OS_MACOS
    const auto* login =
        adminCatalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                           QStringLiteral("system.auto-start-at-boot")});
    const auto* loginSettings =
        adminCatalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                           QStringLiteral("system.login-item-settings")});
    require(
        login && QString::fromUtf8(login->title.source) == u"Open at login" &&
            QString::fromUtf8(login->description.source) ==
                u"Automatically start Snow Shot in the background when you log in to your Mac" &&
            login->configurationKey == u"system/auto_start_at_boot",
        "macOS login setting preserves its binding with native wording");
    require(!loginSettings, "macOS exposes only the login toggle without a setup action");
    const settings::SettingsSearchIndex loginSearch(settings::builtInSettingsRegistry());
    for (const auto& query : {QStringLiteral("Open at login"), QStringLiteral("Launch at login")}) {
        const auto hits = loginSearch.search(query);
        require(!hits.isEmpty() && hits.first().location.itemId == login->id,
                "both the new label and the existing login alias find the single toggle");
    }
    require(adminCatalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                               QStringLiteral("system.launch-as-administrator")}) == nullptr &&
                adminCatalog.item({QStringLiteral("general"), QStringLiteral("system-general"),
                                   QStringLiteral("system.restart-as-administrator")}) == nullptr,
            "macOS must omit Windows-only administrator controls");
#else
    bool foundAdministratorControls = false;
    bool foundDefaultApp = false;
    for (const auto& page : adminCatalog.pages()) {
        for (const auto& section : page.sections) {
            for (qsizetype i = 0; i + 2 < section.items.size(); ++i) {
                if (section.items[i].id == u"system.default-app") {
                    const auto& item = section.items[i];
                    foundDefaultApp =
                        page.id == u"general" && section.id == u"system-general" &&
                        section.items[i + 1].id == u"system.context-menu-options" &&
                        item.title.translated() == u"Default app" &&
                        item.description.translated() ==
                            u"Set Snow Shot as your default screenshot app (MS-SCREENCLIP) to "
                            u"quickly launch it with system screenshot shortcuts" &&
                        std::get<settings::SettingsActionDefinition>(item.payload).binding ==
                            settings::SettingsActionBinding::OpenDefaultApps &&
                        !std::get<settings::SettingsActionDefinition>(item.payload)
                             .automationEnabled;
                }
                if (section.items[i].id != u"system.auto-start-at-boot")
                    continue;
                require(section.items[i + 1].id == u"system.launch-as-administrator" &&
                            section.items[i + 2].id == u"system.restart-as-administrator",
                        "administrator controls must immediately follow auto-start");
                require(!storage::ConfigurationSchema::defaultValue(
                             section.items[i + 1].configurationKey)
                             .toBool(true),
                        "administrator startup must default off");
                foundAdministratorControls = true;
            }
        }
    }
    const auto* screenshots = adminCatalog.page(QStringLiteral("screenshots"));
    require(screenshots && std::ranges::none_of(screenshots->relatedLinks,
                                                [](const auto& link) {
                                                    return link.location.itemId ==
                                                           u"system.default-app";
                                                }),
            "the screenshot settings panel must not duplicate the shortcut editor link");
    require(foundDefaultApp, "the Windows Default app action precedes Explorer options");
    require(foundAdministratorControls,
            "administrator controls must exist in the settings catalog");
#endif
    builtInCatalogIsCompleteAndValid();
    trayClickActionSettingsRespectPlatformSupport();
    trayDarkIconSettingsHaveIndependentContracts();
    translationConfidenceCatalog();
    featureNavigationAndSearchAreConsistent();
    globalMouseSettingsHaveStableContracts();
    globalShortcutActionsHaveStableContracts();
    compactTrayManifestMatchesRegistryCatalog();
    structuredFallbackIsDeterministic();
    invalidCatalogReportsAllConformanceErrors();
    searchIndexIsGeneratedAndRanked();
    searchIndexRebuildsLocalizedFields();
    searchIndexPreservesInteriorSubstringMatches();
    catalogRejectsReservedIndexDelimiters();
    sectionIdsMayRepeatAcrossPages();
    addingCatalogNodesAutomaticallyExpandsSearch();
    registryCompilesOwnedIndexesAndProviderPlans();
    registryCopiesAndMovesRebaseDescriptorPointers();
    registryReportsDuplicatesDeterministically();
    emptyRegistryBuilderIsExplicitlyInvalid();
    return 0;
}
