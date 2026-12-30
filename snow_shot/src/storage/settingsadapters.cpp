#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/shortcuts/pinnedshortcutcontext.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"
#include "snow_shot/storage/screenshottoolbarlayout.h"

#include "snow_shot/app/editionfeatures.h"

#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/pinnedimageexportoptions.h"

#include "capturehistorypolicy_p.h"
#include "storagedirectoryutils_p.h"
#include "windowmemorykeys_p.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <array>
#include <cstdint>

namespace snow_shot::storage {
namespace {
ConfigurationStore& cache() {
    auto& storage = ApplicationStorage::instance();
    if (!storage.isInitialized()) {
        static_cast<void>(storage.initialize());
    }
    return storage.configuration();
}

bool hasDeviceMarker(QLatin1StringView name) {
    const auto directory = ApplicationStorage::instance().deviceStateDirectory();
    return !directory.isEmpty() && QFileInfo(QDir(directory).filePath(name)).isFile();
}

bool saveDeviceMarker(QLatin1StringView name) {
    const auto directory = ApplicationStorage::instance().deviceStateDirectory();
    if (directory.isEmpty() || !QDir().mkpath(directory))
        return false;

    QSaveFile file(QDir(directory).filePath(name));
    return file.open(QIODevice::WriteOnly) && file.write("1", 1) == 1 && file.commit();
}

HistoryViewMode historyViewMode(const QString& key) {
    return cache().value(key).toString() == QStringLiteral("grid") ? HistoryViewMode::Grid
                                                                   : HistoryViewMode::List;
}

bool setHistoryViewMode(const QString& key, HistoryViewMode mode) {
    return cache().setValue(key, mode == HistoryViewMode::Grid ? QStringLiteral("grid")
                                                               : QStringLiteral("list"));
}

// Older in-process callers still configure gestures by choosing an action. Transfer
// that gesture atomically so a live window sees the same bindings as the settings page.
bool setLegacyMouseAction(const QString& key, mouse::Category category, mouse::Binding gesture,
                          const QString& target) {
    if (!ConfigurationSchema::normalize(key, target).valid)
        return false;
    mouse::Values edits{{key, target}};
    const auto bindings = cache().mouseBindings();
    for (const auto& action : mouse::definitions()) {
        if (action.category != category || action.kind != mouse::Kind::Click ||
            action.action == mouse::Action::Back)
            continue;
        if (QLatin1StringView(action.id) == target)
            edits.insert(action.key(), mouse::encode(gesture));
        else if (mouse::conflict(bindings.get(action.action), gesture))
            edits.insert(action.key(), QJsonObject{});
    }
    return cache().setValues(edits);
}

QStringList stringList(const QJsonValue& value) {
    QStringList result;
    for (const QJsonValue& item : value.toArray()) {
        result.push_back(item.toString());
    }
    return result;
}

QJsonArray stringArray(const QStringList& values) {
    QJsonArray result;
    for (const QString& value : values) {
        result.push_back(value);
    }
    return result;
}

shortcuts::ShortcutBindingList shortcutValue(const QString& key) {
    return cache().shortcutBindings(key);
}

bool setShortcutValue(const QString& key, const shortcuts::ShortcutBindingList& bindings) {
    return cache().setValue(key, shortcuts::shortcutBindingsToJson(bindings));
}

const QStringList& drawingShortcutToolIds() {
    static const QStringList ids = {
        QStringLiteral("select"),
        QStringLiteral("shape"),
        QStringLiteral("arrow"),
        QStringLiteral("brush"),
        QStringLiteral("highlight"),
        QStringLiteral("text"),
        QStringLiteral("serial_number"),
        QStringLiteral("filter"),
        QStringLiteral("eraser"),
        QStringLiteral("watermark"),
        QStringLiteral("line"),
        QStringLiteral("spotlight"),
        QStringLiteral("distance"),
        QStringLiteral("angle"),
        QStringLiteral("bracket"),
        QStringLiteral("magnifier"),
        QStringLiteral("reset_canvas"),
        QStringLiteral("speech_bubble"),
        shortcuts::kCycleAnnotationToolOptions,
    };
    return ids;
}

const QStringList& screenshotShortcutActionIds() {
    static const QStringList ids = [] {
        QStringList result;
        for (const auto& action : shortcuts::screenshotShortcuts) {
            if (snow_shot::app::editionConfigurationKeyAvailable(action.key()))
                result.append(action.id.toString());
        }
        return result;
    }();
    return ids;
}

const QStringList& pinToScreenShortcutActionIds() {
    static const QStringList ids = {
        QStringLiteral("copy_original_content"),
        QStringLiteral("copy_to_clipboard_and_close"),
        QStringLiteral("copy_text_to_clipboard"),
        QStringLiteral("drawing_mode"),
        QStringLiteral("resize_window"),
        QStringLiteral("toggle_playback"),
        QStringLiteral("next_frame"),
        QStringLiteral("previous_frame"),
        QStringLiteral("decrease_playback_speed"),
        QStringLiteral("increase_playback_speed"),
        QStringLiteral("reset_playback_speed"),
        QStringLiteral("thumbnail_mode"),
        QStringLiteral("hide_to_top"),
        QStringLiteral("toggle_click_through"),
        QStringLiteral("toggle_lock"),
        QStringLiteral("always_on_top"),
        QStringLiteral("show_border"),
        QStringLiteral("show_shadow"),
        QStringLiteral("close_window"),
        QStringLiteral("destroy_window"),
        QStringLiteral("increase_opacity"),
        QStringLiteral("decrease_opacity"),
        QStringLiteral("increase_scale"),
        QStringLiteral("decrease_scale"),
        QStringLiteral("rotate_clockwise"),
        QStringLiteral("rotate_counterclockwise"),
        QStringLiteral("flip_horizontal"),
        QStringLiteral("flip_vertical"),
        QStringLiteral("reset_transform"),
        QStringLiteral("split_image"),
        QStringLiteral("image_compression"),
        QStringLiteral("apply_crop"),
        QStringLiteral("cancel_crop"),
        QStringLiteral("show_all_windows"),
        QStringLiteral("hide_other_windows"),
        QStringLiteral("close_other_windows"),
        QStringLiteral("close_all_windows"),
        QStringLiteral("batch_select_all"),
        QStringLiteral("batch_image_stitching"),
        QStringLiteral("batch_copy_files_to_clipboard"),
        QStringLiteral("batch_save_as_file"),
    };
    return ids;
}

const QStringList& screenRecordingShortcutActionIds() {
    static const QStringList ids = {
        QStringLiteral("export"),
        QStringLiteral("toggle_recording"),
        QStringLiteral("copy_to_clipboard"),
        QStringLiteral("end_recording"),
        QStringLiteral("previous_recording_area"),
        QStringLiteral("next_recording_area"),
    };
    return ids;
}

QString screenRecordingShortcutKey(const QString& actionId) {
    return screenRecordingShortcutActionIds().contains(actionId)
               ? QStringLiteral("screen_recording_shortcuts/") + actionId
               : QString();
}

QString drawingShortcutKey(const QString& toolId) {
    return drawingShortcutToolIds().contains(toolId) ? QStringLiteral("drawing_shortcuts/") + toolId
                                                     : QString();
}

QString screenshotShortcutKey(const QString& actionId) {
    return screenshotShortcutActionIds().contains(actionId)
               ? QStringLiteral("screenshot_shortcuts/") + actionId
               : QString();
}

QString pinToScreenShortcutKey(const QString& actionId) {
    return pinToScreenShortcutActionIds().contains(actionId)
               ? QStringLiteral("pin_to_screen_shortcuts/") + actionId
               : QString();
}

struct LocalShortcutGroup {
    QString prefix;
    const QStringList& ids;
};

const std::array<LocalShortcutGroup, 5>& localShortcutGroups() {
    static const std::array<LocalShortcutGroup, 5> groups{{
        {QStringLiteral("screenshot_shortcuts/"), screenshotShortcutActionIds()},
        {QStringLiteral("drawing_shortcuts/"), drawingShortcutToolIds()},
        {QStringLiteral("pin_to_screen_shortcuts/"), pinToScreenShortcutActionIds()},
        {QStringLiteral("context_menu_shortcuts/"),
         {QStringLiteral("pin_to_screen"), QStringLiteral("pin_to_screen_and_annotate"),
          QStringLiteral("stitch_images"), QStringLiteral("split_images"),
          QStringLiteral("edit_images"), QStringLiteral("compress_images")}},
        {QStringLiteral("screen_recording_shortcuts/"), screenRecordingShortcutActionIds()},
    }};
    return groups;
}

const LocalShortcutGroup* localShortcutGroup(const QString& key) {
    for (const auto& group : localShortcutGroups()) {
        if (key.startsWith(group.prefix) && group.ids.contains(key.mid(group.prefix.size()))) {
            return &group;
        }
    }
    return nullptr;
}

bool setAllLocalShortcutsAtomic(const QString& prefix, const QStringList& ids,
                                const shortcuts::ShortcutBindingMap& bindings) {
    if (bindings.size() != ids.size()) {
        return false;
    }
    QMap<QString, QJsonValue> values;
    for (const QString& id : ids) {
        if (!bindings.contains(id)) {
            return false;
        }
        values.insert(prefix + id, shortcuts::shortcutBindingsToJson(bindings.value(id)));
    }
    return setLocalShortcutValuesAtomic(values);
}

QColor colorValue(const QString& key) {
    return colorFromRgbaString(cache().value(key).toString());
}

bool setColorValue(const QString& key, const QColor& color) {
    return color.isValid() && cache().setValue(key, colorToRgbaString(color));
}

QVector<QColor> colorPresetValues(const QString& key) {
    QVector<QColor> colors;
    for (const QJsonValue& value : cache().value(key).toArray()) {
        colors.push_back(colorFromRgbaString(value.toString()));
    }
    return colors;
}

bool setColorPresetValues(const QString& key, const QVector<QColor>& colors) {
    if (colors.size() != 5) {
        return false;
    }
    QJsonArray values;
    for (const QColor& color : colors) {
        if (!color.isValid()) {
            return false;
        }
        values.push_back(colorToRgbaString(color));
    }
    return cache().setValue(key, values);
}
} // namespace

QVector<QColor> ScreenshotColorPresetSettings::strokeColors() const {
    return colorPresetValues(QStringLiteral("screenshot/stroke_color_presets"));
}

bool ScreenshotColorPresetSettings::setStrokeColors(const QVector<QColor>& colors) const {
    return setColorPresetValues(QStringLiteral("screenshot/stroke_color_presets"), colors);
}

QVector<QColor> ScreenshotColorPresetSettings::fillColors() const {
    return colorPresetValues(QStringLiteral("screenshot/fill_color_presets"));
}

bool ScreenshotColorPresetSettings::setFillColors(const QVector<QColor>& colors) const {
    return setColorPresetValues(QStringLiteral("screenshot/fill_color_presets"), colors);
}

QVector<QColor> ScreenshotColorPresetSettings::highlightColors() const {
    return colorPresetValues(QStringLiteral("screenshot/highlight_color_presets"));
}

bool ScreenshotColorPresetSettings::setHighlightColors(const QVector<QColor>& colors) const {
    return setColorPresetValues(QStringLiteral("screenshot/highlight_color_presets"), colors);
}

CloudUploadSettings CloudUploadConfigurationSettings::settings() const {
    return cloudUploadSettingsFromJson(cache().value(QStringLiteral("cloud_upload/configuration")));
}
bool CloudUploadConfigurationSettings::setSettings(const CloudUploadSettings& values) const {
    return cache().setValue(QStringLiteral("cloud_upload/configuration"),
                            cloudUploadSettingsToJson(values));
}

QString TextRecognitionSettings::modelType() const {
    return cache().value(QStringLiteral("text_recognition/model_type")).toString();
}

bool TextRecognitionSettings::setModelType(const QString& value) const {
    return cache().setValue(QStringLiteral("text_recognition/model_type"), value);
}

bool TextRecognitionSettings::saveRecognitionResultAsImage() const {
    return cache()
        .value(QStringLiteral("text_recognition/save_recognition_result_as_image"))
        .toBool();
}

bool TextRecognitionSettings::setSaveRecognitionResultAsImage(bool enabled) const {
    return cache().setValue(QStringLiteral("text_recognition/save_recognition_result_as_image"),
                            enabled);
}

bool TextRecognitionSettings::showOriginalImagePreview() const {
    return cache().value(QStringLiteral("text_recognition/show_original_image_preview")).toBool();
}

bool TextRecognitionSettings::setShowOriginalImagePreview(bool enabled) const {
    return cache().setValue(QStringLiteral("text_recognition/show_original_image_preview"),
                            enabled);
}

bool TextRecognitionSettings::showTextHighlighting() const {
    return cache().value(QStringLiteral("text_recognition/show_text_highlighting")).toBool();
}

bool TextRecognitionSettings::setShowTextHighlighting(bool enabled) const {
    return cache().setValue(QStringLiteral("text_recognition/show_text_highlighting"), enabled);
}

QString TextRecognitionSettings::defaultFormatting() const {
    return cache().value(QStringLiteral("text_recognition/default_formatting")).toString();
}

bool TextRecognitionSettings::setDefaultFormatting(const QString& value) const {
    return cache().setValue(QStringLiteral("text_recognition/default_formatting"), value);
}

QString TextRecognitionSettings::defaultPunctuation() const {
    return cache().value(QStringLiteral("text_recognition/default_punctuation")).toString();
}

bool TextRecognitionSettings::setDefaultPunctuation(const QString& value) const {
    return cache().setValue(QStringLiteral("text_recognition/default_punctuation"), value);
}

QColor colorFromRgbaString(const QString& value) {
    const QString normalized = value.trimmed();
    if (normalized.size() != 9 || !normalized.startsWith(u'#')) {
        return {};
    }
    bool valid = false;
    const uint rgba = normalized.sliced(1).toUInt(&valid, 16);
    if (!valid) {
        return {};
    }
    return QColor(static_cast<int>((rgba >> 24) & 0xffU), static_cast<int>((rgba >> 16) & 0xffU),
                  static_cast<int>((rgba >> 8) & 0xffU), static_cast<int>(rgba & 0xffU));
}

QString colorToRgbaString(const QColor& color) {
    if (!color.isValid()) {
        return {};
    }
    return QStringLiteral("#%1%2%3%4")
        .arg(color.red(), 2, 16, QLatin1Char('0'))
        .arg(color.green(), 2, 16, QLatin1Char('0'))
        .arg(color.blue(), 2, 16, QLatin1Char('0'))
        .arg(color.alpha(), 2, 16, QLatin1Char('0'))
        .toUpper();
}

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
QString ApiConfigurationSettings::serverUrl() const {
    return cache().value(QStringLiteral("api_configuration/server_url")).toString();
}
#endif

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
bool ApiConfigurationSettings::setServerUrl(const QString& value) const {
    return cache().setValue(QStringLiteral("api_configuration/server_url"), value);
}
#endif

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
CustomAiModels ApiConfigurationSettings::customModels() const {
    return customAiModelsFromJson(cache().value(QStringLiteral("api_configuration/custom_models")));
}
#endif

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
bool ApiConfigurationSettings::setCustomModels(const CustomAiModels& models) const {
    return cache().setValue(QStringLiteral("api_configuration/custom_models"),
                            customAiModelsToJson(models));
}
#endif

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
TextTranslationConfigurations ApiConfigurationSettings::textTranslationConfigurations() const {
    return textTranslationConfigurationsFromJson(
        cache().value(QStringLiteral("api_configuration/text_translation")));
}
#endif

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
bool ApiConfigurationSettings::setTextTranslationConfigurations(
    const TextTranslationConfigurations& models) const {
    return cache().setValue(QStringLiteral("api_configuration/text_translation"),
                            textTranslationConfigurationsToJson(models));
}
#endif

QColor InterfaceSettings::themePrimaryColor() const {
    return colorValue(QStringLiteral("interface/theme_primary_color"));
}

bool InterfaceSettings::setThemePrimaryColor(const QColor& color) const {
    return setColorValue(QStringLiteral("interface/theme_primary_color"), color);
}

QString InterfaceSettings::appFontFamily() const {
    return cache().value(QStringLiteral("interface/app_font")).toString();
}

bool InterfaceSettings::setAppFontFamily(const QString& family) const {
    return cache().setValue(QStringLiteral("interface/app_font"), family.trimmed());
}

int InterfaceSettings::appFontSize() const {
    return cache().value(QStringLiteral("interface/app_font_size")).toInt(14);
}

bool InterfaceSettings::setAppFontSize(int pixelSize) const {
    return cache().setValue(QStringLiteral("interface/app_font_size"), pixelSize);
}

QString InterfaceSettings::themeMode() const {
    return cache().value(QStringLiteral("interface/theme_mode")).toString();
}

bool InterfaceSettings::setThemeMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("interface/theme_mode"), mode);
}

QString InterfaceSettings::language() const {
    return cache().value(QStringLiteral("interface/language")).toString();
}

bool InterfaceSettings::setLanguage(const QString& language) const {
    return cache().setValue(QStringLiteral("interface/language"), language);
}

QString InterfaceSettings::skinPath() const {
    return cache().value(QStringLiteral("interface/skin_path")).toString();
}

bool InterfaceSettings::setSkinPath(const QString& path) const {
    return cache().setValue(QStringLiteral("interface/skin_path"), path);
}

QString InterfaceSettings::skinPosition() const {
    return cache().value(QStringLiteral("interface/skin_position")).toString();
}

bool InterfaceSettings::setSkinPosition(const QString& position) const {
    return cache().setValue(QStringLiteral("interface/skin_position"), position);
}

QString InterfaceSettings::toolbarSkinPath() const {
    return cache().value(QStringLiteral("interface/toolbar_skin_path")).toString();
}

bool InterfaceSettings::setToolbarSkinPath(const QString& path) const {
    return cache().setValue(QStringLiteral("interface/toolbar_skin_path"), path);
}

QString InterfaceSettings::toolbarSkinPosition() const {
    return cache().value(QStringLiteral("interface/toolbar_skin_position")).toString();
}

bool InterfaceSettings::setToolbarSkinPosition(const QString& position) const {
    return cache().setValue(QStringLiteral("interface/toolbar_skin_position"), position);
}

QString InterfaceSettings::trayMenuSkinPath() const {
    return cache().value(QStringLiteral("interface/tray_menu_skin_path")).toString();
}

bool InterfaceSettings::setTrayMenuSkinPath(const QString& path) const {
    return cache().setValue(QStringLiteral("interface/tray_menu_skin_path"), path);
}

QString InterfaceSettings::trayMenuSkinPosition() const {
    return cache().value(QStringLiteral("interface/tray_menu_skin_position")).toString();
}

bool InterfaceSettings::setTrayMenuSkinPosition(const QString& position) const {
    return cache().setValue(QStringLiteral("interface/tray_menu_skin_position"), position);
}

QString InterfaceSettings::skinDisplayMode() const {
    return cache().value(QStringLiteral("interface/skin_display_mode")).toString();
}

bool InterfaceSettings::setSkinDisplayMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("interface/skin_display_mode"), mode);
}

int InterfaceSettings::skinOpacity() const {
    return cache().value(QStringLiteral("interface/skin_opacity")).toInt();
}

bool InterfaceSettings::setSkinOpacity(int opacity) const {
    return cache().setValue(QStringLiteral("interface/skin_opacity"), opacity);
}

int InterfaceSettings::skinBlurLevel() const {
    return cache().value(QStringLiteral("interface/skin_blur_level")).toInt();
}

bool InterfaceSettings::setSkinBlurLevel(int level) const {
    return cache().setValue(QStringLiteral("interface/skin_blur_level"), level);
}

int InterfaceSettings::skinMaskOpacity() const {
    return cache().value(QStringLiteral("interface/skin_mask_opacity")).toInt();
}

bool InterfaceSettings::setSkinMaskOpacity(int opacity) const {
    return cache().setValue(QStringLiteral("interface/skin_mask_opacity"), opacity);
}

bool InterfaceSettings::sidebarCollapsed() const {
    return cache().value(QStringLiteral("interface/sidebar_collapsed")).toBool();
}

bool InterfaceSettings::setSidebarCollapsed(bool collapsed) const {
    return cache().setValue(QStringLiteral("interface/sidebar_collapsed"), collapsed);
}

int InterfaceSettings::screenshotHistoryPageSize() const {
    return cache().value(QStringLiteral("interface/screenshot_history_page_size")).toInt();
}

bool InterfaceSettings::setScreenshotHistoryPageSize(int pageSize) const {
    return cache().setValue(QStringLiteral("interface/screenshot_history_page_size"), pageSize);
}

int InterfaceSettings::pinnedWindowManagementPageSize() const {
    return cache().value(QStringLiteral("interface/pinned_window_management_page_size")).toInt();
}

bool InterfaceSettings::setPinnedWindowManagementPageSize(int pageSize) const {
    return cache().setValue(QStringLiteral("interface/pinned_window_management_page_size"),
                            pageSize);
}

HistoryViewMode InterfaceSettings::screenshotHistoryViewMode() const {
    return historyViewMode(QStringLiteral("interface/screenshot_history_view_mode"));
}

bool InterfaceSettings::setScreenshotHistoryViewMode(HistoryViewMode mode) const {
    return setHistoryViewMode(QStringLiteral("interface/screenshot_history_view_mode"), mode);
}

HistoryViewMode InterfaceSettings::pinnedWindowManagementViewMode() const {
    return historyViewMode(QStringLiteral("interface/pinned_window_management_view_mode"));
}

bool InterfaceSettings::setPinnedWindowManagementViewMode(HistoryViewMode mode) const {
    return setHistoryViewMode(QStringLiteral("interface/pinned_window_management_view_mode"), mode);
}

using window_memory::keyString;

bool WindowMemorySettings::ownsKey(QStringView key) {
    if (key == window_memory::mainGeometry)
        return true;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (key == window_memory::translationGeometry || key == window_memory::translationSize)
        return true;
#endif
    return std::ranges::any_of(window_memory::pinPreferences,
                               [key](const auto& pin) { return key == pin.key; });
}

bool WindowMemorySettings::alwaysOnTop(ToolWindowKind kind) const {
    return cache().value(window_memory::alwaysOnTopKey(kind)).toBool();
}

bool WindowMemorySettings::setAlwaysOnTop(ToolWindowKind kind, bool enabled) const {
    return cache().setValue(window_memory::alwaysOnTopKey(kind), enabled);
}

std::optional<PersistedWindowGeometry> WindowMemorySettings::mainWindowGeometry() const {
    return parseWindowGeometry(cache().value(keyString(window_memory::mainGeometry)).toObject());
}

bool WindowMemorySettings::setMainWindowGeometry(const QRect& normalGeometry,
                                                 bool maximized) const {
    return cache().setValue(keyString(window_memory::mainGeometry),
                            windowGeometryToJson(normalGeometry, maximized));
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
std::optional<PersistedWindowGeometry> WindowMemorySettings::translationWindowGeometry() const {
    return parseWindowGeometry(
        cache().value(keyString(window_memory::translationGeometry)).toObject());
}

bool WindowMemorySettings::setTranslationWindowGeometry(const QRect& normalGeometry) const {
    return cache().setValue(keyString(window_memory::translationGeometry),
                            windowGeometryToJson(normalGeometry, false));
}

std::optional<QSize> WindowMemorySettings::translationWindowSize() const {
    return parseWindowSize(cache().value(keyString(window_memory::translationSize)).toObject());
}

bool WindowMemorySettings::setTranslationWindowSize(const QSize& size) const {
    return cache().setValue(keyString(window_memory::translationSize), windowSizeToJson(size));
}
#endif

shortcuts::ShortcutBindingList ShortcutSettings::screenshot() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot"));
}

bool ShortcutSettings::setScreenshot(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotDelay() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_delay"));
}

bool ShortcutSettings::setScreenshotDelay(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_delay"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotPinToScreen() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_fixed"));
}

bool ShortcutSettings::setScreenshotPinToScreen(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_fixed"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotOcr() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_ocr"));
}

bool ShortcutSettings::setScreenshotOcr(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_ocr"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotOcrCopy() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_ocr_copy"));
}

bool ShortcutSettings::setScreenshotOcrCopy(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_ocr_copy"), bindings);
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
shortcuts::ShortcutBindingList ShortcutSettings::screenshotTranslation() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_translation"));
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ShortcutSettings::setScreenshotTranslation(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_translation"), bindings);
}
#endif

shortcuts::ShortcutBindingList ShortcutSettings::screenshotScrolling() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_scrolling"));
}

bool ShortcutSettings::setScreenshotScrolling(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_scrolling"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotCopy() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_copy"));
}

bool ShortcutSettings::setScreenshotCopy(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_copy"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotSave() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_save"));
}

bool ShortcutSettings::setScreenshotSave(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_save"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotQuickSave() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_quick_save"));
}

bool ShortcutSettings::setScreenshotQuickSave(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_quick_save"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotPinWindowToScreen() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_pin_window_to_screen"));
}

bool ShortcutSettings::setScreenshotPinWindowToScreen(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_pin_window_to_screen"),
                            bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotFullScreen() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_full_screen"));
}

bool ShortcutSettings::setScreenshotFullScreen(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_full_screen"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotFocusedWindow() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_focused_window"));
}

bool ShortcutSettings::setScreenshotFocusedWindow(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_focused_window"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenshotRepeatLastCapture() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screenshot_repeat_last_capture"));
}

bool ShortcutSettings::setScreenshotRepeatLastCapture(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screenshot_repeat_last_capture"),
                            bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenRecord() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screen_record"));
}

bool ShortcutSettings::setScreenRecord(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screen_record"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::screenRecordCopy() const {
    return shortcutValue(QStringLiteral("global_shortcuts/screen_record_copy"));
}

bool ShortcutSettings::setScreenRecordCopy(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/screen_record_copy"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::openScreenRecordingFolder() const {
    return shortcutValue(QStringLiteral("global_shortcuts/open_screen_recording_folder"));
}

bool ShortcutSettings::setOpenScreenRecordingFolder(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/open_screen_recording_folder"),
                            bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::openCaptureHistory() const {
    return shortcutValue(QStringLiteral("global_shortcuts/open_capture_history"));
}

bool ShortcutSettings::setOpenCaptureHistory(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/open_capture_history"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::switchWindowGroup() const {
    return shortcutValue(QStringLiteral("global_shortcuts/switch_window_group"));
}

bool ShortcutSettings::setSwitchWindowGroup(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/switch_window_group"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::radialMenu() const {
    return shortcutValue(QStringLiteral("global_shortcuts/radial_menu"));
}

bool ShortcutSettings::setRadialMenu(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/radial_menu"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::globalCanvas() const {
    return shortcutValue(QStringLiteral("global_shortcuts/global_canvas"));
}

bool ShortcutSettings::setGlobalCanvas(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/global_canvas"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::stitchSelectedImages() const {
    return shortcutValue(QStringLiteral("global_shortcuts/stitch_selected_images"));
}

bool ShortcutSettings::setStitchSelectedImages(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/stitch_selected_images"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::splitSelectedImages() const {
    return shortcutValue(QStringLiteral("global_shortcuts/split_selected_images"));
}

bool ShortcutSettings::setSplitSelectedImages(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/split_selected_images"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::editSelectedImages() const {
    return shortcutValue(QStringLiteral("global_shortcuts/edit_selected_images"));
}

bool ShortcutSettings::setEditSelectedImages(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/edit_selected_images"), bindings);
}
shortcuts::ShortcutBindingList ShortcutSettings::compressSelectedImages() const {
    return shortcutValue(QStringLiteral("global_shortcuts/compress_selected_images"));
}

bool ShortcutSettings::setCompressSelectedImages(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/compress_selected_images"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::openPinToScreenManagement() const {
    return shortcutValue(QStringLiteral("global_shortcuts/open_pin_to_screen_management"));
}

bool ShortcutSettings::setOpenPinToScreenManagement(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/open_pin_to_screen_management"),
                            bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::openSettings() const {
    return shortcutValue(QStringLiteral("global_shortcuts/open_settings"));
}

bool ShortcutSettings::setOpenSettings(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/open_settings"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::toggleGlobalShortcuts() const {
    return shortcutValue(QStringLiteral("global_shortcuts/toggle_global_hotkeys"));
}

bool ShortcutSettings::setToggleGlobalShortcuts(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/toggle_global_hotkeys"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::toggleGlobalMouse() const {
    return shortcutValue(QStringLiteral("global_shortcuts/toggle_global_mouse"));
}

bool ShortcutSettings::setToggleGlobalMouse(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/toggle_global_mouse"), bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::toggleDisableOnFocusedFullscreenWindow() const {
    return shortcutValue(
        QStringLiteral("global_shortcuts/toggle_disable_on_focused_fullscreen_window"));
}

bool ShortcutSettings::setToggleDisableOnFocusedFullscreenWindow(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(
        QStringLiteral("global_shortcuts/toggle_disable_on_focused_fullscreen_window"), bindings);
}

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::translationPageEnabled() const {
    return cache()
        .value(QStringLiteral("extended_features/translation_page_enabled"))
        .toBool(false);
}
#endif

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::jumpToTranslationPage() const {
    return cache().value(QStringLiteral("extended_features/jump_to_translation_page")).toBool();
}
#endif

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::setJumpToTranslationPage(bool enabled) const {
    return cache().setValue(QStringLiteral("extended_features/jump_to_translation_page"), enabled);
}
#endif

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::standaloneTranslationWindow() const {
    return cache()
        .value(QStringLiteral("extended_features/standalone_translation_window"))
        .toBool();
}
#endif

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::setStandaloneTranslationWindow(bool enabled) const {
    return cache().setValue(QStringLiteral("extended_features/standalone_translation_window"),
                            enabled);
}
#endif

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
bool ExtendedFeaturesSettings::setTranslationPageEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("extended_features/translation_page_enabled"), enabled);
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
shortcuts::ShortcutBindingList ShortcutSettings::translateSelectedText() const {
    return shortcutValue(QStringLiteral("global_shortcuts/translate_selected_text"));
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ShortcutSettings::setTranslateSelectedText(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/translate_selected_text"), bindings);
}
#endif

shortcuts::ShortcutBindingList ShortcutSettings::toggleWindowUnderCursorAlwaysOnTop() const {
#ifdef Q_OS_WIN
    return shortcutValue(
        QStringLiteral("global_shortcuts/toggle_window_under_cursor_always_on_top"));
#else
    return {};
#endif
}

bool ShortcutSettings::setToggleWindowUnderCursorAlwaysOnTop(
    const shortcuts::ShortcutBindingList& bindings) const {
#ifdef Q_OS_WIN
    return setShortcutValue(
        QStringLiteral("global_shortcuts/toggle_window_under_cursor_always_on_top"), bindings);
#else
    Q_UNUSED(bindings);
    return false;
#endif
}

shortcuts::ShortcutBindingList ShortcutSettings::pinClipboardContent() const {
    return shortcutValue(QStringLiteral("global_shortcuts/pin_clipboard_content"));
}

shortcuts::ShortcutBindingList ShortcutSettings::pinSelectedFiles() const {
    return shortcutValue(QStringLiteral("global_shortcuts/pin_selected_files"));
}

bool ShortcutSettings::setPinSelectedFiles(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/pin_selected_files"), bindings);
}
shortcuts::ShortcutBindingList ShortcutSettings::restoreLastClosedWindows() const {
    return shortcutValue(QStringLiteral("global_shortcuts/restore_last_closed_windows"));
}

bool ShortcutSettings::setRestoreLastClosedWindows(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/restore_last_closed_windows"),
                            bindings);
}

shortcuts::ShortcutBindingList ShortcutSettings::hideShowAllWindows() const {
    return shortcutValue(QStringLiteral("global_shortcuts/hide_show_all_windows"));
}

bool ShortcutSettings::setHideShowAllWindows(const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/hide_show_all_windows"), bindings);
}

bool ShortcutSettings::setPinClipboardContent(
    const shortcuts::ShortcutBindingList& bindings) const {
    return setShortcutValue(QStringLiteral("global_shortcuts/pin_clipboard_content"), bindings);
}

bool GlobalShortcutSettings::infoAlertDismissed() const {
    return hasDeviceMarker(kGlobalShortcutInfoDismissed);
}

bool GlobalShortcutSettings::dismissInfoAlert() const {
    return saveDeviceMarker(kGlobalShortcutInfoDismissed);
}

bool GlobalShortcutSettings::disableOnFocusedFullscreenWindow() const {
    return cache()
        .value(QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window"))
        .toBool();
}

bool GlobalShortcutSettings::setDisableOnFocusedFullscreenWindow(bool disabled) const {
    return cache().setValue(QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window"),
                            disabled);
}

QString GlobalShortcutSettings::fullscreenWindowFilter() const {
    return cache().value(QStringLiteral("global_shortcuts/fullscreen_window_filter")).toString();
}

bool GlobalShortcutSettings::setFullscreenWindowFilter(const QString& filter) const {
    return cache().setValue(QStringLiteral("global_shortcuts/fullscreen_window_filter"), filter);
}

QStringList GlobalShortcutSettings::fullscreenDisableScope() const {
    return cache()
        .value(QStringLiteral("global_shortcuts/fullscreen_disable_scope"))
        .toVariant()
        .toStringList();
}

bool GlobalShortcutSettings::setFullscreenDisableScope(const QStringList& scope) const {
    return cache().setValue(QStringLiteral("global_shortcuts/fullscreen_disable_scope"),
                            QJsonArray::fromStringList(scope));
}

QStringList SilentExecutionSettings::scenarios() const {
    return cache().value(QStringLiteral("silent_execution/applies_to")).toVariant().toStringList();
}

bool SilentExecutionSettings::setScenarios(const QStringList& values) const {
    return cache().setValue(QStringLiteral("silent_execution/applies_to"),
                            QJsonArray::fromStringList(values));
}

QStringList SilentExecutionSettings::excludedActions() const {
    return cache()
        .value(QStringLiteral("silent_execution/excluded_actions"))
        .toVariant()
        .toStringList();
}

bool SilentExecutionSettings::setExcludedActions(const QStringList& values) const {
    return cache().setValue(QStringLiteral("silent_execution/excluded_actions"),
                            QJsonArray::fromStringList(values));
}

bool SilentExecutionSettings::minimalMode() const {
    return cache().value(QStringLiteral("silent_execution/minimal_mode")).toBool();
}

bool SilentExecutionSettings::setMinimalMode(bool enabled) const {
    return cache().setValue(QStringLiteral("silent_execution/minimal_mode"), enabled);
}

QStringList ScreenshotSettings::shutterSoundTargets() const {
    return cache()
        .value(QStringLiteral("screenshot/shutter_sound_notification"))
        .toVariant()
        .toStringList();
}

bool ScreenshotSettings::setShutterSoundTargets(const QStringList& targets) const {
    return cache().setValue(QStringLiteral("screenshot/shutter_sound_notification"),
                            QJsonArray::fromStringList(targets));
}

bool ScreenshotSettings::playShutterSoundOnExport() const {
    return cache().value(QStringLiteral("screenshot/play_shutter_sound_on_export")).toBool();
}

bool ScreenshotSettings::setPlayShutterSoundOnExport(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/play_shutter_sound_on_export"), enabled);
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
bool ScreenshotSettings::autoRecognizeQrCode() const {
    return cache().value(QStringLiteral("screenshot/auto_recognize_qr_code")).toBool();
}

bool ScreenshotSettings::setAutoRecognizeQrCode(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/auto_recognize_qr_code"), enabled);
}

#endif
bool ScreenshotSettings::confirmBeforeExitingViaShortcut() const {
    return cache().value(QStringLiteral("screenshot/confirm_before_exiting_via_shortcut")).toBool();
}

bool ScreenshotSettings::setConfirmBeforeExitingViaShortcut(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/confirm_before_exiting_via_shortcut"),
                            enabled);
}

QStringList ScreenshotSettings::cursorScenarios() const {
    return cache().value(QStringLiteral("screenshot/capture_cursor")).toVariant().toStringList();
}

bool ScreenshotSettings::setCursorScenarios(const QStringList& scenarios) const {
    return cache().setValue(QStringLiteral("screenshot/capture_cursor"),
                            QJsonArray::fromStringList(scenarios));
}

namespace {
bool containsScreenshotScenario(const QJsonArray& scenarios, ScreenshotType type) {
    switch (type) {
    case ScreenshotType::Normal:
        return scenarios.contains(QStringLiteral("normal_screenshot"));
    case ScreenshotType::CurrentMonitor:
        return scenarios.contains(QStringLiteral("current_monitor"));
    case ScreenshotType::FocusedWindow:
        return scenarios.contains(QStringLiteral("focused_window"));
    case ScreenshotType::RepeatLastCapture:
        return scenarios.contains(QStringLiteral("repeat_last_capture"));
    case ScreenshotType::All:
    case ScreenshotType::Scrolling:
        return false;
    }
    return false;
}
} // namespace

bool ScreenshotSettings::showCursor(ScreenshotType type) const {
    return containsScreenshotScenario(
        cache().value(QStringLiteral("screenshot/capture_cursor")).toArray(), type);
}

bool ScreenshotSettings::shutterSoundEnabled(ScreenshotType type) const {
    return containsScreenshotScenario(
        cache().value(QStringLiteral("screenshot/shutter_sound_notification")).toArray(), type);
}

int ScreenshotSettings::scrollingAutoScrollIntervalMs() const {
    return cache().value(QStringLiteral("screenshot/scrolling_auto_scroll_interval_ms")).toInt();
}

bool ScreenshotSettings::setScrollingAutoScrollIntervalMs(int milliseconds) const {
    return cache().setValue(QStringLiteral("screenshot/scrolling_auto_scroll_interval_ms"),
                            milliseconds);
}

bool ScreenshotSettings::captureUiInScrollingScreenshot() const {
    return cache().value(QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot")).toBool();
}

bool ScreenshotSettings::setCaptureUiInScrollingScreenshot(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot"),
                            enabled);
}

bool ScreenshotSettings::scrollingInterfacePromptAcknowledged() const {
    return hasDeviceMarker(kScrollingInterfaceAcknowledgment);
}

bool ScreenshotSettings::acknowledgeScrollingInterfacePrompt() const {
    return saveDeviceMarker(kScrollingInterfaceAcknowledgment);
}

bool ScreenshotSettings::restoreOriginalScreenColors() const {
    return cache().value(QStringLiteral("screenshot/restore_original_screen_colors")).toBool();
}

bool ScreenshotSettings::setRestoreOriginalScreenColors(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/restore_original_screen_colors"), enabled);
}

int ScreenshotSettings::delaySeconds() const {
    return cache().value(QStringLiteral("screenshot/delay_seconds")).toInt();
}

bool ScreenshotSettings::setDelaySeconds(int seconds) const {
    return cache().setValue(QStringLiteral("screenshot/delay_seconds"), seconds);
}

QString ScreenshotSettings::autoExecuteAfterTextRecognition() const {
    return cache()
        .value(QStringLiteral("screenshot/auto_execute_after_text_recognition"))
        .toString();
}

bool ScreenshotSettings::setAutoExecuteAfterTextRecognition(const QString& action) const {
    return cache().setValue(QStringLiteral("screenshot/auto_execute_after_text_recognition"),
                            action);
}

bool ScreenshotSettings::copyAfterRecognitionPromptShown() const {
    return cache().value(QStringLiteral("screenshot/copy_after_recognition_prompt_shown")).toBool();
}

bool ScreenshotSettings::markCopyAfterRecognitionPromptShown() const {
    return cache().setValue(QStringLiteral("screenshot/copy_after_recognition_prompt_shown"), true);
}

QString ScreenshotSettings::doubleClickAction() const {
    return cache().value(QStringLiteral("screenshot/double_click_action")).toString();
}

bool ScreenshotSettings::setDoubleClickAction(const QString& action) const {
    return setLegacyMouseAction(QStringLiteral("screenshot/double_click_action"),
                                mouse::Category::Screenshot,
                                {mouse::Kind::DoubleClick, Qt::LeftButton}, action);
}

QString ScreenshotSettings::middleMouseButtonAction() const {
    return cache().value(QStringLiteral("screenshot/middle_mouse_button_action")).toString();
}

bool ScreenshotSettings::setMiddleMouseButtonAction(const QString& action) const {
    return setLegacyMouseAction(QStringLiteral("screenshot/middle_mouse_button_action"),
                                mouse::Category::Screenshot, {mouse::Kind::Click, Qt::MiddleButton},
                                action);
}

bool ScreenshotSettings::quickSelectionModification() const {
    return cache().value(QStringLiteral("screenshot/quick_selection_modification")).toBool();
}

bool ScreenshotSettings::setQuickSelectionModification(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/quick_selection_modification"), enabled);
}

QString ScreenshotSettings::hiDpiImageScaling() const {
    return cache().value(QStringLiteral("screenshot/hidpi_image_scaling")).toString();
}

bool ScreenshotSettings::setHiDpiImageScaling(const QString& mode) const {
    return cache().setValue(QStringLiteral("screenshot/hidpi_image_scaling"), mode);
}

QString ScreenshotSettings::selectionResizeMode() const {
    return cache().value(QStringLiteral("screenshot/selection_resize_mode")).toString();
}

bool ScreenshotSettings::setSelectionResizeMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("screenshot/selection_resize_mode"), mode);
}

QStringList ScreenshotSettings::selectedExportTaskIds(ExportTrigger trigger) const {
    const auto key = exportTaskRow(trigger).key.toString();
    const auto scopedKey = exportTaskScopedKey(trigger);
    if (scopedKey.isEmpty())
        return stringList(cache().value(key));

    const auto values = cache().snapshot();
    return stringList(values.value(key)) + stringList(values.value(scopedKey));
}

bool ScreenshotSettings::setSelectedExportTaskIds(ExportTrigger trigger,
                                                  const QStringList& ids) const {
    const auto key = exportTaskRow(trigger).key.toString();
    const auto scopedKey = exportTaskScopedKey(trigger);
    if (scopedKey.isEmpty())
        return cache().setValue(key, stringArray(ids));

    const auto scopedOptions = exportTaskScopedOptionIds(trigger);
    QJsonArray allTypes;
    QJsonArray scoped;
    for (const auto& id : ids) {
        auto& group = scopedOptions.contains(id.trimmed(), Qt::CaseInsensitive) ? scoped : allTypes;
        group.append(id);
    }
    return cache().setValues({{key, allTypes}, {scopedKey, scoped}});
}

ExportTasks ScreenshotSettings::exportTasks(ExportTrigger trigger, ScreenshotType type) const {
    return resolveExportTasks(trigger, type, selectedExportTaskIds(trigger));
}

bool ScreenshotSettings::setExportTasks(ExportTrigger trigger, ExportTasks tasks) const {
    return setSelectedExportTaskIds(trigger, exportTaskIds(tasks & exportTaskRow(trigger).allowed));
}

bool ScreenshotSettings::copyImageFileToClipboard() const {
    return cache().value(QStringLiteral("screenshot/copy_image_file_to_clipboard")).toBool();
}

bool ScreenshotSettings::setCopyImageFileToClipboard(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/copy_image_file_to_clipboard"), enabled);
}

bool ScreenshotSettings::keepAnnotationsEditableAfterPinningToScreen() const {
    return cache()
        .value(QStringLiteral("screenshot/keep_annotations_editable_after_pinning_to_screen"))
        .toBool();
}

bool ScreenshotSettings::setKeepAnnotationsEditableAfterPinningToScreen(bool enabled) const {
    return cache().setValue(
        QStringLiteral("screenshot/keep_annotations_editable_after_pinning_to_screen"), enabled);
}

QString ScreenshotSettings::imageSaveDirectory() const {
    return cache().value(QStringLiteral("screenshot/image_save_directory")).toString();
}

bool ScreenshotSettings::setImageSaveDirectory(const QString& directory) const {
    return cache().setValue(QStringLiteral("screenshot/image_save_directory"), directory);
}

QString ScreenshotSettings::lastManualSaveDirectory() const {
    return cache().value(QStringLiteral("screenshot/last_manual_save_directory")).toString();
}

QString ScreenshotSettings::saveAsFileDialog() const {
    return cache().value(QStringLiteral("screenshot/save_as_file_dialog")).toString();
}

QString ScreenshotSettings::lastManualSaveFormat() const {
    return cache().value(QStringLiteral("screenshot/last_manual_save_format")).toString();
}

bool ScreenshotSettings::setLastManualSaveFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screenshot/last_manual_save_format"), format);
}

bool ScreenshotSettings::setSaveAsFileDialog(const QString& dialog) const {
    return cache().setValue(QStringLiteral("screenshot/save_as_file_dialog"), dialog);
}

bool ScreenshotSettings::showSaveResult() const {
    return cache().value(QStringLiteral("screenshot/show_save_result")).toBool();
}

bool ScreenshotSettings::setShowSaveResult(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot/show_save_result"), enabled);
}

QVector<ScreenshotSavePathShortcut> ScreenshotSettings::savePathShortcuts() const {
    QVector<ScreenshotSavePathShortcut> result;
    for (const auto& value :
         cache().value(QStringLiteral("screenshot/save_path_shortcuts")).toArray()) {
        const auto object = value.toObject();
        result.push_back({object.value(QStringLiteral("name")).toString(),
                          object.value(QStringLiteral("path")).toString()});
    }
    return result;
}

bool ScreenshotSettings::setSavePathShortcuts(
    const QVector<ScreenshotSavePathShortcut>& shortcuts) const {
    QJsonArray array;
    QSet<QString> names;
    for (const auto& shortcut : shortcuts) {
        const QString name = shortcut.name.trimmed();
        const QString path = shortcut.path.trimmed();
        if (name.isEmpty() || path.isEmpty() || names.contains(name.toCaseFolded())) {
            return false;
        }
        names.insert(name.toCaseFolded());
        array.append(QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("path"), path}});
    }
    return cache().setValue(QStringLiteral("screenshot/save_path_shortcuts"), array);
}

bool ScreenshotSettings::setLastManualSaveDirectory(const QString& directory) const {
    return cache().setValue(QStringLiteral("screenshot/last_manual_save_directory"), directory);
}

QString ScreenshotSettings::pdfPageSize() const {
    return cache().value(QStringLiteral("screenshot/pdf_page_size")).toString();
}
bool ScreenshotSettings::setPdfPageSize(const QString& pageSize) const {
    return cache().setValue(QStringLiteral("screenshot/pdf_page_size"), pageSize);
}

QString ScreenshotSettings::imageFormat() const {
    return cache().value(QStringLiteral("screenshot/image_format")).toString();
}

bool ScreenshotSettings::setImageFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screenshot/image_format"), format);
}

QString ScreenshotSettings::compressionLevel() const {
    return cache().value(QStringLiteral("screenshot/compression_level")).toString();
}

bool ScreenshotSettings::setCompressionLevel(const QString& level) const {
    return cache().setValue(QStringLiteral("screenshot/compression_level"), level);
}

int ScreenshotSettings::imageQuality() const {
    return cache().value(QStringLiteral("screenshot/image_quality")).toInt();
}

bool ScreenshotSettings::setImageQuality(int quality) const {
    return cache().setValue(QStringLiteral("screenshot/image_quality"), quality);
}

QJsonObject ScreenshotSettings::manualSaveFormatOptions() const {
    return cache().value(QStringLiteral("screenshot/manual_save_format_options")).toObject();
}

bool ScreenshotSettings::setManualSaveFormatOptions(const QJsonObject& options) const {
    return cache().setValue(QStringLiteral("screenshot/manual_save_format_options"), options);
}

bool ScreenshotSettings::setLastManualSaveState(const QString& format,
                                                const QJsonObject& options) const {
    return cache().setValues({
        {QStringLiteral("screenshot/last_manual_save_format"), format},
        {QStringLiteral("screenshot/manual_save_format_options"), options},
    });
}

QString ScreenshotSettings::manualSaveFilenameFormat() const {
    return cache().value(QStringLiteral("screenshot/manual_save_filename_format")).toString();
}

bool ScreenshotSettings::setManualSaveFilenameFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screenshot/manual_save_filename_format"), format);
}

QString ScreenshotSettings::autoSaveFilenameFormat() const {
    return cache().value(QStringLiteral("screenshot/auto_save_filename_format")).toString();
}

bool ScreenshotSettings::setAutoSaveFilenameFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screenshot/auto_save_filename_format"), format);
}

bool DrawingSettings::automaticallySelectNewlyCreatedElements() const {
    return cache()
        .value(QStringLiteral("drawing/automatically_select_newly_created_elements"))
        .toBool();
}

bool DrawingSettings::setAutomaticallySelectNewlyCreatedElements(bool enabled) const {
    return cache().setValue(QStringLiteral("drawing/automatically_select_newly_created_elements"),
                            enabled);
}

QStringList DrawingSettings::automaticSelectionExcludedTools() const {
    return stringList(cache().value(QStringLiteral("drawing/automatic_selection_excluded_tools")));
}

bool DrawingSettings::setAutomaticSelectionExcludedTools(const QStringList& tools) const {
    return cache().setValue(QStringLiteral("drawing/automatic_selection_excluded_tools"),
                            stringArray(tools));
}

QStringList DrawingSettings::quickSelectionDisabledTools() const {
    return stringList(cache().value(QStringLiteral("drawing/quick_selection_disabled_tools")));
}

bool DrawingSettings::setQuickSelectionDisabledTools(const QStringList& tools) const {
    return cache().setValue(QStringLiteral("drawing/quick_selection_disabled_tools"),
                            stringArray(tools));
}

bool DrawingSettings::deleteTextAfterCursor() const {
    return cache().value(QStringLiteral("drawing/delete_text_after_cursor")).toBool();
}

bool DrawingSettings::setDeleteTextAfterCursor(bool enabled) const {
    return cache().setValue(QStringLiteral("drawing/delete_text_after_cursor"), enabled);
}

bool DrawingSettings::cursorStrokePreview() const {
    return cache().value(QStringLiteral("drawing/cursor_stroke_preview")).toBool();
}

bool DrawingSettings::setCursorStrokePreview(bool enabled) const {
    return cache().setValue(QStringLiteral("drawing/cursor_stroke_preview"), enabled);
}

bool DrawingSettings::rememberLastUsedTool() const {
    return cache().value(QStringLiteral("drawing/remember_last_used_tool")).toBool();
}

bool DrawingSettings::syncToolColors() const {
    return cache().value(QStringLiteral("drawing/sync_tool_colors")).toBool();
}

namespace {
QColor storedDrawingSharedToolColor(const ConfigurationStore& configuration) {
    const auto remembered = colorFromRgbaString(
        configuration.value(QStringLiteral("drawing/shared_tool_color")).toString());
    if (remembered.isValid())
        return remembered;
    const auto stroke =
        colorFromRgbaString(configuration.value(QStringLiteral("drawing/shape_style"))
                                .toObject()
                                .value(QStringLiteral("stroke"))
                                .toString());
    return stroke.isValid() ? stroke : QColor(0xf5, 0x22, 0x2d);
}
} // namespace

QColor DrawingSettings::sharedToolColor() const {
    return storedDrawingSharedToolColor(cache());
}

bool DrawingSettings::setSyncToolColors(bool enabled) const {
    return setDrawingStyleValues({{QStringLiteral("drawing/sync_tool_colors"), enabled}});
}

bool applyDrawingColorPolicy(const ConfigurationStore& configuration,
                             QMap<QString, QJsonValue>& values) {
    const QString enabledKey = QStringLiteral("drawing/sync_tool_colors");
    const QString colorKey = QStringLiteral("drawing/shared_tool_color");
    const bool wasEnabled = configuration.value(enabledKey).toBool();
    const bool enabled = values.value(enabledKey, configuration.value(enabledKey)).toBool();
    if (enabled || wasEnabled) {
        const QColor previous = storedDrawingSharedToolColor(configuration);
        QColor color = previous;
        if (enabled && values.contains(colorKey)) {
            color = colorFromRgbaString(values.value(colorKey).toString());
            if (!color.isValid())
                return false;
        }
        const QString rgba = colorToRgbaString(color);
        if (enabled && (values.contains(colorKey) || configuration.value(colorKey) != rgba))
            values.insert(colorKey, rgba);
        const auto patch = [&](const char* tool, std::initializer_list<const char*> fields) {
            const QString key = QStringLiteral("drawing/%1_style").arg(QLatin1String(tool));
            const auto original = values.value(key, configuration.value(key)).toObject();
            auto object = original;
            for (const char* field : fields) {
                if (enabled)
                    object.remove(QLatin1String(field));
                else
                    object.insert(QLatin1String(field), rgba);
            }
            if (object != original)
                values.insert(key, object);
        };
        for (const char* tool : {"shape", "speech_bubble", "line", "free_draw",
                                 "rectangle_highlight", "pen_highlight"})
            patch(tool, {"stroke", "fill"});
        for (const char* tool :
             {"arrow", "serial_number_arrow", "distance", "angle", "bracket", "magnifier"})
            patch(tool, {"stroke"});
        for (const char* tool :
             {"text", "serial_number_text", "speech_bubble_text", "shape_text", "arrow_text"})
            patch(tool, {"color", "stroke", "fill"});
        patch("serial_number", {"color", "fill"});
    }
    return true;
}

bool setDrawingStyleValues(QMap<QString, QJsonValue> values, ConfigurationWriteOrigin origin) {
    auto& configuration = cache();
    return applyDrawingColorPolicy(configuration, values) &&
           configuration.setValues(values, origin);
}

bool setDrawingStyleValues(QMap<QString, QJsonValue> values) {
    return setDrawingStyleValues(std::move(values), ConfigurationWriteOrigin::Explicit);
}

bool DrawingSettings::setRememberLastUsedTool(bool enabled) const {
    return cache().setValue(QStringLiteral("drawing/remember_last_used_tool"), enabled);
}

bool DrawingSettings::alwaysShowFirstToolbarGroupButton() const {
    return cache().value(QStringLiteral("drawing/always_show_first_toolbar_group_button")).toBool();
}

bool DrawingSettings::setAlwaysShowFirstToolbarGroupButton(bool enabled) const {
    return cache().setValue(QStringLiteral("drawing/always_show_first_toolbar_group_button"),
                            enabled);
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveTool() const {
    return shortcuts(QStringLiteral("move_tool"));
}

bool ScreenshotShortcutSettings::setMoveTool(const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("move_tool"), value);
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveCursorUp() const {
    return shortcuts(QStringLiteral("move_cursor_up"));
}

bool ScreenshotShortcutSettings::setMoveCursorUp(
    const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("move_cursor_up"), value);
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveCursorDown() const {
    return shortcuts(QStringLiteral("move_cursor_down"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveCursorLeft() const {
    return shortcuts(QStringLiteral("move_cursor_left"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveCursorRight() const {
    return shortcuts(QStringLiteral("move_cursor_right"));
}

bool ScreenshotShortcutSettings::setMoveCursorRight(
    const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("move_cursor_right"), value);
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::moveEntireSelection() const {
    return shortcuts(QStringLiteral("move_entire_selection"));
}

shortcuts::ShortcutBindingList
ScreenshotShortcutSettings::keepSelectionWidthAndHeightConsistent() const {
    return shortcuts(QStringLiteral("keep_selection_width_and_height_consistent"));
}

bool ScreenshotShortcutSettings::setKeepSelectionWidthAndHeightConsistent(
    const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("keep_selection_width_and_height_consistent"), value);
}

shortcuts::ShortcutBindingList
ScreenshotShortcutSettings::switchSelectionBetweenWindowAndWindowSubElement() const {
    return shortcuts(QStringLiteral("switch_selection_between_window_and_window_sub_element"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::previousScreenshotHistory() const {
    return shortcuts(QStringLiteral("previous_screenshot_history"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::nextScreenshotHistory() const {
    return shortcuts(QStringLiteral("next_screenshot_history"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::selectPreviouslySelectedArea() const {
    return shortcuts(QStringLiteral("select_previously_selected_area"));
}

shortcuts::ShortcutBindingList
ScreenshotShortcutSettings::selectNextPreviouslySelectedArea() const {
    return shortcuts(QStringLiteral("select_next_previously_selected_area"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::recapture() const {
    return shortcuts(QStringLiteral("recapture"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::toggleCoordinateMode() const {
    return shortcuts(QStringLiteral("toggle_coordinate_mode"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::toggleGuides() const {
    return shortcuts(QStringLiteral("toggle_guides"));
}

shortcuts::ShortcutBindingList ScreenshotShortcutSettings::copyColor() const {
    return shortcuts(QStringLiteral("copy_color"));
}

QString ScreenshotSettings::apiMode() const {
    const QString value = cache().value(QStringLiteral("screenshot/api_mode")).toString();
    return value == QStringLiteral("dxgi") || value == QStringLiteral("wgc") ||
                   value == QStringLiteral("gdi")
               ? value
               : QStringLiteral("auto");
}

bool ScreenshotSettings::setApiMode(const QString& mode) const {
    if (mode != QStringLiteral("auto") && mode != QStringLiteral("dxgi") &&
        mode != QStringLiteral("wgc") && mode != QStringLiteral("gdi")) {
        return false;
    }
    return cache().setValue(QStringLiteral("screenshot/api_mode"), mode);
}

QString ScreenshotSettings::windowElementApi() const {
    return cache().value(QStringLiteral("screenshot/window_element_api")).toString();
}

bool ScreenshotSettings::setWindowElementApi(const QString& api) const {
    if (api != QStringLiteral("msaa") && api != QStringLiteral("uia")) {
        return false;
    }
    return cache().setValue(QStringLiteral("screenshot/window_element_api"), api);
}

bool isReservedLocalShortcut(QStringView key, const shortcuts::ShortcutBinding& shortcut) {
    constexpr QStringView screenshot = u"screenshot_shortcuts/";
    if (key.startsWith(screenshot)) {
        if (shortcuts::resolveShortcut(shortcut) ==
            shortcuts::resolveShortcut(QKeyCombination(Qt::Key_Return)))
            return true;
        if (!shortcuts::isSharedShortcut(key.sliced(screenshot.size())))
            return false;
    } else if (!key.startsWith(u"pin_to_screen_shortcuts/")) {
        return false;
    }
    // Shared commands must leave the built-in Paste bindings available.
    // Storage can also run under QCoreApplication, without a Qt platform theme.
    const auto paste = qobject_cast<QGuiApplication*>(QCoreApplication::instance())
                           ? QKeySequence::keyBindings(QKeySequence::Paste)
                           : QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_V),
#ifdef Q_OS_MACOS
                                                 QKeySequence(Qt::META | Qt::Key_Y),
#else
                                                 QKeySequence(Qt::SHIFT | Qt::Key_Insert),
#endif
                                                 QKeySequence(Qt::Key_Paste)};
    return std::ranges::any_of(paste, [&shortcut](const QKeySequence& sequence) {
        if (sequence.count() != 1)
            return false;
        const shortcuts::ShortcutBinding fixed{sequence.toString(QKeySequence::PortableText)};
        return shortcut == fixed ||
               shortcuts::bindingsConflict(shortcut, fixed, shortcuts::ShortcutPolicy::Application);
    });
}

LocalShortcutValidation validateLocalShortcutChanges(const QMap<QString, QJsonValue>& current,
                                                     const QMap<QString, QJsonValue>& changes,
                                                     LocalShortcutValidationScope scope) {
    using Failure = LocalShortcutValidation::Failure;
    using Overlap = shortcuts::ShortcutOverlap;
    QSet<QString> editedGroups;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        const auto* group = localShortcutGroup(it.key());
        if (!group || !it.value().isArray())
            return {Failure::Invalid, {}};
        editedGroups.insert(group->prefix);
    }
    if (editedGroups.isEmpty())
        return {};

    // Index the resulting assignments by physical chord, including all aliases.
    // Distinct contexts can have multiple owners for a chord.
    struct Assignment {
        QString key;
        bool edited;
        bool validate;
    };
    QMultiHash<shortcuts::ResolvedShortcut, Assignment> owners;
    for (const auto& group : localShortcutGroups()) {
        const bool editedGroup = editedGroups.contains(group.prefix);
        const bool validateGroup =
            editedGroup && scope == LocalShortcutValidationScope::EditedGroups;
        const bool canvas =
            group.prefix == u"drawing_shortcuts/" || group.prefix == u"screenshot_shortcuts/";
        for (const auto& id : group.ids) {
            const QString key = group.prefix + id;
            if (!editedGroup &&
                std::none_of(changes.keyBegin(), changes.keyEnd(), [&key](const auto& changed) {
                    return shortcuts::localShortcutOverlap(key, changed) != Overlap::None;
                }))
                continue;

            const auto change = changes.constFind(key);
            const bool edited = change != changes.cend();
            const auto previous = current.value(key);
            const auto value = edited ? *change : previous;
            const bool validate = validateGroup || value != previous;
            const auto bindings = shortcuts::shortcutBindingsFromJson(
                value, ConfigurationSchema::allowsModifierOnlyShift(key), -1, nullptr, nullptr,
                key == u"screenshot_shortcuts/toggle_guides",
                shortcuts::ShortcutPolicy::Application);
            if (edited && bindings.size() != value.toArray().size())
                return {Failure::Invalid, {}};
            for (const auto& binding : bindings) {
                const auto chord = shortcuts::resolveShortcut(binding);
                if (!chord.valid()) {
                    // A saved foreign position may not exist on this keyboard.
                    if (edited && binding.physicalKeys.isEmpty() &&
                        group.prefix != u"context_menu_shortcuts/")
                        return {Failure::Invalid, {}};
                    continue;
                }
                if (validate && canvas && !shortcuts::canvasShortcutAllowed(key, chord))
                    return {Failure::Invalid, {}};
                if (edited && isReservedLocalShortcut(key, binding))
                    return {group.prefix == u"screenshot_shortcuts/" ? Failure::Invalid
                                                                     : Failure::AlreadyInUse,
                            {}};

                const auto [begin, end] = std::as_const(owners).equal_range(chord);
                for (auto it = begin; it != end; ++it) {
                    if (!validate && !it->validate)
                        continue;
                    // Preserve unrelated explicit cross-scope assignments in older profiles.
                    if (!edited && !it->edited && !it->key.startsWith(group.prefix))
                        continue;
                    if (shortcuts::conflictsOn(shortcuts::localShortcutOverlap(it->key, key),
                                               chord))
                        return {Failure::AlreadyInUse, edited       ? it->key
                                                       : it->edited ? key
                                                                    : QString{}};
                }
                owners.insert(chord, {key, edited, validate});
            }
        }
    }
    return {};
}

bool setLocalShortcutValuesAtomic(const QMap<QString, QJsonValue>& values,
                                  ConfigurationWriteOrigin origin) {
    auto& configuration = cache();
    return configuration.mutateIfRevision(
        configuration.revision(), [&configuration, &values, origin]() {
            QMap<QString, QJsonValue> normalizedValues;
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                const auto normalized = ConfigurationSchema::normalize(it.key(), it.value());
                // File recovery can salvage partial lists. An explicit edit is all or nothing.
                if (!normalized.valid || !it.value().isArray() ||
                    normalized.value.toArray().size() != it.value().toArray().size())
                    return false;
                normalizedValues.insert(it.key(), normalized.value);
            }
            return validateLocalShortcutChanges(configuration.snapshot(), normalizedValues,
                                                LocalShortcutValidationScope::EditedGroups)
                       .valid() &&
                   configuration.setValues(normalizedValues, origin);
        });
}

bool setLocalShortcutValuesAtomic(const QMap<QString, QJsonValue>& values) {
    return setLocalShortcutValuesAtomic(values, ConfigurationWriteOrigin::Explicit);
}

shortcuts::ShortcutBindingList
ScreenshotShortcutSettings::shortcuts(const QString& actionId) const {
    const QString key = screenshotShortcutKey(actionId);
    return key.isEmpty() ? shortcuts::ShortcutBindingList{} : shortcutValue(key);
}

bool ScreenshotShortcutSettings::setShortcuts(
    const QString& actionId, const shortcuts::ShortcutBindingList& bindings) const {
    const QString key = screenshotShortcutKey(actionId);
    return !key.isEmpty() &&
           setLocalShortcutValuesAtomic({{key, shortcuts::shortcutBindingsToJson(bindings)}});
}

shortcuts::ShortcutBindingMap ScreenshotShortcutSettings::allShortcuts() const {
    shortcuts::ShortcutBindingMap result;
    for (const QString& actionId : screenshotShortcutActionIds()) {
        result.insert(actionId, shortcutValue(QStringLiteral("screenshot_shortcuts/") + actionId));
    }
    return result;
}

shortcuts::ShortcutBindingList
ScreenshotShortcutSettings::activeShortcutsFor(const QString& id) const {
    if ((id == u"previous_screenshot_history" || id == u"next_screenshot_history") &&
        ApplicationStorage::instance().captureHistoryPolicy().mode != CaptureHistoryMode::Full)
        return {};
    auto bindings = shortcuts(id);
    if (id == u"copy_to_clipboard")
        bindings.append(shortcuts::ShortcutBinding{QStringLiteral("Enter")});
    return bindings;
}

shortcuts::ShortcutBindingMap ScreenshotShortcutSettings::activeShortcuts() const {
    shortcuts::ShortcutBindingMap result;
    for (const auto& id : screenshotShortcutActionIds())
        result.insert(id, activeShortcutsFor(id));
    return result;
}

bool ScreenshotShortcutSettings::setAllShortcutsAtomic(
    const shortcuts::ShortcutBindingMap& shortcutsByAction) const {
    return setAllLocalShortcutsAtomic(QStringLiteral("screenshot_shortcuts/"),
                                      screenshotShortcutActionIds(), shortcutsByAction);
}

shortcuts::ShortcutBindingList DrawingShortcutSettings::select() const {
    return shortcuts(QStringLiteral("select"));
}

bool DrawingShortcutSettings::setSelect(const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("select"), value);
}

shortcuts::ShortcutBindingList DrawingShortcutSettings::shape() const {
    return shortcuts(QStringLiteral("shape"));
}

bool DrawingShortcutSettings::setShape(const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("shape"), value);
}

shortcuts::ShortcutBindingList DrawingShortcutSettings::arrow() const {
    return shortcuts(QStringLiteral("arrow"));
}

bool DrawingShortcutSettings::setArrow(const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("arrow"), value);
}

shortcuts::ShortcutBindingList DrawingShortcutSettings::watermark() const {
    return shortcuts(QStringLiteral("watermark"));
}

bool DrawingShortcutSettings::setWatermark(const shortcuts::ShortcutBindingList& value) const {
    return setShortcuts(QStringLiteral("watermark"), value);
}

shortcuts::ShortcutBindingList DrawingShortcutSettings::shortcuts(const QString& toolId) const {
    const QString key = drawingShortcutKey(toolId);
    return key.isEmpty() ? shortcuts::ShortcutBindingList{} : shortcutValue(key);
}

bool DrawingShortcutSettings::setShortcuts(const QString& toolId,
                                           const shortcuts::ShortcutBindingList& bindings) const {
    const QString key = drawingShortcutKey(toolId);
    return !key.isEmpty() &&
           setLocalShortcutValuesAtomic({{key, shortcuts::shortcutBindingsToJson(bindings)}});
}

shortcuts::ShortcutBindingMap DrawingShortcutSettings::allShortcuts() const {
    shortcuts::ShortcutBindingMap result;
    for (const QString& toolId : drawingShortcutToolIds()) {
        result.insert(toolId, shortcutValue(QStringLiteral("drawing_shortcuts/") + toolId));
    }
    return result;
}

bool DrawingShortcutSettings::setAllShortcutsAtomic(
    const shortcuts::ShortcutBindingMap& shortcutsByTool) const {
    return setAllLocalShortcutsAtomic(QStringLiteral("drawing_shortcuts/"),
                                      drawingShortcutToolIds(), shortcutsByTool);
}

QMap<QString, QJsonValue> displacedPinShortcuts(const QMap<QString, QJsonValue>& values) {
    const auto pinPrefix = QStringLiteral("pin_to_screen_shortcuts/");
    shortcuts::LocalShortcutOwners shared;
    for (const auto& action : shortcuts::screenshotShortcuts) {
        if (!action.displacesPinShortcut())
            continue;
        const auto key = action.key();
        const auto bindings = ConfigurationSchema::shortcutBindings(key, values.value(key));
        for (const auto& shortcut : shortcuts::resolveShortcuts(bindings))
            shared.add(key, shortcut);
    }
    QMap<QString, QJsonValue> repairs;
    for (auto it = values.lowerBound(pinPrefix);
         it != values.cend() && it.key().startsWith(pinPrefix); ++it) {
        auto bindings = ConfigurationSchema::shortcutBindings(it.key(), it.value());
        const auto count = bindings.size();
        shared.removeConflicts(it.key(), bindings);
        if (bindings.size() != count)
            repairs.insert(it.key(), shortcuts::shortcutBindingsToJson(bindings));
    }
    return repairs;
}

CanvasShortcutBindings canvasShortcutBindings() {
    CanvasShortcutBindings result;
    const ScreenshotShortcutSettings screenshot;
    shortcuts::LocalShortcutOwners history;
    for (const auto& command : shortcuts::screenshotShortcuts) {
        if (!command.targetsWindow(shortcuts::ShortcutTarget::Canvas))
            continue;
        const auto id = command.id.toString();
        const auto bindings = screenshot.shortcuts(id);
        result.history.insert(id, bindings);
        for (const auto& chord : shortcuts::resolveShortcuts(bindings))
            history.add(command.key(), chord);
    }

    // Keep explicit legacy assignments in storage. A blocked or declined history command
    // must never reach Reset, even when the host's history guard rejects the key press.
    result.drawing = DrawingShortcutSettings().allShortcuts();
    for (auto it = result.drawing.begin(); it != result.drawing.end(); ++it)
        history.removeConflicts(drawingShortcutKey(it.key()), it.value());
    return result;
}

PinnedEditorShortcutBindings pinnedEditorShortcuts() {
    // Older profiles can explicitly bind Resize window and an editor command to the same
    // exclusive chord. Keep Resize's original priority even when it cannot activate.
    shortcuts::LocalShortcutOwners resize;
    const auto key = shortcuts::pinnedResizeKey.toString();
    for (const auto& chord : shortcuts::resolveShortcuts(shortcutValue(key)))
        resize.add(key, chord);

    PinnedEditorShortcutBindings result;
    result.canvas = canvasShortcutBindings();
    const ScreenshotShortcutSettings screenshot;
    for (const auto& command : shortcuts::screenshotShortcuts) {
        if (command.targetsWindow(shortcuts::ShortcutTarget::PinnedEditor)) {
            const auto id = command.id.toString();
            result.actions.insert(id, screenshot.shortcuts(id));
        }
    }

    const auto filter = [&resize](shortcuts::ShortcutBindingMap& bindings, auto keyFor) {
        for (auto it = bindings.begin(); it != bindings.end(); ++it)
            resize.removeConflicts(keyFor(it.key()), it.value());
    };
    filter(result.canvas.history, screenshotShortcutKey);
    filter(result.canvas.drawing, drawingShortcutKey);
    filter(result.actions, screenshotShortcutKey);
    return result;
}

PinnedShortcutBindings PinToScreenShortcutSettings::activeShortcuts(PinnedShortcutMode mode) const {
    PinnedShortcutBindings result;
    auto& window = result.window;
    const bool playback = mode == PinnedShortcutMode::Playback;
    const auto target = playback ? shortcuts::ShortcutTarget::PinnedPlayback
                                 : shortcuts::ShortcutTarget::PinnedWindow;
    // Inactive contexts cannot claim a chord, even as a disabled command.
    for (const auto& id : pinToScreenShortcutActionIds()) {
        if ((playback && shortcuts::isPinnedStillImageShortcut(id)) ||
            (!playback && shortcuts::isPinnedPlaybackShortcut(id)) ||
            (mode != PinnedShortcutMode::Edit && id == u"resize_window"))
            continue;
        window.insert(id, shortcutValue(QStringLiteral("pin_to_screen_shortcuts/") + id));
    }
    // A dedicated pin command takes precedence over OCR in older configurations
    // that explicitly assigned the same chord to both.
    shortcuts::LocalShortcutOwners pinned;
    for (auto it = window.cbegin(); it != window.cend(); ++it) {
        const auto key = pinToScreenShortcutKey(it.key());
        for (const auto& chord : shortcuts::resolveShortcuts(it.value()))
            pinned.add(key, chord);
    }
    const ScreenshotShortcutSettings screenshot;
    for (const auto& action : shortcuts::screenshotShortcuts) {
        if (!action.targetsWindow(target))
            continue;
        const auto id = action.id.toString();
        auto bindings = screenshot.shortcuts(id);
        if (action.pinConflict == shortcuts::PinConflict::PreferPin)
            pinned.removeConflicts(action.key(), bindings);
        window.insert(id, std::move(bindings));
    }
    if (mode != PinnedShortcutMode::Edit)
        return result;

    // During annotation, only exclusive chords owned by the editor are
    // withdrawn from pin commands. Keep other aliases and ordinary priority fallback.
    QSet<shortcuts::ResolvedShortcut> claimed;
    const auto claim = [&claimed](const shortcuts::ShortcutBindingList& bindings) {
        for (const auto& chord : shortcuts::resolveShortcuts(bindings)) {
            if (shortcuts::isExclusiveCanvasShortcut(chord))
                claimed.insert(chord);
        }
    };
    result.editor = pinnedEditorShortcuts();
    const auto& editor = result.editor;
    for (const auto& bindings : editor.canvas.history)
        claim(bindings);
    for (const auto& bindings : editor.canvas.drawing)
        claim(bindings);
    for (const auto& bindings : editor.actions)
        claim(bindings);
    if (!claimed.isEmpty()) {
        for (auto& bindings : window) {
            bindings.removeIf([&](const auto& binding) {
                return claimed.contains(shortcuts::resolveShortcut(binding));
            });
        }
    }
    return result;
}

shortcuts::ShortcutBindingList
PinToScreenShortcutSettings::shortcuts(const QString& actionId) const {
    const QString key = pinToScreenShortcutKey(actionId);
    return key.isEmpty() ? shortcuts::ShortcutBindingList{} : shortcutValue(key);
}

bool PinToScreenShortcutSettings::setShortcuts(
    const QString& actionId, const shortcuts::ShortcutBindingList& bindings) const {
    const QString key = pinToScreenShortcutKey(actionId);
    return !key.isEmpty() &&
           setLocalShortcutValuesAtomic({{key, shortcuts::shortcutBindingsToJson(bindings)}});
}

shortcuts::ShortcutBindingMap PinToScreenShortcutSettings::allShortcuts() const {
    shortcuts::ShortcutBindingMap result;
    for (const QString& actionId : pinToScreenShortcutActionIds()) {
        result.insert(actionId,
                      shortcutValue(QStringLiteral("pin_to_screen_shortcuts/") + actionId));
    }
    return result;
}

bool PinToScreenShortcutSettings::setAllShortcutsAtomic(
    const shortcuts::ShortcutBindingMap& shortcutsByAction) const {
    return setAllLocalShortcutsAtomic(QStringLiteral("pin_to_screen_shortcuts/"),
                                      pinToScreenShortcutActionIds(), shortcutsByAction);
}

QVector<RecordingAreaHistoryEntry> RecordingAreaHistorySettings::entries() const {
    QVector<RecordingAreaHistoryEntry> result;
    for (const auto& value :
         cache().value(QStringLiteral("screen_recording/area_history")).toArray()) {
        const auto object = value.toObject();
        result.append({QRect(object.value(QStringLiteral("x")).toInt(),
                             object.value(QStringLiteral("y")).toInt(),
                             object.value(QStringLiteral("width")).toInt(),
                             object.value(QStringLiteral("height")).toInt()),
                       object.value(QStringLiteral("coordinate_space")).toString()});
    }
    return result;
}

bool RecordingAreaHistorySettings::append(const QRect& rectangle) const {
    return append(cache(), rectangle);
}

bool RecordingAreaHistorySettings::append(ConfigurationStore& configuration,
                                          const QRect& rectangle) {
    const auto entry = recordingAreaToJson({rectangle, recordingAreaCoordinateSpace()});
    if (normalizeRecordingAreaHistory(QJsonArray{entry}).value.toArray().isEmpty())
        return false;
    bool conflict = false;
    do {
        const bool saved = configuration.mutateIfRevision(
            configuration.revision(),
            [&] {
                const auto key = QStringLiteral("screen_recording/area_history");
                auto history = configuration.value(key).toArray();
                history.append(entry);
                return configuration.setValue(key, history);
            },
            &conflict);
        if (!conflict)
            return saved;
    } while (conflict);
    return false;
}

shortcuts::ShortcutBindingList
ScreenRecordingShortcutSettings::shortcuts(const QString& actionId) const {
    const QString key = screenRecordingShortcutKey(actionId);
    return key.isEmpty() ? shortcuts::ShortcutBindingList{} : shortcutValue(key);
}

bool ScreenRecordingShortcutSettings::setShortcuts(
    const QString& actionId, const shortcuts::ShortcutBindingList& bindings) const {
    const QString key = screenRecordingShortcutKey(actionId);
    return !key.isEmpty() &&
           setLocalShortcutValuesAtomic({{key, shortcuts::shortcutBindingsToJson(bindings)}});
}

shortcuts::ShortcutBindingMap ScreenRecordingShortcutSettings::allShortcuts() const {
    shortcuts::ShortcutBindingMap result;
    for (const QString& actionId : screenRecordingShortcutActionIds()) {
        result.insert(actionId,
                      shortcutValue(QStringLiteral("screen_recording_shortcuts/") + actionId));
    }
    return result;
}

bool ScreenRecordingShortcutSettings::setAllShortcutsAtomic(
    const shortcuts::ShortcutBindingMap& shortcutsByAction) const {
    return setAllLocalShortcutsAtomic(QStringLiteral("screen_recording_shortcuts/"),
                                      screenRecordingShortcutActionIds(), shortcutsByAction);
}

QString ScreenshotUiSettings::toolbarSize() const {
    return cache().value(QStringLiteral("screenshot_ui/toolbar_size")).toString();
}

bool ScreenshotUiSettings::setToolbarSize(const QString& size) const {
    return cache().setValue(QStringLiteral("screenshot_ui/toolbar_size"), size);
}

QString ScreenshotUiSettings::toolbarTooltipDelay() const {
    return cache().value(QStringLiteral("screenshot_ui/toolbar_tooltip_delay")).toString();
}

bool ScreenshotUiSettings::setToolbarTooltipDelay(const QString& delay) const {
    return cache().setValue(QStringLiteral("screenshot_ui/toolbar_tooltip_delay"), delay);
}

SelectionTransitionAnimation ScreenshotUiSettings::selectionTransitionAnimation() const {
    return static_cast<SelectionTransitionAnimation>(
        cache().value(QStringLiteral("screenshot_ui/selection_transition_animation")).toInt());
}

bool ScreenshotUiSettings::setSelectionTransitionAnimation(
    SelectionTransitionAnimation animation) const {
    return cache().setValue(QStringLiteral("screenshot_ui/selection_transition_animation"),
                            static_cast<int>(animation));
}

QString ScreenshotUiSettings::selectionDisplayUnit() const {
    return cache().value(QStringLiteral("screenshot_ui/selection_display_unit")).toString();
}

bool ScreenshotUiSettings::setSelectionDisplayUnit(const QString& unit) const {
    return cache().setValue(QStringLiteral("screenshot_ui/selection_display_unit"), unit);
}

bool ScreenshotUiSettings::selectionToolbarHidden() const {
    return cache().value(QStringLiteral("screenshot_ui/selection_toolbar_hidden")).toBool();
}

bool ScreenshotUiSettings::setSelectionToolbarHidden(bool hidden) const {
    return cache().setValue(QStringLiteral("screenshot_ui/selection_toolbar_hidden"), hidden);
}

QString ScreenshotUiSettings::colorPickerDisplayMode() const {
    return cache().value(QStringLiteral("screenshot_ui/color_picker_display_mode")).toString();
}

bool ScreenshotUiSettings::setColorPickerDisplayMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("screenshot_ui/color_picker_display_mode"), mode);
}

QString ScreenshotUiSettings::colorPickerCoordinateMode() const {
    return cache().value(QStringLiteral("screenshot_ui/color_picker_coordinate_mode")).toString();
}

bool ScreenshotUiSettings::setColorPickerCoordinateMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("screenshot_ui/color_picker_coordinate_mode"), mode);
}

QString ScreenshotUiSettings::colorPickerFormat() const {
    return cache().value(QStringLiteral("screenshot_ui/color_picker_format")).toString();
}

bool ScreenshotUiSettings::setColorPickerFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screenshot_ui/color_picker_format"), format);
}

QColor ScreenshotUiSettings::selectionBorderColor() const {
    return colorValue(QStringLiteral("screenshot_ui/selection_border_color"));
}

bool ScreenshotUiSettings::setSelectionBorderColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/selection_border_color"), color);
}

QColor ScreenshotUiSettings::selectionMaskColor() const {
    return colorValue(QStringLiteral("screenshot_ui/selection_mask_color"));
}

bool ScreenshotUiSettings::setSelectionMaskColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/selection_mask_color"), color);
}

int ScreenshotUiSettings::shortcutHintOpacity() const {
    return cache().value(QStringLiteral("screenshot_ui/shortcut_hint_opacity")).toInt();
}

bool ScreenshotUiSettings::setShortcutHintOpacity(int opacity) const {
    return cache().setValue(QStringLiteral("screenshot_ui/shortcut_hint_opacity"), opacity);
}

bool ScreenshotUiSettings::screenshotAreaTypeHintEnabled() const {
    return cache().value(QStringLiteral("screenshot_ui/area_type_hint_enabled")).toBool();
}

bool ScreenshotUiSettings::setScreenshotAreaTypeHintEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot_ui/area_type_hint_enabled"), enabled);
}

bool ScreenshotUiSettings::showGuidesByDefault() const {
    return cache().value(QStringLiteral("screenshot_ui/show_guides_by_default")).toBool();
}

bool ScreenshotUiSettings::setShowGuidesByDefault(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot_ui/show_guides_by_default"), enabled);
}

bool ScreenshotUiSettings::adaptiveGuideColors() const {
    return cache().value(QStringLiteral("screenshot_ui/adaptive_guide_colors")).toBool();
}

bool ScreenshotUiSettings::setAdaptiveGuideColors(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot_ui/adaptive_guide_colors"), enabled);
}

QColor ScreenshotUiSettings::cursorGuideLineColor() const {
    return colorValue(QStringLiteral("screenshot_ui/cursor_guide_line_color"));
}

bool ScreenshotUiSettings::setCursorGuideLineColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/cursor_guide_line_color"), color);
}

QColor ScreenshotUiSettings::selectionCenterGuideLineColor() const {
    return colorValue(QStringLiteral("screenshot_ui/selection_center_guide_line_color"));
}

bool ScreenshotUiSettings::setSelectionCenterGuideLineColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/selection_center_guide_line_color"), color);
}

QColor ScreenshotUiSettings::selectionGridGuideLineColor() const {
    return colorValue(QStringLiteral("screenshot_ui/selection_grid_guide_line_color"));
}

bool ScreenshotUiSettings::setSelectionGridGuideLineColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/selection_grid_guide_line_color"), color);
}

QColor ScreenshotUiSettings::monitorCenterGuideLineColor() const {
    return colorValue(QStringLiteral("screenshot_ui/monitor_center_guide_line_color"));
}

bool ScreenshotUiSettings::setMonitorCenterGuideLineColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/monitor_center_guide_line_color"), color);
}

QColor ScreenshotUiSettings::colorPickerCenterGuideLineColor() const {
    return colorValue(QStringLiteral("screenshot_ui/color_picker_center_guide_line_color"));
}

bool ScreenshotUiSettings::setColorPickerCenterGuideLineColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screenshot_ui/color_picker_center_guide_line_color"),
                         color);
}

bool ScreenshotUiSettings::showEditSelectionToolbar() const {
    return cache().value(QStringLiteral("screenshot_ui/show_edit_selection_toolbar")).toBool();
}

bool ScreenshotUiSettings::setShowEditSelectionToolbar(bool show) const {
    return cache().setValue(QStringLiteral("screenshot_ui/show_edit_selection_toolbar"), show);
}

bool RecordingSettings::microphoneEnabled() const {
    return cache().value(QStringLiteral("screen_recording/enable_microphone")).toBool();
}

bool RecordingSettings::setMicrophoneEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/enable_microphone"), enabled);
}

bool RecordingSettings::systemAudioEnabled() const {
    return cache().value(QStringLiteral("screen_recording/enable_system_audio")).toBool();
}

bool RecordingSettings::setSystemAudioEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/enable_system_audio"), enabled);
}

int RecordingSettings::microphoneGainDb() const {
    return cache().value(QStringLiteral("screen_recording/microphone_gain_db")).toInt();
}

bool RecordingSettings::setMicrophoneGainDb(int gainDb) const {
    return cache().setValue(QStringLiteral("screen_recording/microphone_gain_db"), gainDb);
}

int RecordingSettings::systemAudioGainDb() const {
    return cache().value(QStringLiteral("screen_recording/system_audio_gain_db")).toInt();
}

bool RecordingSettings::setSystemAudioGainDb(int gainDb) const {
    return cache().setValue(QStringLiteral("screen_recording/system_audio_gain_db"), gainDb);
}

QString RecordingSettings::screenRecordingClarity() const {
    return cache().value(QStringLiteral("screen_recording/clarity")).toString();
}

bool RecordingSettings::setScreenRecordingClarity(const QString& clarity) const {
    return cache().setValue(QStringLiteral("screen_recording/clarity"), clarity);
}

int RecordingSettings::frameRate() const {
    return cache().value(QStringLiteral("screen_recording/frame_rate")).toInt();
}

bool RecordingSettings::setFrameRate(int frameRate) const {
    return cache().setValue(QStringLiteral("screen_recording/frame_rate"), frameRate);
}

int RecordingSettings::mouseEffectsFrameRate() const {
    return cache().value(QStringLiteral("screen_recording/mouse_effects_frame_rate")).toInt();
}

bool RecordingSettings::setMouseEffectsFrameRate(int frameRate) const {
    return cache().setValue(QStringLiteral("screen_recording/mouse_effects_frame_rate"), frameRate);
}

QString RecordingSettings::animatedImageClarity() const {
    return cache().value(QStringLiteral("screen_recording/animated_image_clarity")).toString();
}

bool RecordingSettings::setAnimatedImageClarity(const QString& clarity) const {
    return cache().setValue(QStringLiteral("screen_recording/animated_image_clarity"), clarity);
}

int RecordingSettings::animatedImageFrameRate() const {
    return cache().value(QStringLiteral("screen_recording/animated_image_frame_rate")).toInt();
}

bool RecordingSettings::setAnimatedImageFrameRate(int frameRate) const {
    return cache().setValue(QStringLiteral("screen_recording/animated_image_frame_rate"),
                            frameRate);
}

bool RecordingSettings::separateAudioTracks() const {
    return cache().value(QStringLiteral("screen_recording/separate_audio_tracks")).toBool();
}

bool RecordingSettings::setSeparateAudioTracks(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/separate_audio_tracks"), enabled);
}

QString RecordingSettings::apiMode() const {
    return cache().value(QStringLiteral("screen_recording/api_mode")).toString();
}

bool RecordingSettings::setApiMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("screen_recording/api_mode"), mode);
}

bool RecordingSettings::loopAnimatedImages() const {
    return cache().value(QStringLiteral("screen_recording/loop_animated_images")).toBool();
}

bool RecordingSettings::setLoopAnimatedImages(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/loop_animated_images"), enabled);
}

QString RecordingSettings::outputFormat() const {
    return cache().value(QStringLiteral("screen_recording/output_format")).toString();
}

bool RecordingSettings::setOutputFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screen_recording/output_format"), format);
}

QString RecordingSettings::lastTrimExportFormat() const {
    return cache().value(QStringLiteral("screen_recording/last_trim_export_format")).toString();
}

bool RecordingSettings::setLastTrimExportFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screen_recording/last_trim_export_format"), format);
}

bool RecordingSettings::postProcessingEnabled() const {
    return cache().value(QStringLiteral("screen_recording/post_processing_enabled")).toBool();
}
bool RecordingSettings::setPostProcessingEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/post_processing_enabled"), enabled);
}
QString RecordingSettings::postProcessingEffect() const {
    return cache().value(QStringLiteral("screen_recording/post_processing_effect")).toString();
}
bool RecordingSettings::setPostProcessingEffect(const QString& effect) const {
    return cache().setValue(QStringLiteral("screen_recording/post_processing_effect"), effect);
}
int RecordingSettings::progressBarSize() const {
    return cache().value(QStringLiteral("screen_recording/progress_bar_size")).toInt();
}
bool RecordingSettings::setProgressBarSize(int size) const {
    return cache().setValue(QStringLiteral("screen_recording/progress_bar_size"), size);
}
QColor RecordingSettings::progressBarColor() const {
    return colorValue(QStringLiteral("screen_recording/progress_bar_color"));
}
bool RecordingSettings::setProgressBarColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/progress_bar_color"), color);
}

int RecordingSettings::mouseTrailDurationMs() const {
    return cache().value(QStringLiteral("screen_recording/mouse_trail_duration_ms")).toInt();
}

bool RecordingSettings::setMouseTrailDurationMs(int duration) const {
    return cache().setValue(QStringLiteral("screen_recording/mouse_trail_duration_ms"), duration);
}

int RecordingSettings::startDelaySeconds() const {
    return cache().value(QStringLiteral("screen_recording/start_delay_seconds")).toInt();
}

bool RecordingSettings::setStartDelaySeconds(int seconds) const {
    return cache().setValue(QStringLiteral("screen_recording/start_delay_seconds"), seconds);
}

int RecordingSettings::keyboardSize() const {
    return cache().value(QStringLiteral("screen_recording/keyboard_size")).toInt();
}

bool RecordingSettings::setKeyboardSize(int size) const {
    return cache().setValue(QStringLiteral("screen_recording/keyboard_size"), size);
}

QColor RecordingSettings::keyboardBackgroundColor() const {
    return colorValue(QStringLiteral("screen_recording/keyboard_background_color"));
}

bool RecordingSettings::setKeyboardBackgroundColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/keyboard_background_color"), color);
}

QColor RecordingSettings::keyboardForegroundColor() const {
    return colorValue(QStringLiteral("screen_recording/keyboard_foreground_color"));
}

bool RecordingSettings::setKeyboardForegroundColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/keyboard_foreground_color"), color);
}

QColor RecordingSettings::mouseTrailColor() const {
    return colorValue(QStringLiteral("screen_recording/mouse_trail_color"));
}

bool RecordingSettings::setMouseTrailColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/mouse_trail_color"), color);
}

QColor RecordingSettings::mouseClickColor() const {
    return colorValue(QStringLiteral("screen_recording/mouse_click_color"));
}

bool RecordingSettings::setMouseClickColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/mouse_click_color"), color);
}

bool RecordingSettings::followMouse() const {
    return cache().value(QStringLiteral("screen_recording/follow_mouse")).toBool();
}
bool RecordingSettings::setFollowMouse(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/follow_mouse"), enabled);
}
bool RecordingSettings::followMouseSmoothMovement() const {
    return cache().value(QStringLiteral("screen_recording/follow_mouse_smooth_movement")).toBool();
}
bool RecordingSettings::setFollowMouseSmoothMovement(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/follow_mouse_smooth_movement"),
                            enabled);
}
bool RecordingSettings::followMouseReduceJitter() const {
    return cache().value(QStringLiteral("screen_recording/follow_mouse_reduce_jitter")).toBool();
}
bool RecordingSettings::setFollowMouseReduceJitter(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/follow_mouse_reduce_jitter"), enabled);
}
bool RecordingSettings::followMouseOptimizeFullScreen() const {
    return cache()
        .value(QStringLiteral("screen_recording/follow_mouse_optimize_full_screen"))
        .toBool();
}
bool RecordingSettings::setFollowMouseOptimizeFullScreen(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/follow_mouse_optimize_full_screen"),
                            enabled);
}

bool RecordingSettings::webcamEnabled() const {
    return cache().value(QStringLiteral("screen_recording/enable_webcam")).toBool();
}
bool RecordingSettings::setWebcamEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/enable_webcam"), enabled);
}

int RecordingSettings::webcamSize() const {
    return cache().value(QStringLiteral("screen_recording/webcam_size")).toInt();
}
bool RecordingSettings::setWebcamSize(int size) const {
    return cache().setValue(QStringLiteral("screen_recording/webcam_size"), size);
}
int RecordingSettings::webcamFrameRate() const {
    return cache().value(QStringLiteral("screen_recording/webcam_frame_rate")).toInt();
}
bool RecordingSettings::setWebcamFrameRate(int fps) const {
    return cache().setValue(QStringLiteral("screen_recording/webcam_frame_rate"), fps);
}

int RecordingSettings::webcamOffsetLeft() const {
    return cache().value(QStringLiteral("screen_recording/webcam_offset_left")).toInt();
}
int RecordingSettings::webcamOffsetBottom() const {
    return cache().value(QStringLiteral("screen_recording/webcam_offset_bottom")).toInt();
}
bool RecordingSettings::setWebcamLayout(int size, const QPoint& offset) const {
    return cache().setValues(
        {{QStringLiteral("screen_recording/webcam_size"), size},
         {QStringLiteral("screen_recording/webcam_offset_left"), offset.x()},
         {QStringLiteral("screen_recording/webcam_offset_bottom"), offset.y()}});
}

QString RecordingSettings::webcamShape() const {
    return cache().value(QStringLiteral("screen_recording/webcam_shape")).toString();
}

int RecordingSettings::webcamOrientation() const {
    return cache().value(QStringLiteral("screen_recording/webcam_orientation")).toInt();
}

bool RecordingSettings::setWebcamOrientation(int orientation) const {
    return cache().setValue(QStringLiteral("screen_recording/webcam_orientation"), orientation);
}
bool RecordingSettings::setWebcamShape(const QString& shape) const {
    return cache().setValue(QStringLiteral("screen_recording/webcam_shape"), shape);
}

bool RecordingSettings::recordNumberKeys() const {
    return cache().value(QStringLiteral("screen_recording/record_number_keys")).toBool();
}

bool RecordingSettings::setRecordNumberKeys(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/record_number_keys"), enabled);
}

bool RecordingSettings::recordLettersAndSymbols() const {
    return cache().value(QStringLiteral("screen_recording/record_letters_and_symbols")).toBool();
}

bool RecordingSettings::setRecordLettersAndSymbols(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/record_letters_and_symbols"), enabled);
}

bool RecordingSettings::recordControlKeys() const {
    return cache().value(QStringLiteral("screen_recording/record_control_keys")).toBool();
}

bool RecordingSettings::setRecordControlKeys(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/record_control_keys"), enabled);
}

bool RecordingSettings::preserveKeyboardShortcuts() const {
    return cache().value(QStringLiteral("screen_recording/preserve_keyboard_shortcuts")).toBool();
}

bool RecordingSettings::setPreserveKeyboardShortcuts(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/preserve_keyboard_shortcuts"),
                            enabled);
}

bool RecordingSettings::mergeConsecutiveText() const {
    return cache().value(QStringLiteral("screen_recording/merge_consecutive_text")).toBool();
}

bool RecordingSettings::setMergeConsecutiveText(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/merge_consecutive_text"), enabled);
}

bool RecordingSettings::showKeyboard() const {
    return cache().value(QStringLiteral("screen_recording/show_keyboard")).toBool();
}

bool RecordingSettings::setShowKeyboard(bool show) const {
    return cache().setValue(QStringLiteral("screen_recording/show_keyboard"), show);
}

bool RecordingSettings::mouseHighlightEnabled() const {
    return cache().value(QStringLiteral("screen_recording/mouse_highlight_enabled")).toBool();
}
bool RecordingSettings::setMouseHighlightEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/mouse_highlight_enabled"), enabled);
}
bool RecordingSettings::recordMouseClicks() const {
    return cache().value(QStringLiteral("screen_recording/record_mouse_clicks")).toBool();
}
bool RecordingSettings::recordMouseScrolling() const {
    return cache().value(QStringLiteral("screen_recording/record_mouse_scrolling")).toBool();
}
bool RecordingSettings::setRecordMouseClicks(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/record_mouse_clicks"), enabled);
}
bool RecordingSettings::setRecordMouseScrolling(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/record_mouse_scrolling"), enabled);
}
QColor RecordingSettings::mouseHighlightColor() const {
    return colorValue(QStringLiteral("screen_recording/mouse_highlight_color"));
}
bool RecordingSettings::setMouseHighlightColor(const QColor& color) const {
    return setColorValue(QStringLiteral("screen_recording/mouse_highlight_color"), color);
}

int RecordingSettings::mouseHighlightRadius() const {
    return cache().value(QStringLiteral("screen_recording/mouse_highlight_radius")).toInt();
}

bool RecordingSettings::setMouseHighlightRadius(int radius) const {
    return cache().setValue(QStringLiteral("screen_recording/mouse_highlight_radius"), radius);
}

bool RecordingSettings::showCursor() const {
    return cache().value(QStringLiteral("screen_recording/show_cursor")).toBool();
}

bool RecordingSettings::setShowCursor(bool show) const {
    return cache().setValue(QStringLiteral("screen_recording/show_cursor"), show);
}

QString RecordingSettings::encoder() const {
    return cache().value(QStringLiteral("screen_recording/encoder")).toString();
}

bool RecordingSettings::setEncoder(const QString& encoder) const {
    return cache().setValue(QStringLiteral("screen_recording/encoder"), encoder);
}

QString RecordingSettings::microphoneDeviceId() const {
    return cache().value(QStringLiteral("screen_recording/microphone_device_id")).toString();
}

bool RecordingSettings::setMicrophoneDeviceId(const QString& id) const {
    return cache().setValue(QStringLiteral("screen_recording/microphone_device_id"), id);
}

QString RecordingSettings::microphoneNoiseReduction() const {
    return cache().value(QStringLiteral("screen_recording/microphone_noise_reduction")).toString();
}

bool RecordingSettings::setMicrophoneNoiseReduction(const QString& level) const {
    return cache().setValue(QStringLiteral("screen_recording/microphone_noise_reduction"), level);
}

QString RecordingSettings::audioQuality() const {
    return cache().value(QStringLiteral("screen_recording/audio_quality")).toString();
}

bool RecordingSettings::setAudioQuality(const QString& quality) const {
    return cache().setValue(QStringLiteral("screen_recording/audio_quality"), quality);
}

int RecordingSettings::videoQuality() const {
    return cache().value(QStringLiteral("screen_recording/video_quality")).toInt();
}

bool RecordingSettings::setVideoQuality(int quality) const {
    return cache().setValue(QStringLiteral("screen_recording/video_quality"), quality);
}

QString RecordingSettings::encodingPreset() const {
    return cache().value(QStringLiteral("screen_recording/encoding_preset")).toString();
}

bool RecordingSettings::setEncodingPreset(const QString& preset) const {
    return cache().setValue(QStringLiteral("screen_recording/encoding_preset"), preset);
}

QString RecordingSettings::exportEncodingPreset() const {
    return cache().value(QStringLiteral("screen_recording/export_encoding_preset")).toString();
}

bool RecordingSettings::setExportEncodingPreset(const QString& preset) const {
    return cache().setValue(QStringLiteral("screen_recording/export_encoding_preset"), preset);
}

bool RecordingSettings::captureToolbarInRecording() const {
    return cache().value(QStringLiteral("screen_recording/capture_toolbar_in_recording")).toBool();
}

bool RecordingSettings::setCaptureToolbarInRecording(bool capture) const {
    return cache().setValue(QStringLiteral("screen_recording/capture_toolbar_in_recording"),
                            capture);
}

bool RecordingSettings::autoHideToolbar() const {
    return cache().value(QStringLiteral("screen_recording/auto_hide_toolbar")).toBool();
}

bool RecordingSettings::setAutoHideToolbar(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/auto_hide_toolbar"), enabled);
}

bool RecordingSettings::showStatusPrompts() const {
    return cache().value(QStringLiteral("screen_recording/show_status_prompts")).toBool();
}

bool RecordingSettings::setShowStatusPrompts(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/show_status_prompts"), enabled);
}

bool RecordingSettings::autoExitAfterRecordingEnds() const {
    return cache()
        .value(QStringLiteral("screen_recording/auto_exit_after_recording_ends"))
        .toBool();
}

bool RecordingSettings::setAutoExitAfterRecordingEnds(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/auto_exit_after_recording_ends"),
                            enabled);
}

bool RecordingSettings::notifyAfterExportCompletes() const {
    return cache().value(QStringLiteral("screen_recording/notify_after_export_completes")).toBool();
}

bool RecordingSettings::setNotifyAfterExportCompletes(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/notify_after_export_completes"),
                            enabled);
}

bool RecordingSettings::deleteFilesOnRecordingClose() const {
    return cache()
        .value(QStringLiteral("screen_recording/delete_files_on_recording_close"))
        .toBool();
}

bool RecordingSettings::setDeleteFilesOnRecordingClose(bool enabled) const {
    return cache().setValue(QStringLiteral("screen_recording/delete_files_on_recording_close"),
                            enabled);
}

QString RecordingSettings::videoSaveDirectory() const {
    return cache().value(QStringLiteral("screen_recording/video_save_directory")).toString();
}

bool RecordingSettings::setVideoSaveDirectory(const QString& directory) const {
    return cache().setValue(QStringLiteral("screen_recording/video_save_directory"), directory);
}

QString RecordingSettings::videoFilenameFormat() const {
    return cache().value(QStringLiteral("screen_recording/video_filename_format")).toString();
}

bool RecordingSettings::setVideoFilenameFormat(const QString& format) const {
    return cache().setValue(QStringLiteral("screen_recording/video_filename_format"), format);
}

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
QString ScreenshotToolbarSettings::tableQrTool() const {
    return cache().value(QStringLiteral("screenshot_toolbar/table_qr_tool")).toString();
}

bool ScreenshotToolbarSettings::setTableQrTool(const QString& tool) const {
    return cache().setValue(QStringLiteral("screenshot_toolbar/table_qr_tool"), tool);
}

#endif
QString ScreenshotToolbarSettings::lastFilterTool() const {
    return cache().value(QStringLiteral("screenshot_toolbar/last_filter_tool")).toString();
}

bool ScreenshotToolbarSettings::setLastFilterTool(const QString& tool) const {
    return cache().setValue(QStringLiteral("screenshot_toolbar/last_filter_tool"), tool);
}

QString ScreenshotToolbarSettings::lastEraserTool() const {
    return cache().value(QStringLiteral("screenshot_toolbar/last_eraser_tool")).toString();
}

bool ScreenshotToolbarSettings::setLastEraserTool(const QString& tool) const {
    return cache().setValue(QStringLiteral("screenshot_toolbar/last_eraser_tool"), tool);
}

QString ScreenshotToolbarSettings::lastHighlightTool() const {
    return cache().value(QStringLiteral("screenshot_toolbar/last_highlight_tool")).toString();
}

bool ScreenshotToolbarSettings::setLastHighlightTool(const QString& tool) const {
    return cache().setValue(QStringLiteral("screenshot_toolbar/last_highlight_tool"), tool);
}

bool FloatingToolbarSettings::enabled() const {
    return cache().value(QStringLiteral("floating_toolbar/enabled")).toBool();
}

bool FloatingToolbarSettings::setEnabled(bool value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/enabled"), value);
}

QString FloatingToolbarSettings::dropBehavior() const {
    return cache().value(QStringLiteral("floating_toolbar/drop_behavior")).toString();
}

bool FloatingToolbarSettings::setDropBehavior(const QString& value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/drop_behavior"), value);
}

bool FloatingToolbarSettings::hideInFullscreen() const {
    return cache().value(QStringLiteral("floating_toolbar/hide_in_fullscreen")).toBool();
}

bool FloatingToolbarSettings::setHideInFullscreen(bool value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/hide_in_fullscreen"), value);
}

bool FloatingToolbarSettings::hideDuringCapture() const {
    return cache().value(QStringLiteral("floating_toolbar/hide_during_capture")).toBool();
}

bool FloatingToolbarSettings::setHideDuringCapture(bool value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/hide_during_capture"), value);
}

int FloatingToolbarSettings::opacity() const {
    return cache().value(QStringLiteral("floating_toolbar/opacity")).toInt();
}

bool FloatingToolbarSettings::setOpacity(int value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/opacity"), value);
}

bool FloatingToolbarSettings::toolbarMode() const {
    return cache().value(QStringLiteral("floating_toolbar/mode")).toString() ==
           QStringLiteral("toolbar");
}
bool FloatingToolbarSettings::setToolbarMode(bool value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/mode"),
                            value ? QStringLiteral("toolbar") : QStringLiteral("icon"));
}
QJsonObject FloatingToolbarSettings::placement() const {
    return cache().value(QStringLiteral("floating_toolbar/placement")).toObject();
}
bool FloatingToolbarSettings::setPlacement(const QJsonObject& value) const {
    return cache().setValue(QStringLiteral("floating_toolbar/placement"), value);
}

QString ScreenshotToolbarSettings::lastDrawingTool() const {
    return cache().value(QStringLiteral("screenshot_toolbar/last_drawing_tool")).toString();
}

bool ScreenshotToolbarSettings::setLastDrawingTool(const QString& tool) const {
    return cache().setValue(QStringLiteral("screenshot_toolbar/last_drawing_tool"), tool);
}

ScreenshotToolbarLayout ScreenshotToolbarSettings::layout(ScreenshotToolbarLayoutKind kind) const {
    return toolbar::fromJson(cache().value(toolbar::key(kind)).toObject());
}

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
QString ScreenshotRecognitionModelSettings::tableModel() const {
    return cache().value(QStringLiteral("screenshot_table/model")).toString();
}

bool ScreenshotRecognitionModelSettings::setTableModel(const QString& model) const {
    return cache().setValue(QStringLiteral("screenshot_table/model"), model);
}
#endif

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
QString ScreenshotRecognitionModelSettings::latexModel() const {
    return cache().value(QStringLiteral("screenshot_latex/model")).toString();
}

bool ScreenshotRecognitionModelSettings::setLatexModel(const QString& model) const {
    return cache().setValue(QStringLiteral("screenshot_latex/model"), model);
}
#endif

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
QString ScreenshotImageConversionSettings::visionModel() const {
    return cache().value(QStringLiteral("screenshot_conversion/vision_model")).toString();
}
#endif

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
bool ScreenshotImageConversionSettings::setVisionModel(const QString& model) const {
    return cache().setValue(QStringLiteral("screenshot_conversion/vision_model"), model.trimmed());
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ScreenshotTranslationSettings::originalImageTranslationEnabled() const {
    return cache()
        .value(QStringLiteral("screenshot_translation/original_image_translation"))
        .toBool();
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ScreenshotTranslationSettings::setOriginalImageTranslationEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("screenshot_translation/original_image_translation"),
                            enabled);
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ScreenshotTranslationSettings::copyTranslationResultsAsImage() const {
    return cache()
        .value(QStringLiteral("screenshot_translation/copy_translation_results_as_image"))
        .toBool();
}

bool ScreenshotTranslationSettings::setCopyTranslationResultsAsImage(bool enabled) const {
    return cache().setValue(
        QStringLiteral("screenshot_translation/copy_translation_results_as_image"), enabled);
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
ScreenshotTranslationConfiguration ScreenshotTranslationSettings::configuration() const {
    return {
        cache().value(QStringLiteral("screenshot_translation/source_language")).toString(),
        cache().value(QStringLiteral("screenshot_translation/target_language")).toString(),
        cache().value(QStringLiteral("screenshot_translation/model")).toString(),
        layoutProcessing(),
        cache()
            .value(QStringLiteral("screenshot_translation/secondary_target_language"))
            .toString(),
        cache()
            .value(QStringLiteral("screenshot_translation/language_detection_confidence_threshold"))
            .toInt()};
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
QString ScreenshotTranslationSettings::layoutProcessing() const {
    return cache().value(QStringLiteral("screenshot_translation/layout_processing")).toString();
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ScreenshotTranslationSettings::setLayoutProcessing(const QString& mode) const {
    return cache().setValue(QStringLiteral("screenshot_translation/layout_processing"), mode);
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
bool ScreenshotTranslationSettings::setConfiguration(
    const ScreenshotTranslationConfiguration& configuration) const {
    return cache().setValues({
        {QStringLiteral("screenshot_translation/source_language"), configuration.sourceLanguage},
        {QStringLiteral("screenshot_translation/target_language"), configuration.targetLanguage},
        {QStringLiteral("screenshot_translation/secondary_target_language"),
         configuration.secondaryTargetLanguage},
        {QStringLiteral("screenshot_translation/language_detection_confidence_threshold"),
         configuration.languageDetectionConfidenceThreshold},
        {QStringLiteral("screenshot_translation/model"), configuration.modelId},
        {QStringLiteral("screenshot_translation/layout_processing"),
         configuration.layoutProcessing},
    });
}
#endif

bool ScreenshotToolbarSettings::setLayout(ScreenshotToolbarLayoutKind kind,
                                          const ScreenshotToolbarLayout& layout) const {
    return cache().setValue(toolbar::key(kind), toolbar::toJson(layout));
}

WatermarkContent WatermarkContentSettings::content() const {
    const QJsonObject object =
        cache().value(QStringLiteral("drawing/watermark_content")).toObject();
    return {object.value(QStringLiteral("text")).toString(),
            object.value(QStringLiteral("template_value")).toString()};
}

bool WatermarkContentSettings::setContent(const WatermarkContent& content) const {
    return cache().setValue(QStringLiteral("drawing/watermark_content"),
                            QJsonObject{{QStringLiteral("text"), content.text},
                                        {QStringLiteral("template_value"), content.templateValue}});
}

QVector<WatermarkTemplate> WatermarkTemplateSettings::templates() const {
    QVector<WatermarkTemplate> result;
    const QJsonArray array = cache().value(QStringLiteral("drawing/watermark_templates")).toArray();
    result.reserve(array.size());
    for (const QJsonValue& item : array) {
        const QJsonObject object = item.toObject();
        result.push_back({object.value(QStringLiteral("name")).toString(),
                          object.value(QStringLiteral("value")).toString()});
    }
    return result;
}

bool WatermarkTemplateSettings::setTemplates(const QVector<WatermarkTemplate>& templates) const {
    QJsonArray array;
    for (const WatermarkTemplate& watermarkTemplate : templates) {
        const QString name = watermarkTemplate.name.trimmed();
        if (name.isEmpty() || watermarkTemplate.value.trimmed().isEmpty()) {
            continue;
        }
        array.push_back(QJsonObject{{QStringLiteral("name"), name},
                                    {QStringLiteral("value"), watermarkTemplate.value}});
    }
    return cache().setValue(QStringLiteral("drawing/watermark_templates"), array);
}

namespace {
QJsonObject encodeDrawTemplate(const DrawTemplate& drawTemplate) {
    return {{QStringLiteral("name"), drawTemplate.name.trimmed()},
            {QStringLiteral("payload"), QString::fromLatin1(drawTemplate.payload.toBase64())}};
}

bool setDrawTemplateRecords(const QJsonArray& records) {
    const QString key = QStringLiteral("drawing/draw_templates");
    const auto normalized = ConfigurationSchema::normalize(key, records);
    // Loading salvages valid entries; an explicit edit must retain every requested template.
    if (!normalized.valid || normalized.value.toArray().size() != records.size()) {
        return false;
    }
    return cache().setValue(key, normalized.value);
}
} // namespace

QJsonArray DrawTemplateSettings::encodedTemplates() const {
    return cache().value(QStringLiteral("drawing/draw_templates")).toArray();
}

QByteArray DrawTemplateSettings::decodePayload(const QJsonObject& record) {
    return QByteArray::fromBase64(record.value(QStringLiteral("payload")).toString().toLatin1());
}

QVector<DrawTemplate> DrawTemplateSettings::templates() const {
    QVector<DrawTemplate> result;
    const QJsonArray records = encodedTemplates();
    result.reserve(records.size());
    for (const QJsonValue& item : records) {
        const QJsonObject record = item.toObject();
        result.push_back({record.value(QStringLiteral("name")).toString(), decodePayload(record)});
    }
    return result;
}

bool DrawTemplateSettings::setTemplates(const QVector<DrawTemplate>& templates) const {
    QJsonArray records;
    for (const DrawTemplate& drawTemplate : templates) {
        records.push_back(encodeDrawTemplate(drawTemplate));
    }
    return setDrawTemplateRecords(records);
}

bool DrawTemplateSettings::appendTemplate(const DrawTemplate& drawTemplate) const {
    QJsonArray records = encodedTemplates();
    records.push_back(encodeDrawTemplate(drawTemplate));
    return setDrawTemplateRecords(records);
}

bool DrawTemplateSettings::removeTemplate(qsizetype index, const QJsonObject& expected) const {
    QJsonArray records = encodedTemplates();
    if (index < 0 || index >= records.size() || records.at(index).toObject() != expected) {
        return false;
    }
    records.removeAt(index);
    return setDrawTemplateRecords(records);
}

int PinToScreenSettings::textMaximumWidth() const {
    return cache().value(QStringLiteral("pin_to_screen/text_maximum_width")).toInt();
}

bool PinToScreenSettings::setTextMaximumWidth(int value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/text_maximum_width"), value);
}

QString PinToScreenSettings::textFontFamily() const {
    return cache().value(QStringLiteral("pin_to_screen/text_font_family")).toString();
}

bool PinToScreenSettings::setTextFontFamily(const QString& value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/text_font_family"), value);
}

int PinToScreenSettings::textFontSize() const {
    return cache().value(QStringLiteral("pin_to_screen/text_font_size")).toInt();
}

bool PinToScreenSettings::setTextFontSize(int value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/text_font_size"), value);
}

QColor PinToScreenSettings::textColor() const {
    return colorValue(QStringLiteral("pin_to_screen/text_color"));
}

bool PinToScreenSettings::setTextColor(const QColor& value) const {
    return setColorValue(QStringLiteral("pin_to_screen/text_color"), value);
}

QColor PinToScreenSettings::textBackgroundColor() const {
    return colorValue(QStringLiteral("pin_to_screen/text_background_color"));
}

bool PinToScreenSettings::setTextBackgroundColor(const QColor& value) const {
    return setColorValue(QStringLiteral("pin_to_screen/text_background_color"), value);
}

QString PinToScreenSettings::imageScalingEffect() const {
    return cache().value(QStringLiteral("pin_to_screen/image_scaling_effect")).toString();
}

bool PinToScreenSettings::setImageScalingEffect(const QString& value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/image_scaling_effect"), value);
}

Qt::TransformationMode PinToScreenSettings::imageUpscalingMode() const {
    return imageScalingEffect() == QStringLiteral("sharp") ? Qt::FastTransformation
                                                           : Qt::SmoothTransformation;
}

bool PinToScreenSettings::showBorderByDefault() const {
    return cache().value(QStringLiteral("pin_to_screen/show_border_by_default")).toBool(true);
}

bool PinToScreenSettings::setShowBorderByDefault(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/show_border_by_default"), enabled);
}

int PinToScreenSettings::borderWidth() const {
    return cache().value(QStringLiteral("pin_to_screen/border_width")).toInt(1);
}

bool PinToScreenSettings::setBorderWidth(int value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/border_width"), value);
}

bool PinToScreenSettings::showShadowByDefault() const {
    return cache().value(QStringLiteral("pin_to_screen/show_shadow_by_default")).toBool(false);
}

bool PinToScreenSettings::setShowShadowByDefault(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/show_shadow_by_default"), enabled);
}

bool PinToScreenSettings::showWindowButtons() const {
    return cache().value(QStringLiteral("pin_to_screen/show_window_buttons")).toBool();
}

bool PinToScreenSettings::setShowWindowButtons(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/show_window_buttons"), enabled);
}

bool PinToScreenSettings::shakeWindowToHideOthers() const {
    return cache().value(QStringLiteral("pin_to_screen/shake_window_to_hide_others")).toBool();
}

bool PinToScreenSettings::setShakeWindowToHideOthers(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/shake_window_to_hide_others"), enabled);
}

bool PinToScreenSettings::exitAnnotationModeBeforeClosing() const {
    return cache()
        .value(QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing"))
        .toBool();
}

bool PinToScreenSettings::setExitAnnotationModeBeforeClosing(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing"),
                            enabled);
}

bool PinToScreenSettings::confirmBeforeClosingWindow() const {
    return cache().value(QStringLiteral("pin_to_screen/confirm_before_closing_window")).toBool();
}

bool PinToScreenSettings::setConfirmBeforeClosingWindow(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/confirm_before_closing_window"), enabled);
}

bool PinToScreenSettings::confirmBeforeDestroyingWindow() const {
    return cache().value(QStringLiteral("pin_to_screen/confirm_before_destroying_window")).toBool();
}

bool PinToScreenSettings::setConfirmBeforeDestroyingWindow(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/confirm_before_destroying_window"),
                            enabled);
}

QString PinToScreenSettings::doubleClickAction() const {
    return cache().value(QStringLiteral("pin_to_screen/double_click_action")).toString();
}

bool PinToScreenSettings::setDoubleClickAction(const QString& action) const {
    return setLegacyMouseAction(QStringLiteral("pin_to_screen/double_click_action"),
                                mouse::Category::Pinned, {mouse::Kind::DoubleClick, Qt::LeftButton},
                                action);
}

QString PinToScreenSettings::middleMouseButtonAction() const {
    return cache().value(QStringLiteral("pin_to_screen/middle_mouse_button_action")).toString();
}

bool PinToScreenSettings::setMiddleMouseButtonAction(const QString& action) const {
    return setLegacyMouseAction(QStringLiteral("pin_to_screen/middle_mouse_button_action"),
                                mouse::Category::Pinned, {mouse::Kind::Click, Qt::MiddleButton},
                                action);
}

QColor PinToScreenSettings::borderColor() const {
    return colorValue(QStringLiteral("pin_to_screen/border_color"));
}

bool PinToScreenSettings::setBorderColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/border_color"), color);
}

QColor PinToScreenSettings::borderActiveColor() const {
    return colorValue(QStringLiteral("pin_to_screen/border_active_color"));
}

bool PinToScreenSettings::setBorderActiveColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/border_active_color"), color);
}

QColor PinToScreenSettings::lockedBorderColor() const {
    return colorValue(QStringLiteral("pin_to_screen/locked_border_color"));
}

bool PinToScreenSettings::setLockedBorderColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/locked_border_color"), color);
}

QColor PinToScreenSettings::shadowColor() const {
    return colorValue(QStringLiteral("pin_to_screen/shadow_color"));
}

bool PinToScreenSettings::setShadowColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/shadow_color"), color);
}

QColor PinToScreenSettings::shadowActiveColor() const {
    return colorValue(QStringLiteral("pin_to_screen/shadow_active_color"));
}

bool PinToScreenSettings::setShadowActiveColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/shadow_active_color"), color);
}

QColor PinToScreenSettings::lockedShadowColor() const {
    return colorValue(QStringLiteral("pin_to_screen/locked_shadow_color"));
}

bool PinToScreenSettings::setLockedShadowColor(const QColor& color) const {
    return setColorValue(QStringLiteral("pin_to_screen/locked_shadow_color"), color);
}

QString PinToScreenSettings::mouseWheelZoomMode() const {
    return cache().value(QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode")).toString();
}

bool PinToScreenSettings::setMouseWheelZoomMode(const QString& mode) const {
    return cache().setValue(QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode"), mode);
}

int PinToScreenSettings::mouseWheelOpacityStep() const {
    return cache().value(QStringLiteral("pin_to_screen/mouse_wheel_opacity_step")).toInt();
}

bool PinToScreenSettings::setMouseWheelOpacityStep(int value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/mouse_wheel_opacity_step"), value);
}

int PinToScreenSettings::mouseWheelZoomStep() const {
    return cache().value(QStringLiteral("pin_to_screen/mouse_wheel_zoom_step")).toInt();
}

bool PinToScreenSettings::setMouseWheelZoomStep(int value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/mouse_wheel_zoom_step"), value);
}

QString PinToScreenSettings::duplicateContentAction() const {
    return cache().value(QStringLiteral("pin_to_screen/duplicate_content_action")).toString();
}

bool PinToScreenSettings::setDuplicateContentAction(const QString& value) const {
    return cache().setValue(QStringLiteral("pin_to_screen/duplicate_content_action"), value);
}

bool PinToScreenSettings::quickTextSelection() const {
    return cache()
        .value(QStringLiteral("pin_to_screen/text_selection_on_recognition_results"))
        .toBool();
}

bool PinToScreenSettings::setQuickTextSelection(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/text_selection_on_recognition_results"),
                            enabled);
}

bool PinToScreenSettings::rectangularTextSelectionWhenDisplayed() const {
    return cache()
        .value(QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"))
        .toBool();
}

bool PinToScreenSettings::setRectangularTextSelectionWhenDisplayed(bool enabled) const {
    return cache().setValue(
        QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"), enabled);
}

bool PinToScreenSettings::rectangularTextSelectionPromptShown() const {
    return cache()
        .value(QStringLiteral("pin_to_screen/rectangular_text_selection_prompt_shown"))
        .toBool();
}

bool PinToScreenSettings::markRectangularTextSelectionPromptShown() const {
    return cache().setValue(QStringLiteral("pin_to_screen/rectangular_text_selection_prompt_shown"),
                            true);
}

bool PinToScreenSettings::automaticTextRecognition() const {
    return cache().value(QStringLiteral("pin_to_screen/automatic_text_recognition")).toBool();
}

bool PinToScreenSettings::quickAnnotationForSelectedText() const {
    return cache()
        .value(QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"))
        .toBool();
}

bool PinToScreenSettings::setQuickAnnotationForSelectedText(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"),
                            enabled);
}

bool PinToScreenSettings::setAutomaticTextRecognition(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/automatic_text_recognition"), enabled);
}

bool PinToScreenSettings::autoResizeWindow() const {
    return cache().value(QStringLiteral("pin_to_screen/auto_resize_window")).toBool();
}

bool PinToScreenSettings::setAutoResizeWindow(bool enabled) const {
    return cache().setValue(QStringLiteral("pin_to_screen/auto_resize_window"), enabled);
}

QStringList PinToScreenSettings::ignoredExportImageProcessing() const {
    return stringList(
        cache().value(QStringLiteral("pin_to_screen/ignore_image_processing_on_export")));
}

bool PinToScreenSettings::setIgnoredExportImageProcessing(const QStringList& options) const {
    return cache().setValue(QStringLiteral("pin_to_screen/ignore_image_processing_on_export"),
                            stringArray(options));
}

PinnedImageExportOptions pinnedImageExportOptions() {
    const auto options = PinToScreenSettings().ignoredExportImageProcessing();
    return {options.contains(QStringLiteral("opacity")), options.contains(QStringLiteral("scale")),
            options.contains(QStringLiteral("transform"))};
}

bool TraySettings::enabled() const {
    return cache().value(QStringLiteral("tray/enabled")).toBool();
}

bool TraySettings::setEnabled(bool enabled) const {
    return cache().setValue(QStringLiteral("tray/enabled"), enabled);
}

bool TraySettings::useSystemIconColor() const {
    return cache().value(QStringLiteral("tray/use_system_icon_color")).toBool();
}

bool TraySettings::setUseSystemIconColor(bool enabled) const {
    return cache().setValue(QStringLiteral("tray/use_system_icon_color"), enabled);
}

QString TraySettings::icon() const {
    return cache().value(QStringLiteral("tray/icon")).toString();
}

bool TraySettings::setIcon(const QString& icon) const {
    return cache().setValue(QStringLiteral("tray/icon"), icon);
}

QString TraySettings::customIcon() const {
    return cache().value(QStringLiteral("tray/custom_icon")).toString();
}

bool TraySettings::setCustomIcon(const QString& path) const {
    return cache().setValue(QStringLiteral("tray/custom_icon"), path);
}

QString TraySettings::darkIcon() const {
    return cache().value(QStringLiteral("tray/dark_icon")).toString();
}

bool TraySettings::setDarkIcon(const QString& icon) const {
    return cache().setValue(QStringLiteral("tray/dark_icon"), icon);
}

QString TraySettings::darkCustomIcon() const {
    return cache().value(QStringLiteral("tray/dark_custom_icon")).toString();
}

bool TraySettings::setDarkCustomIcon(const QString& path) const {
    return cache().setValue(QStringLiteral("tray/dark_custom_icon"), path);
}

QString TraySettings::leftClickAction() const {
    return cache().value(QStringLiteral("tray/left_click_action")).toString();
}

bool TraySettings::setLeftClickAction(const QString& action) const {
    return cache().setValue(QStringLiteral("tray/left_click_action"), action);
}

QString TraySettings::middleClickAction() const {
    return cache().value(QStringLiteral("tray/middle_click_action")).toString();
}

bool TraySettings::setMiddleClickAction(const QString& action) const {
    return cache().setValue(QStringLiteral("tray/middle_click_action"), action);
}

QStringList TraySettings::menuOptions() const {
    return stringList(cache().value(QStringLiteral("tray/menu_options")));
}

bool TraySettings::setMenuOptions(const QStringList& options) const {
    return cache().setValue(QStringLiteral("tray/menu_options"), stringArray(options));
}

bool SystemSettings::launchAsAdministrator() const {
    return autoStartAtBoot() &&
           cache().value(QStringLiteral("system/launch_as_administrator")).toBool();
}
bool SystemSettings::setLaunchAsAdministrator(bool enabled) const {
    if (enabled && !autoStartAtBoot())
        return false;
    return cache().setValue(QStringLiteral("system/launch_as_administrator"), enabled);
}
bool SystemSettings::autoStartAtBoot() const {
    return cache().value(QStringLiteral("system/auto_start_at_boot")).toBool();
}

bool SystemSettings::setAutoStartAtBoot(bool enabled) const {
    if (!enabled)
        return cache().setValues({{QStringLiteral("system/auto_start_at_boot"), false},
                                  {QStringLiteral("system/launch_as_administrator"), false}});
    return cache().setValue(QStringLiteral("system/auto_start_at_boot"), enabled);
}

QString NetworkSettings::proxy() const {
    return cache().value(QStringLiteral("network/proxy")).toString();
}

bool NetworkSettings::setProxy(const QString& proxy) const {
    return cache().setValue(QStringLiteral("network/proxy"), proxy);
}

QString NetworkSettings::httpProxy() const {
    return cache().value(QStringLiteral("network/http_proxy")).toString();
}

bool NetworkSettings::setHttpProxy(const QString& address) const {
    return cache().setValue(QStringLiteral("network/http_proxy"), address);
}

} // namespace snow_shot::storage
