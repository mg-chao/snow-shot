#include "snow_shot/microphonenoisereduction.h"
#include "snow_shot/app/distribution.h"
#include "snow_shot/presentation/settings/settingscatalog.h"
#include "snow_shot/presentation/pdfpaperlabels.h"
#include "snow_shot/ocrtextoptions.h"
#include "snow_shot/translation/translationlanguagecatalog.h"

#include "snow_shot/app/editionfeatures.h"
#include "snow_shot/platform/windowcaptureexclusion.h"

#include "antd_icons.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/drawingcursor.h"
#include "snow_shot/storage/radialmenusettings.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QStringView>

#include <span>
#include <type_traits>

#include <algorithm>

namespace snow_shot::presentation::settings {
namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
namespace custom_twotone_icons = snow_shot::presentation::icons::custom::twotone;

constexpr TranslatableText settingsText(const char* source) {
    return {"SettingsCatalog", source};
}

constexpr TranslatableText textToolsTitle() {
    return app::edition::textTranslation
               ? settingsText(
                     QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition & translation"))
               : settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition"));
}

constexpr auto GLOBAL_SHORTCUTS_PAGE_ID = "global-hotkeys";
constexpr auto GLOBAL_MOUSE_PAGE_ID = "global-mouse";
constexpr auto PINNED_PAGE_ID = "pin-to-screen-management";
constexpr auto HISTORY_PAGE_ID = "screenshot-history";

SettingsItemDefinition screenshotItem() {
    SettingsShortcutActionDefinition payload;
    payload.shortcutAction = GlobalShortcutAction::Screenshot;
    payload.command = {SettingsCommandKind::CaptureScreenshot, {}};
    payload.iconFactory = []() { return custom_twotone_icons::ScreenshotFeature(); };
    return {
        QStringLiteral("quick.screenshot"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Take a screenshot")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen capture"))},
        globalShortcutConfigurationKey(payload.shortcutAction),
        payload,
    };
}

// Tray presentation overrides for quick actions: a label that keeps a tray
// entry on its historical wording while the settings page shows a longer one,
// and an optional checkmark mirroring runtime state.
struct TrayActionPresentation {
    const char* title = nullptr;
    bool checkable = false;
};

SettingsItemDefinition
quickActionItem(const QString& id, const char* title, const char* description,
                QVector<TranslatableText> aliases, GlobalShortcutAction shortcutAction,
                std::function<adqt::icons::IconRef()> iconFactory,
                SettingsShortcutAdjustment adjustment = SettingsShortcutAdjustment::None,
                TrayActionPresentation tray = {}) {
    SettingsShortcutActionDefinition payload;
    payload.shortcutAction = shortcutAction;
    payload.command = {
        SettingsCommandKind::ExecuteQuickAction,
        {},
        shortcutAction,
    };
    payload.iconFactory = std::move(iconFactory);
    payload.adjustment = adjustment;
    if (tray.title != nullptr) {
        payload.trayLabel = settingsText(tray.title);
    }
    payload.trayCheckable = tray.checkable;
    return {
        id,
        settingsText(title),
        settingsText(description),
        std::move(aliases),
        globalShortcutConfigurationKey(shortcutAction),
        std::move(payload),
    };
}

SettingsItemDefinition screenshotDelayItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-delay"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Run after %1 seconds"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Take a screenshot after the configured delay"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delayed screenshot")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delayed screenshot"))},
        GlobalShortcutAction::ScreenshotDelay,
        []() { return custom_outlined_icons::ScreenshotDelay(); },
        SettingsShortcutAdjustment::ScreenshotDelaySeconds);
}

SettingsItemDefinition screenshotPinToScreenItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-fixed"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Pin the confirmed screenshot selection to the screen"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned screenshot")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin selection to screen"))},
        GlobalShortcutAction::ScreenshotPinToScreen,
        []() { return custom_outlined_icons::PinToScreen(); });
}

SettingsItemDefinition screenshotOcrItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-ocr"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Recognize text in the confirmed screenshot selection"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "OCR")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recognize text"))},
        GlobalShortcutAction::ScreenshotOcr,
        []() { return custom_outlined_icons::TextRecognition(); });
}

SettingsItemDefinition screenshotOcrCopyItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-ocr-copy"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Copy after text recognition"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Recognize text, copy it to the clipboard, and end the screenshot session"),
        {}, GlobalShortcutAction::ScreenshotOcrCopy,
        []() { return custom_outlined_icons::TextRecognition(); });
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
SettingsItemDefinition screenshotTranslationItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-translation"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Text translation"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Translate text in the confirmed screenshot selection"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translate text"))},
        GlobalShortcutAction::ScreenshotTranslation,
        []() { return outlined_icons::Translation(); });
}
#endif

SettingsItemDefinition screenshotScrollingItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-scrolling"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Scrolling screenshot"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Start scrolling capture in the confirmed screenshot selection"),
        {}, GlobalShortcutAction::ScreenshotScrolling,
        []() { return custom_outlined_icons::ScrollingScreenshot(); });
}

SettingsItemDefinition screenshotCopyItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-copy"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Copy the confirmed screenshot selection to the clipboard"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy screenshot")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clipboard"))},
        GlobalShortcutAction::ScreenshotCopy,
        []() { return custom_outlined_icons::ScreenshotCopy(); });
}

SettingsItemDefinition screenshotSaveItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-save"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Save as file"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Save the confirmed screenshot selection to a file"),
        {}, GlobalShortcutAction::ScreenshotSave, []() { return custom_outlined_icons::Save(); });
}

SettingsItemDefinition screenshotQuickSaveItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-quick-save"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Quick save"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Save the confirmed screenshot selection to the configured folder"),
        {}, GlobalShortcutAction::ScreenshotQuickSave,
        []() { return custom_outlined_icons::QuickSave(); });
}

SettingsItemDefinition screenshotPinWindowToScreenItem() {
    auto item = quickActionItem(
        QStringLiteral("quick.screenshot-pin-window-to-screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin window to screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin a live view of the window in the selected area"),
        {}, GlobalShortcutAction::ScreenshotPinWindowToScreen,
        []() { return custom_outlined_icons::PinWindowToScreen(); });
    std::get<SettingsShortcutActionDefinition>(item.payload).showInTrayMenu = false;
    return item;
}

SettingsItemDefinition screenshotFullScreenItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-full-screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Current monitor"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Capture every monitor and copy the monitor under the pointer"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Full screen")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Monitor capture"))},
        GlobalShortcutAction::ScreenshotFullScreen,
        []() { return custom_outlined_icons::ScreenshotFullScreen(); });
}

SettingsItemDefinition screenshotFocusedWindowItem() {
    return quickActionItem(
        QStringLiteral("quick.screenshot-focused-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Focused window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Capture and copy the currently focused window"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Active window")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window capture"))},
        GlobalShortcutAction::ScreenshotFocusedWindow,
        []() { return custom_outlined_icons::ScreenshotFocusedWindow(); });
}

SettingsItemDefinition screenshotRepeatLastCaptureItem() {
    return quickActionItem(QStringLiteral("quick.screenshot-repeat-last-capture"),
                           QT_TRANSLATE_NOOP("SettingsCatalog", "Last screenshot selection"),
                           QT_TRANSLATE_NOOP("SettingsCatalog",
                                             "Capture and copy the selection from the last "
                                             "screenshot, or the focused window if the "
                                             "selection is unavailable"),
                           {}, GlobalShortcutAction::ScreenshotRepeatLastCapture,
                           []() { return custom_outlined_icons::ScreenshotRepeatLastCapture(); });
}

SettingsItemDefinition screenRecordItem() {
    return quickActionItem(
        QStringLiteral("quick.screen-record"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Start a screen recording from a confirmed selection"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Record screen"))},
        GlobalShortcutAction::ScreenRecord, []() { return custom_outlined_icons::RecordScreen(); });
}

SettingsItemDefinition screenRecordCopyItem() {
    return quickActionItem(
        QStringLiteral("quick.screen-record-copy"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Record/copy video"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Start a screen recording, or stop and copy the current recording"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy recording")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Start/copy screen recording"))},
        GlobalShortcutAction::ScreenRecordCopy,
        []() { return custom_outlined_icons::ScreenshotCopy(); }, SettingsShortcutAdjustment::None);
}

SettingsItemDefinition openScreenRecordingFolderItem() {
    return quickActionItem(
        QStringLiteral("quick.open-screen-recording-folder"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording folder"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Open the folder where recorded videos are saved"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording folder"))},
        GlobalShortcutAction::OpenScreenRecordingFolder,
        []() { return custom_outlined_icons::RecordingFolder(); });
}

SettingsItemDefinition openCaptureHistoryItem() {
    return quickActionItem(
        QStringLiteral("quick.open-capture-history"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot history"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Open the screenshot history page in the main window"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Saved screenshots"))},
        GlobalShortcutAction::OpenCaptureHistory, []() { return outlined_icons::History(); });
}

SettingsItemDefinition switchWindowGroupItem() {
    auto item = quickActionItem(
        QStringLiteral("quick.switch-window-group"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Switch window group"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Preview window groups, then release the shortcut keys to switch"),
        {}, GlobalShortcutAction::SwitchWindowGroup,
        []() { return custom_outlined_icons::WindowGroupSwitch(); });
    std::get<SettingsShortcutActionDefinition>(item.payload).showInTrayMenu = false;
    return item;
}

SettingsItemDefinition openPinToScreenManagementItem() {
    return quickActionItem(
        QStringLiteral("quick.open-pin-to-screen-management"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen management"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open the pin to screen management page in the main window"),
        {}, GlobalShortcutAction::OpenPinToScreenManagement,
        []() { return custom_outlined_icons::PinToScreenManagement(); });
}

SettingsItemDefinition radialMenuItem() {
    return quickActionItem(
        QStringLiteral("quick.radial-menu"), QT_TRANSLATE_NOOP("SettingsCatalog", "Wheel menu"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Open the wheel menu at the pointer"), {},
        GlobalShortcutAction::RadialMenu, [] { return custom_outlined_icons::WheelMenu(); });
}

SettingsItemDefinition globalCanvasItem() {
    return quickActionItem(
        QStringLiteral("quick.global-canvas"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Full-screen canvas (enable/disable click-through)"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open a canvas on the current display or toggle click-through"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global canvas"))},
        GlobalShortcutAction::GlobalCanvas,
        []() { return custom_outlined_icons::FullScreenCanvas(); });
}

SettingsItemDefinition stitchSelectedImagesItem() {
    return quickActionItem(
        QStringLiteral("quick.stitch-selected-images"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Stitch selected images"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open image stitching with selected image files, or an empty window if "
                          "no images are selected"),
        {}, GlobalShortcutAction::StitchSelectedImages,
        []() { return custom_outlined_icons::ImageStitching(); }, SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Image stitching")});
}

SettingsItemDefinition splitSelectedImagesItem() {
    return quickActionItem(
        QStringLiteral("quick.split-selected-images"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Split selected images"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open image splitting for each selected image file, or an empty window "
                          "if no images are selected"),
        {}, GlobalShortcutAction::SplitSelectedImages,
        []() { return custom_outlined_icons::ImageSplitting(); }, SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Image splitting")});
}

SettingsItemDefinition editSelectedImagesItem() {
    return quickActionItem(
        QStringLiteral("quick.edit-selected-images"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Edit selected images"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open image editing for each selected image file, or an empty window "
                          "if no images are selected"),
        {}, GlobalShortcutAction::EditSelectedImages,
        []() { return custom_outlined_icons::ImageEditing(); }, SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing")});
}
SettingsItemDefinition compressSelectedImagesItem() {
    return quickActionItem(
        QStringLiteral("quick.compress-selected-images"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Compress selected images"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open image compression for each selected image file, or an empty window "
                          "if no images are selected"),
        {}, GlobalShortcutAction::CompressSelectedImages,
        []() { return custom_outlined_icons::ImageCompression(); },
        SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Image compression")});
}

SettingsItemDefinition themeItem() {
    SettingsSelectDefinition payload;
    payload.options = {
        {QStringLiteral("system"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Follow system"))},
        {QStringLiteral("light"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Light"))},
        {QStringLiteral("dark"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Dark"))},
    };
    return {
        QStringLiteral("interface.theme"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Theme")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Match your system appearance or choose a light or dark theme")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Appearance")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Color mode"))},
        QStringLiteral("interface/theme_mode"),
        payload,
    };
}

SettingsItemDefinition themePrimaryColorItem() {
    return {QStringLiteral("interface.theme-primary-color"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Theme primary color")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose the primary color used throughout the theme")),
            {},
            QStringLiteral("interface/theme_primary_color"),
            SettingsColorDefinition{SettingsColorBinding::ThemePrimaryColor, false}};
}

SettingsItemDefinition languageItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::Language;
    payload.source = SettingsSelectSource::LanguageCatalog;
    payload.options = {
        {QStringLiteral("system"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Follow system"))},
    };
    return {
        QStringLiteral("interface.language"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Language")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Select the language used throughout the application")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Locale")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation"))},
        QStringLiteral("interface/language"),
        payload,
    };
}

QVector<SettingsItemDefinition> skinItems() {
    const auto pathItem = [](const QString& id, const QString& key, SettingsFilePathBinding binding,
                             const TranslatableText& title, const TranslatableText& description) {
        return SettingsItemDefinition{
            id,
            title,
            description,
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Background image"))},
            key,
            SettingsFilePathDefinition{
                binding, settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Browse")),
                settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select skin image")),
                settingsText(QT_TRANSLATE_NOOP(
                    "SettingsCatalog",
                    "Image files (*.png *.jpg *.jpeg *.webp);;PNG images "
                    "(*.png);;JPG images (*.jpg *.jpeg);;WebP images (*.webp)"))}};
    };
    const auto positionItem = [](const QString& id, const QString& key,
                                 SettingsSelectBinding binding, const TranslatableText& title) {
        SettingsSelectDefinition position;
        position.binding = binding;
        position.options = {
            {QStringLiteral("top_left"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Top left"))},
            {QStringLiteral("top_center"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Top center"))},
            {QStringLiteral("top_right"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Top right"))},
            {QStringLiteral("center_left"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Center left"))},
            {QStringLiteral("center"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Center"))},
            {QStringLiteral("center_right"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Center right"))},
            {QStringLiteral("bottom_left"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Bottom left"))},
            {QStringLiteral("bottom_center"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Bottom center"))},
            {QStringLiteral("bottom_right"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Bottom right"))},
        };
        return SettingsItemDefinition{
            id,
            title,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose the image alignment within this surface")),
            {},
            key,
            position};
    };
    SettingsSelectDefinition displayMode;
    displayMode.binding = SettingsSelectBinding::SkinDisplayMode;
    displayMode.options = {
        {QStringLiteral("overlay"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Overlay"))},
        {QStringLiteral("contain"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Contain"))},
    };
    return {
        pathItem(QStringLiteral("interface.skin.path"), QStringLiteral("interface/skin_path"),
                 SettingsFilePathBinding::SkinPath,
                 settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Main interface skin path")),
                 settingsText(QT_TRANSLATE_NOOP(
                     "SettingsCatalog", "Enter or browse to a PNG, JPG or WebP image for the main "
                                        "interface. Clear the path to remove this skin"))),
        positionItem(
            QStringLiteral("interface.skin.position"), QStringLiteral("interface/skin_position"),
            SettingsSelectBinding::SkinPosition,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Main interface skin position"))),
        pathItem(QStringLiteral("interface.skin.toolbar-path"),
                 QStringLiteral("interface/toolbar_skin_path"),
                 SettingsFilePathBinding::ToolbarSkinPath,
                 settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar skin path")),
                 settingsText(QT_TRANSLATE_NOOP(
                     "SettingsCatalog", "Choose an image for the screenshot, pin-to-screen, "
                                        "full-screen canvas and screen recording toolbar rows. "
                                        "Clear the path to remove this skin"))),
        positionItem(QStringLiteral("interface.skin.toolbar-position"),
                     QStringLiteral("interface/toolbar_skin_position"),
                     SettingsSelectBinding::ToolbarSkinPosition,
                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar skin position"))),
        pathItem(QStringLiteral("interface.skin.tray-menu-path"),
                 QStringLiteral("interface/tray_menu_skin_path"),
                 SettingsFilePathBinding::TrayMenuSkinPath,
                 settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray menu skin path")),
                 settingsText(QT_TRANSLATE_NOOP(
                     "SettingsCatalog", "Choose an image for Snow Shot's custom tray menu. Native "
                                        "system menus keep their system appearance. Clear the path "
                                        "to remove this skin"))),
        positionItem(QStringLiteral("interface.skin.tray-menu-position"),
                     QStringLiteral("interface/tray_menu_skin_position"),
                     SettingsSelectBinding::TrayMenuSkinPosition,
                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray menu skin position"))),
        {QStringLiteral("interface.skin.display-mode"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Skin display mode")),
         settingsText(QT_TRANSLATE_NOOP(
             "SettingsCatalog",
             "Applies to all three skins. Overlay fills each surface and crops the edges. "
             "Contain shows the whole image")),
         {},
         QStringLiteral("interface/skin_display_mode"),
         displayMode},
        {QStringLiteral("interface.skin.opacity"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Skin opacity")),
         settingsText(
             QT_TRANSLATE_NOOP("SettingsCatalog", "Adjust the image opacity for all three skins")),
         {},
         QStringLiteral("interface/skin_opacity"),
         SettingsSliderDefinition{SettingsSliderBinding::SkinOpacity,
                                  settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}},
        {QStringLiteral("interface.skin.blur-level"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Skin blur level")),
         settingsText(
             QT_TRANSLATE_NOOP("SettingsCatalog", "Soften all three skin images with blur")),
         {},
         QStringLiteral("interface/skin_blur_level"),
         SettingsSliderDefinition{SettingsSliderBinding::SkinBlurLevel, {}}},
        {QStringLiteral("interface.skin.mask-opacity"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mask opacity")),
         settingsText(QT_TRANSLATE_NOOP(
             "SettingsCatalog", "Adjust the theme background opacity over all three skins to keep "
                                "controls and text readable")),
         {},
         QStringLiteral("interface/skin_mask_opacity"),
         SettingsSliderDefinition{SettingsSliderBinding::SkinMaskOpacity,
                                  settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}},
    };
}

SettingsItemDefinition appFontItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::AppFont;
    payload.source = SettingsSelectSource::FontFamilies;
    payload.options = {
        {QStringLiteral(""), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "System default"))},
    };
    return {QStringLiteral("interface.app-font"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "App font")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose the font used throughout the application")),
            {},
            QStringLiteral("interface/app_font"),
            payload};
}

SettingsItemDefinition appFontSizeItem() {
    return {QStringLiteral("interface.app-font-size"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Font size")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Adjust the font size throughout the application")),
            {},
            QStringLiteral("interface/app_font_size"),
            SettingsSliderDefinition{SettingsSliderBinding::AppFontSize,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "px"))}};
}

SettingsItemDefinition screenshotToolbarSizeItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ScreenshotToolbarSize;
    payload.options = {
        {QStringLiteral("small"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Small"))},
        {QStringLiteral("normal"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Normal"))},
    };
    return {QStringLiteral("interface.screenshot.toolbar-size"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar size")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose the size of the screenshot, pinned, and "
                                           "recording toolbars")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot toolbar")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned toolbar")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording toolbar"))},
            QStringLiteral("screenshot_ui/toolbar_size"),
            payload};
}

SettingsItemDefinition toolbarTooltipDelayItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ToolbarTooltipDelay;
    payload.options = {
        {QStringLiteral("immediate"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Immediate"))},
        {QStringLiteral("normal"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Normal"))},
    };
    return {QStringLiteral("interface.screenshot.toolbar-tooltip-delay"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tooltip delay")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Choose how soon the first tooltip appears on each toolbar. "
                                   "Later tooltips appear immediately until the toolbar closes")),
            {},
            QStringLiteral("screenshot_ui/toolbar_tooltip_delay"),
            payload};
}

SettingsItemDefinition selectionTransitionAnimationItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::SelectionTransitionAnimation;
    payload.options = {
        {72, settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fast"))},
        {32, settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Soft"))},
        {0, settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Off"))},
    };
    return {QStringLiteral("interface.screenshot.selection-transition-animation"),
            settingsText(
                QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot selection transition animation")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Animate transitions between smart screenshot selections")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Selection animation"))},
            QStringLiteral("screenshot_ui/selection_transition_animation"),
            payload};
}

SettingsItemDefinition colorPickerDisplayModeItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ColorPickerDisplayMode;
    payload.options = {
        {QStringLiteral("hide_outside_selection"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hide when outside selection"))},
        {QStringLiteral("follow_guide_visibility"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Follow guide visibility"))},
        {QStringLiteral("always_show"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Always show"))},
        {QStringLiteral("always_hide"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Always hide"))},
    };
    return {QStringLiteral("interface.screenshot.color-picker-display-mode"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Color picker display mode")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Control when the screenshot color picker is visible")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Magnifier visibility"))},
            QStringLiteral("screenshot_ui/color_picker_display_mode"),
            payload};
}

SettingsItemDefinition screenshotColorItem(const QString& id, const char* title,
                                           const char* description, const QString& key,
                                           SettingsColorBinding binding,
                                           QVector<TranslatableText> aliases = {}) {
    return {id,
            settingsText(title),
            settingsText(description),
            std::move(aliases),
            key,
            SettingsColorDefinition{binding, true}};
}

SettingsItemDefinition syncToolColorsItem() {
    return {QStringLiteral("drawing.sync-tool-colors"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Sync tool colors")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Use one shared stroke, fill, and highlight color for newly created annotations")),
            {},
            QStringLiteral("drawing/sync_tool_colors"),
            SettingsSwitchDefinition{SettingsSwitchBinding::DrawingSyncToolColors}};
}

SettingsItemDefinition strokeColorPresetsItem() {
    return {QStringLiteral("drawing.stroke-color-presets"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stroke color presets")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Customize the quick-set buttons for annotation stroke colors")),
            {},
            QStringLiteral("screenshot/stroke_color_presets"),
            SettingsColorPaletteDefinition{
                SettingsColorPaletteBinding::StrokeColors, 5,
                settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stroke color preset %1"))}};
}

SettingsItemDefinition fillColorPresetsItem() {
    return {QStringLiteral("drawing.fill-color-presets"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fill color presets")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Customize the quick-set buttons for annotation fill colors")),
            {},
            QStringLiteral("screenshot/fill_color_presets"),
            SettingsColorPaletteDefinition{
                SettingsColorPaletteBinding::FillColors, 5,
                settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fill color preset %1"))}};
}

SettingsItemDefinition highlightColorPresetsItem() {
    return {
        QStringLiteral("drawing.highlight-color-presets"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Highlight color presets")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Customize the quick-set buttons for annotation highlight colors")),
        {},
        QStringLiteral("screenshot/highlight_color_presets"),
        SettingsColorPaletteDefinition{
            SettingsColorPaletteBinding::HighlightColors, 5,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Highlight color preset %1"))}};
}

SettingsItemDefinition numericPresetsItem(const QString& id,
                                          storage::drawing_presets::Group binding,
                                          const char* title, const char* description,
                                          const char* buttonLabel) {
    return {id,
            settingsText(title),
            settingsText(description),
            {},
            storage::drawing_presets::definition(binding).key.toString(),
            SettingsNumericPresetsDefinition{binding, settingsText(buttonLabel)}};
}

SettingsItemDefinition strokeWidthPresetsItem() {
    return numericPresetsItem(
        QStringLiteral("drawing.stroke-width-presets"),
        storage::drawing_presets::Group::StrokeWidth,
        QT_TRANSLATE_NOOP("SettingsCatalog", "Stroke width presets"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the three stroke widths for annotations"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Stroke width preset %1"));
}

SettingsItemDefinition sizePresetsItem() {
    return numericPresetsItem(
        QStringLiteral("drawing.size-presets"), storage::drawing_presets::Group::Size,
        QT_TRANSLATE_NOOP("SettingsCatalog", "Size presets"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Set sizes for text, serial numbers, symbols and brushes"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Size %1"));
}

SettingsItemDefinition watermarkFontSizePresetsItem() {
    return numericPresetsItem(
        QStringLiteral("drawing.watermark-font-size-presets"),
        storage::drawing_presets::Group::WatermarkFontSize,
        QT_TRANSLATE_NOOP("SettingsCatalog", "Watermark font size presets"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set font sizes for the watermark tool"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Watermark font size %1"));
}

SettingsItemDefinition shortcutHintOpacityItem() {
    return {QStringLiteral("interface.screenshot.shortcut-hint-opacity"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcut hint opacity")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Set the overall opacity of screenshot shortcut hints")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcut hint opacity"))},
            QStringLiteral("screenshot_ui/shortcut_hint_opacity"),
            SettingsSliderDefinition{SettingsSliderBinding::ShortcutHintOpacity,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}};
}

SettingsItemDefinition screenshotAreaTypeHintItem() {
    return {QStringLiteral("interface.screenshot.area-type-hint"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot area type hint")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Show the area type hint at the top of the screenshot window")),
            {},
            QStringLiteral("screenshot_ui/area_type_hint_enabled"),
            SettingsSwitchDefinition{SettingsSwitchBinding::ScreenshotAreaTypeHint}};
}

SettingsItemDefinition showGuidesByDefaultItem() {
    return {QStringLiteral("interface.screenshot.show-guides-by-default"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show guides by default")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Show screenshot guides when a capture starts")),
            {},
            QStringLiteral("screenshot_ui/show_guides_by_default"),
            SettingsSwitchDefinition{SettingsSwitchBinding::ShowGuidesByDefault}};
}

SettingsItemDefinition adaptiveGuideColorsItem() {
    return {QStringLiteral("interface.screenshot.adaptive-guide-colors"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Adaptive guide colors")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Invert guide colors that are similar to their sampled background color")),
            {},
            QStringLiteral("screenshot_ui/adaptive_guide_colors"),
            SettingsSwitchDefinition{SettingsSwitchBinding::AdaptiveGuideColors}};
}

SettingsItemDefinition showEditSelectionToolbarItem() {
    return {QStringLiteral("interface.screenshot.show-edit-selection-toolbar"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show edit selection toolbar")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Show the sub-toolbar for the edit selection tool")),
            {},
            QStringLiteral("screenshot_ui/show_edit_selection_toolbar"),
            SettingsSwitchDefinition{SettingsSwitchBinding::ShowEditSelectionToolbar}};
}

SettingsItemDefinition drawingToolbarEditorItem() {
    return {
        QStringLiteral("interface.toolbar.drawing-toolbar-editor"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation toolbar settings")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Drag annotation tools to reorder them or stack them in the same toolbar position")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tool positions")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stack annotation tools"))},
        QStringLiteral("screenshot_toolbar/layout"),
        SettingsCustomDefinition{SettingsCustomRenderer::DrawingToolbarEditor}};
}

SettingsItemDefinition screenshotToolbarEditorItem() {
    return {QStringLiteral("interface.screenshot.screenshot-toolbar-editor"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot toolbar settings")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Drag screenshot tools to reorder them or stack them in the same toolbar "
                "position")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom screenshot toolbar")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tool positions")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stack screenshot tools"))},
            QStringLiteral("screenshot_toolbar/action_tools_layout"),
            SettingsCustomDefinition{SettingsCustomRenderer::ScreenshotToolbarEditor}};
}

SettingsItemDefinition imageEditingToolbarEditorItem() {
    return {QStringLiteral("interface.image-editing.image-editing-toolbar-editor"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing toolbar settings")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Drag tools to reorder, stack, or hide them on the image editing toolbar")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tool positions")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hidden tools"))},
            QStringLiteral("image_editing/action_tools_layout"),
            SettingsCustomDefinition{SettingsCustomRenderer::ImageEditingToolbarEditor}};
}

SettingsItemDefinition pinnedToolbarEditorItem() {
    return {QStringLiteral("interface.pin-to-screen.pinned-toolbar-editor"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen toolbar settings")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Drag pinned tools to reorder them or stack them in the same toolbar position")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom pinned toolbar")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hidden tools"))},
            QStringLiteral("pin_to_screen/action_tools_layout"),
            SettingsCustomDefinition{SettingsCustomRenderer::PinnedToolbarEditor}};
}

SettingsItemDefinition recordingToolbarEditorItem() {
    return {QStringLiteral("interface.screen-recording.recording-toolbar-editor"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording toolbar settings")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Drag recording tools to reorder, stack, or hide them on the recording toolbar")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom recording toolbar")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tool positions")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hidden tools"))},
            QStringLiteral("screen_recording/action_tools_layout"),
            SettingsCustomDefinition{SettingsCustomRenderer::RecordingToolbarEditor}};
}

SettingsItemDefinition floatingToolbarOpacityItem() {
    return {QStringLiteral("interface.floating-toolbar.opacity"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar opacity")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Set the floating toolbar opacity when the mouse is not hovering over it")),
            {},
            QStringLiteral("floating_toolbar/opacity"),
            SettingsSliderDefinition{SettingsSliderBinding::FloatingToolbarOpacity,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}};
}

SettingsItemDefinition floatingToolbarEditorItem() {
    return {QStringLiteral("interface.floating-toolbar.editor"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Floating toolbar settings")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Drag tools to reorder, group, or hide them on the floating toolbar")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hidden tools"))},
            QStringLiteral("floating_toolbar/layout"),
            SettingsCustomDefinition{SettingsCustomRenderer::FloatingToolbarEditor}};
}

SettingsItemDefinition radialMenuEditorItem() {
    return {QStringLiteral("wheel-menu.layout"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Wheel layout")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Drop tools into wheel sectors to arrange them")),
            {},
            storage::radialMenuLayoutKey(),
            SettingsCustomDefinition{SettingsCustomRenderer::RadialMenuEditor}};
}

SettingsItemDefinition floatingToolbarEnabledItem() {
    return {QStringLiteral("floating-toolbar.enabled"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show toolbar")),
            settingsText(
                QT_TRANSLATE_NOOP("SettingsCatalog", "Show the floating toolbar on the desktop")),
            {},
            QStringLiteral("floating_toolbar/enabled"),
            SettingsSwitchDefinition{SettingsSwitchBinding::FloatingToolbarEnabled}};
}

QVector<SettingsItemDefinition> pinTextStyleItems() {
    SettingsSelectDefinition font;
    font.binding = SettingsSelectBinding::PinTextFont;
    font.source = SettingsSelectSource::FontFamilies;
    font.options = {
        {QStringLiteral(""), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "System default"))}};
    return {
        {QStringLiteral("pin-to-screen.text-maximum-width"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum text width")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Limit the width of pinned text, including padding")),
         {},
         QStringLiteral("pin_to_screen/text_maximum_width"),
         SettingsIntegerDefinition{SettingsIntegerBinding::PinTextMaximumWidth,
                                   settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "px"))}},
        {QStringLiteral("pin-to-screen.text-font-family"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default text font")),
         settingsText(
             QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the default font for newly pinned text")),
         {},
         QStringLiteral("pin_to_screen/text_font_family"),
         font},
        {QStringLiteral("pin-to-screen.text-font-size"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default text font size")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Choose the default font size for newly pinned text")),
         {},
         QStringLiteral("pin_to_screen/text_font_size"),
         SettingsIntegerDefinition{SettingsIntegerBinding::PinTextFontSize,
                                   settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "px"))}},
        screenshotColorItem(
            QStringLiteral("pin-to-screen.text-color"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Default text color"),
            QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Use the theme text color until customized. Reset text style to restore it"),
            QStringLiteral("pin_to_screen/text_color"), SettingsColorBinding::PinTextColor),
        screenshotColorItem(
            QStringLiteral("pin-to-screen.text-background-color"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Background color"),
            QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Use the theme background until customized. Reset text style to restore it"),
            QStringLiteral("pin_to_screen/text_background_color"),
            SettingsColorBinding::PinTextBackgroundColor),
    };
}

SettingsItemDefinition pinBorderColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.border-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Border color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the border color of pinned screenshots"),
        QStringLiteral("pin_to_screen/border_color"), SettingsColorBinding::PinBorderColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window border"))});
}

SettingsItemDefinition pinShowBorderByDefaultItem() {
    return {
        QStringLiteral("interface.pin-to-screen.show-border-by-default"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show border by default")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show the border on new pinned windows")),
        {},
        QStringLiteral("pin_to_screen/show_border_by_default"),
        SettingsSwitchDefinition{SettingsSwitchBinding::PinShowBorderByDefault}};
}

SettingsItemDefinition pinBorderWidthItem() {
    return {QStringLiteral("interface.pin-to-screen.border-width"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Border width")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Set the border width of pinned windows in logical pixels")),
            {},
            QStringLiteral("pin_to_screen/border_width"),
            SettingsSliderDefinition{SettingsSliderBinding::PinBorderWidth,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "px"))}};
}

SettingsItemDefinition pinShowShadowByDefaultItem() {
    return {
        QStringLiteral("interface.pin-to-screen.show-shadow-by-default"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show shadow by default")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show the shadow on new pinned windows")),
        {},
        QStringLiteral("pin_to_screen/show_shadow_by_default"),
        SettingsSwitchDefinition{SettingsSwitchBinding::PinShowShadowByDefault}};
}

SettingsItemDefinition pinShadowColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.shadow-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Shadow color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the shadow color of pinned screenshots"),
        QStringLiteral("pin_to_screen/shadow_color"), SettingsColorBinding::PinShadowColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window shadow"))});
}

SettingsItemDefinition pinShadowActiveColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.shadow-active-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Shadow active color"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Set the shadow color of pinned screenshots while they have focus"),
        QStringLiteral("pin_to_screen/shadow_active_color"),
        SettingsColorBinding::PinShadowActiveColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window active shadow"))});
}

SettingsItemDefinition pinLockedShadowColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.locked-shadow-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Locked shadow color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the shadow color of locked pinned screenshots"),
        QStringLiteral("pin_to_screen/locked_shadow_color"),
        SettingsColorBinding::PinLockedShadowColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window locked shadow"))});
}

SettingsItemDefinition pinBorderActiveColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.border-active-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Border active color"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Set the border color of pinned screenshots while they have focus"),
        QStringLiteral("pin_to_screen/border_active_color"),
        SettingsColorBinding::PinBorderActiveColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window active border"))});
}

SettingsItemDefinition pinLockedBorderColorItem() {
    return screenshotColorItem(
        QStringLiteral("interface.pin-to-screen.locked-border-color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Locked border color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the border color of locked pinned screenshots"),
        QStringLiteral("pin_to_screen/locked_border_color"),
        SettingsColorBinding::PinLockedBorderColor,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window locked border"))});
}

SettingsItemDefinition trayEnabledItem() {
    return {QStringLiteral("interface.tray.enabled"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Enable tray")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Show the application icon and menu in the system tray")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "System tray"))},
            QStringLiteral("tray/enabled"),
            SettingsSwitchDefinition{SettingsSwitchBinding::TrayEnabled}};
}

SettingsItemDefinition trayIconItem() {
    SettingsRadioDefinition payload;
    payload.options = {
        {QStringLiteral("default"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-default.png")},
        {QStringLiteral("light"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Light")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-light.png")},
        {QStringLiteral("dark"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Dark")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-dark.png")},
        {QStringLiteral("snow-default"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Snowflake")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-snow-default.png")},
        {QStringLiteral("snow-light"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Snowflake light")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-snow-light.png")},
        {QStringLiteral("snow-dark"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Snowflake dark")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-snow-dark.png")},
    };
    return {QStringLiteral("interface.tray.icon"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Icon")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose the bundled icon used in the system tray")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray appearance"))},
            QStringLiteral("tray/icon"),
            payload};
}

#ifdef Q_OS_MACOS
SettingsItemDefinition trayUseSystemIconColorItem() {
    return {QStringLiteral("interface.tray.use-system-icon-color"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Let macOS control tray icon color")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Automatically adapt the icon color to the menu bar background. Uses the image's "
                "transparency as its shape and ignores its original colors")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray appearance"))},
            QStringLiteral("tray/use_system_icon_color"),
            SettingsSwitchDefinition{SettingsSwitchBinding::TrayUseSystemIconColor}};
}
#endif

SettingsItemDefinition trayCustomIconItem() {
    return {
        QStringLiteral("interface.tray.custom-icon"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom icon")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Enter or browse to a PNG or ICO file; invalid files use the selected bundled icon")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray icon path"))},
        QStringLiteral("tray/custom_icon"),
        SettingsFilePathDefinition{
            SettingsFilePathBinding::TrayCustomIcon,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Browse")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select tray icon")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Image files (*.png *.ico);;PNG images (*.png);;Icon files (*.ico)"))}};
}

SettingsItemDefinition trayDarkIconItem() {
    SettingsRadioDefinition payload = std::get<SettingsRadioDefinition>(trayIconItem().payload);
    payload.binding = SettingsRadioBinding::TrayDarkIcon;
    payload.options.prepend(
        {QStringLiteral("inherit"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Use regular icon settings")),
         QStringLiteral(":/snow-shot/app-icons/snow-shot-tray-default.png")});
    return {QStringLiteral("interface.tray.dark-icon"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Dark theme icon")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Choose the bundled icon used in dark theme, or reuse the regular icon settings")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray appearance"))},
            QStringLiteral("tray/dark_icon"),
            payload};
}

SettingsItemDefinition trayDarkCustomIconItem() {
    return {
        QStringLiteral("interface.tray.dark-custom-icon"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Dark theme custom icon")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Enter or browse to a PNG or ICO file for dark theme; invalid files use the selected "
            "bundled icon")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray icon path"))},
        QStringLiteral("tray/dark_custom_icon"),
        SettingsFilePathDefinition{
            SettingsFilePathBinding::TrayDarkCustomIcon,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Browse")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select dark theme tray icon")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Image files (*.png *.ico);;PNG images (*.png);;Icon files (*.ico)"))}};
}

#ifndef Q_OS_MACOS
SettingsItemDefinition applicationPriorityItem() {
    SettingsSelectDefinition payload;
    payload.options = {
        {QStringLiteral("normal"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Normal"))},
        {QStringLiteral("above_normal"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Above normal"))},
        {QStringLiteral("high"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "High"))},
        {QStringLiteral("real_time"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Real-time"))},
    };
    payload.binding = SettingsSelectBinding::ApplicationPriority;
    return {
        QStringLiteral("system.application-priority"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application priority")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose how much execution time the application receives")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Process priority")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Execution order"))},
        QStringLiteral("system/application_priority"),
        payload,
    };
}

#else
SettingsItemDefinition applicationQoSItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ApplicationQoS;
    payload.options = {
        {QStringLiteral("user_interactive"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Responsive"))},
        {QStringLiteral("user_initiated"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "User initiated"))},
        {QStringLiteral("default"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default"))},
        {QStringLiteral("utility"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Utility"))},
        {QStringLiteral("background"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Background"))},
    };
    return {
        QStringLiteral("system.application-qos"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Quality of service (QoS)")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Choose the scheduling level for the interface and application "
                               "workers. Changes take effect after restarting Snow Shot")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scheduling")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Responsiveness"))},
        QStringLiteral("system/application_qos"),
        payload,
    };
}
#endif

#ifdef Q_OS_WIN
SettingsItemDefinition powerQoSItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::PowerQoS;
    payload.options = {
        {QStringLiteral("performance"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Performance"))},
        {QStringLiteral("normal"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Normal"))},
        {QStringLiteral("power_saving"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Power saving"))},
    };
    return {
        QStringLiteral("system.power-qos"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Power QoS")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Choose how Windows throttles the application's execution speed")),
        {},
        QStringLiteral("system/power_qos"),
        payload,
    };
}
#endif

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
SettingsItemDefinition memoryOptimizationPolicyItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::MemoryOptimizationPolicy;
    payload.options = {
        {QStringLiteral("smart_control"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Smart control"))},
        {QStringLiteral("disabled"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))},
    };
    return {
        QStringLiteral("system.memory-optimization-policy"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Memory optimization policy")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Smart control releases unused heap memory while the app is "
                                       "idle. Active captures and pinned images are kept")),
        {},
        QStringLiteral("system/memory_optimization_policy"),
        payload,
    };
}
#endif

SettingsItemDefinition proxyItem() {
    SettingsSelectDefinition payload;
    payload.options = {
        {QStringLiteral("none"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "No proxy"))},
        {QStringLiteral("system"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Use system proxy"))},
        {QStringLiteral("manual"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Manual configuration"))},
    };
    payload.binding = SettingsSelectBinding::Proxy;
    return {
        QStringLiteral("network.proxy"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Proxy")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose how network requests connect through a proxy")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Network proxy"))},
        QStringLiteral("network/proxy"),
        payload,
    };
}

SettingsItemDefinition updateModeItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::UpdateMode;
    payload.options = {
        {QStringLiteral("manual"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Manual"))},
        {QStringLiteral("check"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Check automatically"))},
#ifndef Q_OS_MACOS
        {QStringLiteral("download"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Download automatically"))},
#endif
        {QStringLiteral("next_launch"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Auto-update on next launch"))},
    };
    return {QStringLiteral("updates.mode"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Updates")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Choose how updates are downloaded and installed")),
            {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Software updates"))},
            QStringLiteral("updates/mode"),
            payload};
}

#ifndef Q_OS_MACOS
SettingsItemDefinition screenshotApiModeItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ScreenshotApiMode;
    payload.options = {
        {QStringLiteral("auto"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Auto"))},
        {QStringLiteral("dxgi"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "DXGI"))},
        {QStringLiteral("wgc"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "WGC"))},
        {QStringLiteral("gdi"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "GDI"))},
    };
    return {
        QStringLiteral("screenshot.api-mode"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot capture API")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Choose the preferred API for screenshots and current-monitor "
                               "captures; auto uses WGC on HDR displays and GDI otherwise")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot API")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture backend"))},
        QStringLiteral("screenshot/api_mode"),
        payload,
    };
}

SettingsItemDefinition screenRecordingApiModeItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::ScreenRecordingApiMode;
    payload.options = {
        {QStringLiteral("dxgi"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "DXGI"))},
        {QStringLiteral("wgc"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "WGC"))},
        {QStringLiteral("gdi"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "GDI"))},
    };
    return {
        QStringLiteral("screen-recording.api-mode"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording capture API")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose the preferred capture API for screen recording")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture backend"))},
        QStringLiteral("screen_recording/api_mode"),
        payload,
    };
}

SettingsItemDefinition windowElementApiItem() {
    SettingsSelectDefinition payload;
    payload.binding = SettingsSelectBinding::WindowElementApi;
    payload.options = {
        {QStringLiteral("msaa"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "MSAA"))},
        {QStringLiteral("uia"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "UIA"))},
    };
    return {
        QStringLiteral("screenshot.window-element-api"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window element API")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "API for detecting window child elements")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Child elements"))},
        QStringLiteral("screenshot/window_element_api"),
        payload,
    };
}

#endif

SettingsItemDefinition historyRetentionModeItem() {
    return {
        QStringLiteral("history.enabled"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Retain screenshot history")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose whether to keep editable screenshot "
                                       "sessions, only final images, or no new history")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Save history"))},
        QStringLiteral("capture_history/retention_mode"),
        SettingsSelectDefinition{
            SettingsSelectBinding::HistoryRetentionMode,
            SettingsSelectSource::Fixed,
            {{QStringLiteral("full"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Keep full history"))},
             {QStringLiteral("results_only"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Keep results only"))},
             {QStringLiteral("disabled"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))}}},
    };
}

SettingsItemDefinition pinnedHistoryEnabledItem() {
    return {
        QStringLiteral("pinned-history.enabled"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Retain closed windows")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Keep closed windows available for restoration; "
                                       "disabling does not delete existing records")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Retain closed windows"))},
        QStringLiteral("pinned_history/enabled"),
        SettingsSwitchDefinition{SettingsSwitchBinding::PinnedHistoryEnabled},
    };
}

SettingsItemDefinition smartSelectionItem() {
    return {
        QStringLiteral("screenshot.smart-selection"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Smart selection")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Choose automatic window or window sub-element selection, or select manually")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Child elements")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "MSAA"))},
        QStringLiteral("screenshot_selection/smart_selection"),
        SettingsSelectDefinition{
            SettingsSelectBinding::SmartSelection,
            SettingsSelectSource::Fixed,
            {{QStringLiteral("window_sub_element"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window sub-element"))},
             {QStringLiteral("window"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window"))},
             {QStringLiteral("disabled"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))}}},
    };
}

SettingsItemDefinition trayMenuOptionsItem() {
    return {
        QStringLiteral("tray.menu-options"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Menu options")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose the functions shown in the system tray menu")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray menu"))},
        QStringLiteral("tray/menu_options"),
        SettingsCustomDefinition{SettingsCustomRenderer::TrayMenuOptions},
    };
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
SettingsItemDefinition translateSelectedTextItem() {
    return quickActionItem(
        QStringLiteral("quick.translate-selected-text"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Translate selected text"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Capture selected text and open it in translation"),
        {}, GlobalShortcutAction::TranslateSelectedText,
        []() { return outlined_icons::Translation(); });
}
#endif

#ifdef Q_OS_WIN
SettingsItemDefinition toggleWindowUnderCursorAlwaysOnTopItem() {
    return quickActionItem(
        QStringLiteral("quick.toggle-window-under-cursor-always-on-top"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Toggle always on top for the window under the cursor"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Toggle whether the window under the cursor stays above other windows"),
        {}, GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop,
        []() { return custom_outlined_icons::WindowUnderCursorAlwaysOnTop(); });
}
#endif

SettingsItemDefinition toggleGlobalShortcutsItem() {
    return quickActionItem(
        QStringLiteral("quick.toggle-global-hotkeys"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Disable/enable global shortcuts"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Turn every global shortcut off or back on; this shortcut stays active while global "
            "shortcuts are disabled"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toggle shortcuts"))},
        GlobalShortcutAction::ToggleGlobalShortcuts,
        []() { return custom_outlined_icons::Disabled(); }, SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Disable global shortcuts"), true});
}

SettingsItemDefinition toggleGlobalMouseItem() {
    return quickActionItem(
        QStringLiteral("quick.toggle-global-mouse"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Disable/enable global mouse"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pause or resume configured global mouse gestures"),
        {}, GlobalShortcutAction::ToggleGlobalMouse,
        []() { return custom_outlined_icons::Mouse(); }, SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Disable global mouse"), true});
}

SettingsItemDefinition toggleFocusedWindowRulesItem() {
    return quickActionItem(
        QStringLiteral("quick.toggle-disable-on-focused-fullscreen-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Toggle automatic disabling based on the focused window"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Turn the fullscreen and specific app rules on or off. This "
                          "shortcut stays active while automatic disabling is enabled"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fullscreen suppression"))},
        GlobalShortcutAction::ToggleFocusedWindowRules,
        []() { return custom_outlined_icons::ScreenshotFullScreen(); },
        SettingsShortcutAdjustment::None,
        {QT_TRANSLATE_NOOP("SettingsCatalog", "Automatic disabling based on the focused window"),
         true});
}

SettingsItemDefinition pinClipboardContentItem() {
    return quickActionItem(
        QStringLiteral("quick.pin-clipboard-content"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin clipboard content to screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin images, supported files, formatted text, or HTML "
                                             "from the clipboard to the screen"),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clipboard content")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin clipboard content to screen"))},
        GlobalShortcutAction::PinClipboardContent,
        []() { return custom_outlined_icons::PinClipboard(); });
}

SettingsItemDefinition restoreLastClosedWindowsItem() {
    return quickActionItem(
        QStringLiteral("quick.restore-last-closed-windows"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Restore last closed window"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Restore the most recently closed window in the current group"),
        {}, GlobalShortcutAction::RestoreLastClosedWindows,
        []() { return outlined_icons::History(); });
}

SettingsItemDefinition hideShowAllWindowsItem() {
    return quickActionItem(
        QStringLiteral("quick.hide-show-all-windows"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Hide/show all windows"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Hide or show all windows in the current group"), {},
        GlobalShortcutAction::HideShowAllWindows, []() { return outlined_icons::Eye(); });
}

SettingsItemDefinition pinSelectedFilesItem() {
    return quickActionItem(
        QStringLiteral("quick.pin-selected-files"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Pin selected files to screen"),
#ifdef Q_OS_MACOS
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Pin selected image or document files from Finder or the desktop to the screen"),
#else
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Pin selected image or document files from File Explorer or the desktop to the screen"),
#endif
        {}, GlobalShortcutAction::PinSelectedFiles,
        []() { return custom_outlined_icons::Select(); });
}

SettingsItemDefinition globalMouseItem(const QString& id, const char* title,
                                       SettingsGlobalMouseAction action,
                                       const QString& configurationKey) {
    return {id,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", title)),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", title)),
            {},
            configurationKey,
            SettingsGlobalMouseActionDefinition{action}};
}

SettingsItemDefinition fixedSelectItem(
    const QString& id, const char* title, const char* description, const QString& key,
    SettingsSelectBinding binding, QVector<SettingsOptionDefinition> options,
    QVector<TranslatableText> aliases = {},
    SettingsSelectDefinition::Control control = SettingsSelectDefinition::Control::Dropdown) {
    SettingsSelectDefinition payload;
    payload.binding = binding;
    payload.options = std::move(options);
    payload.control = control;
    return {id,  settingsText(title), settingsText(description), std::move(aliases),
            key, std::move(payload)};
}

SettingsItemDefinition switchItem(const QString& id, const char* title, const char* description,
                                  const QString& key, SettingsSwitchBinding binding,
                                  QVector<TranslatableText> aliases = {}) {
    return {id,
            settingsText(title),
            settingsText(description),
            std::move(aliases),
            key,
            SettingsSwitchDefinition{binding}};
}

SettingsItemDefinition directoryPathItem(const QString& id, const char* title,
                                         const char* description, const QString& key,
                                         SettingsDirectoryPathBinding binding,
                                         const char* dialogTitle) {
    return {id,
            settingsText(title),
            settingsText(description),
            {},
            key,
            SettingsDirectoryPathDefinition{
                binding, settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Browse")),
                settingsText(dialogTitle)}};
}

SettingsItemDefinition textFormatItem(const QString& id, const char* title, const char* description,
                                      const QString& key, SettingsTextBinding binding) {
    return {id,
            settingsText(title),
            settingsText(description),
            {},
            key,
            SettingsTextDefinition{binding}};
}

SettingsItemDefinition screenshotImageFormatItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot-output.image-format"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Image format"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose the format used for automatically saved image files"),
        QStringLiteral("screenshot/image_format"), SettingsSelectBinding::ScreenshotImageFormat,
        {{QStringLiteral("png"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "PNG"))},
         {QStringLiteral("jpeg"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "JPEG"))},
         {QStringLiteral("bmp"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "BMP"))},
         {QStringLiteral("webp"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "WebP"))},
         {QStringLiteral("jxl"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "JPEG XL"))},
         {QStringLiteral("avif"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "AVIF"))},
         {QStringLiteral("tiff"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "TIFF"))},
         {QStringLiteral("pdf"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "PDF"))}});
}

SettingsItemDefinition screenshotCompressionLevelItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot-output.compression-level"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Compression level"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Choose the compression effort used for image output and history results"),
        QStringLiteral("screenshot/compression_level"),
        SettingsSelectBinding::ScreenshotCompressionLevel,
        {{QStringLiteral("low"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Low"))},
         {QStringLiteral("medium"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium"))},
         {QStringLiteral("high"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "High"))}});
}

SettingsItemDefinition screenshotImageQualityItem() {
    return {
        QStringLiteral("screenshot-output.image-quality"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image quality")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Set quality for image files saved outside the Snow Shot dialog")),
        {},
        QStringLiteral("screenshot/image_quality"),
        SettingsSliderDefinition{SettingsSliderBinding::ScreenshotImageQuality,
                                 settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))},
    };
}

SettingsItemDefinition ocrFillStyleItem() {
    return fixedSelectItem(
        QStringLiteral("interface.text-recognition.fill-style"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Fill style"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose how the area behind recognized text is filled"),
        QStringLiteral("text_recognition/fill_style"), SettingsSelectBinding::OcrFillStyle,
        {{QStringLiteral("blur"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Blur"))},
         {QStringLiteral("background_fill"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Background fill"))}});
}

SettingsItemDefinition showTextHighlightingItem() {
    return switchItem(
        QStringLiteral("interface.text-recognition.show-text-highlighting"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Show text highlighting"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Add a mask to highlight text recognition results"),
        QStringLiteral("text_recognition/show_text_highlighting"),
        SettingsSwitchBinding::ShowTextHighlighting);
}

SettingsItemDefinition screenshotSaveAsFileDialogItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot.save-as-file-dialog"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Save as file dialog"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the dialog used for manual image saves"),
        QStringLiteral("screenshot/save_as_file_dialog"),
        SettingsSelectBinding::ScreenshotSaveAsFileDialog,
        {{QStringLiteral("system"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "System"))},
         {QStringLiteral("snow_shot"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Snow Shot"))}});
}

QVector<SettingsItemDefinition> exportTaskItems() {
    using storage::ExportTrigger;
    const auto item = [](ExportTrigger trigger, TranslatableText title,
                         TranslatableText description) {
        const auto& row = storage::exportTaskRow(trigger);
        SettingsMultiSelectDefinition payload;
        payload.binding = exportTaskBinding(trigger);
        payload.placeholder = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select tasks"));
        for (const auto& option : storage::exportTaskOptions(trigger))
            payload.options.push_back({option.id.toString(), settingsText(option.label)});
        const QString key = row.key.toString();
        return SettingsItemDefinition{
            QString(key).replace(u'/', u'.'), title, description, {}, key, std::move(payload)};
    };
    return {
        item(ExportTrigger::ScreenshotCopy,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after copying a screenshot")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Applies to all screenshots copied to the clipboard"))),
        item(ExportTrigger::ScreenshotSave,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after saving a screenshot")),
             settingsText(QT_TRANSLATE_NOOP(
                 "SettingsCatalog", "Runs after each successful Quick save or Save as file"))),
        item(ExportTrigger::ScreenshotPin,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Run after pinning a screenshot to the screen")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Applies to pins created from the screenshot window"))),
        item(ExportTrigger::ScreenshotPrint,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after printing a screenshot")),
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Runs after the print job is submitted"))),
#ifdef Q_OS_MACOS
        item(ExportTrigger::ScreenshotAirDrop,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Run after sharing a screenshot via AirDrop")),
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Runs when AirDrop confirms sharing"))),
#endif
        item(ExportTrigger::ScreenshotUpload,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after uploading a screenshot")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Runs after a successful manual cloud upload"))),
        item(
            ExportTrigger::PinnedCopy,
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after copying a pinned window")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Applies when Copy current view copies an image"))),
        item(ExportTrigger::PinnedSave,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Run after saving a pinned window")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Runs after each successful individual save"))),
        item(ExportTrigger::PinnedPrint,
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Run after printing a pinned window")),
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Runs after the print job is submitted"))),
#ifdef Q_OS_MACOS
        item(ExportTrigger::PinnedAirDrop,
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Run after sharing a pinned window via AirDrop")),
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Runs when AirDrop confirms sharing"))),
#endif
        item(ExportTrigger::PinnedUpload,
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Run after uploading a pinned window")),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Runs after a successful manual cloud upload"))),
    };
}

SettingsItemDefinition screenshotCopyFileItem() {
    return switchItem(
        QStringLiteral("screenshot.copy-image-file-to-clipboard"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Copy image file to clipboard"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Copy both the image and its exported file to the clipboard"),
        QStringLiteral("screenshot/copy_image_file_to_clipboard"),
        SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard);
}

QVector<SettingsItemDefinition> screenshotOutputItems() {
    QVector<SettingsOptionDefinition> paperSizes;
    for (const auto& paper : pdf::papers) {
        if (paper.size != pdf::PaperSize::Custom)
            paperSizes.append({paper.key.toString(), pdfPaperLabel(paper.size)});
    }
    return {
        screenshotCopyFileItem(),
        screenshotSaveAsFileDialogItem(),
        switchItem(QStringLiteral("screenshot.show-save-result"),
                   QT_TRANSLATE_NOOP("SettingsCatalog", "Show save result"),
                   QT_TRANSLATE_NOOP(
                       "SettingsCatalog",
                       "Keep the Snow Shot save dialog open after saving to show the result"),
                   QStringLiteral("screenshot/show_save_result"),
                   SettingsSwitchBinding::ScreenshotShowSaveResult),
        directoryPathItem(
            QStringLiteral("screenshot-output.image-save-directory"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Image save directory"),
            QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Choose where images are written for automatic save and copy-file actions"),
            QStringLiteral("screenshot/image_save_directory"),
            SettingsDirectoryPathBinding::ScreenshotImageDirectory,
            QT_TRANSLATE_NOOP("SettingsCatalog", "Select image save directory")),
        screenshotImageFormatItem(),
        screenshotCompressionLevelItem(),
        screenshotImageQualityItem(),
        fixedSelectItem(QStringLiteral("screenshot-output.pdf-page-size"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Default PDF page size"),
                        QT_TRANSLATE_NOOP("SettingsCatalog",
                                          "Choose a standard paper size or match the image size"),
                        QStringLiteral("screenshot/pdf_page_size"),
                        SettingsSelectBinding::ScreenshotPdfPageSize, std::move(paperSizes)),
        fixedSelectItem(QStringLiteral("screenshot-output.pdf-orientation"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "PDF paper orientation"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Applies to standard paper sizes"),
                        QStringLiteral("screenshot/pdf_orientation"),
                        SettingsSelectBinding::ScreenshotPdfOrientation,
                        {{QStringLiteral("portrait"),
                          {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Portrait")}},
                         {QStringLiteral("landscape"),
                          {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Landscape")}}},
                        {}, SettingsSelectDefinition::Control::Segmented),
        textFormatItem(
            QStringLiteral("screenshot-output.manual-filename-format"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Manual save image filename format"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Set the generated filename used when saving an image as a file"),
            QStringLiteral("screenshot/manual_save_filename_format"),
            SettingsTextBinding::ScreenshotManualFilenameFormat),
        textFormatItem(
            QStringLiteral("screenshot-output.auto-filename-format"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Auto-save image filename format"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Set the generated filename used by automatic image file saves"),
            QStringLiteral("screenshot/auto_save_filename_format"),
            SettingsTextBinding::ScreenshotAutoFilenameFormat),
        {QStringLiteral("screenshot-output.cloud-upload"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cloud upload")),
         settingsText(
             QT_TRANSLATE_NOOP("SettingsCatalog", "Configure S3-compatible upload destinations")),
         {},
         QStringLiteral("cloud_upload/configuration"),
         SettingsCustomDefinition{SettingsCustomRenderer::CloudUploadConfigurations}},
    };
}

QVector<SettingsItemDefinition> videoOutputItems() {
    return {
        directoryPathItem(
            QStringLiteral("screen-recording-output.video-save-directory"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Video save directory"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Choose where recording output files are written"),
            QStringLiteral("screen_recording/video_save_directory"),
            SettingsDirectoryPathBinding::ScreenRecordingVideoDirectory,
            QT_TRANSLATE_NOOP("SettingsCatalog", "Select video save directory")),
        textFormatItem(
            QStringLiteral("screen-recording-output.video-filename-format"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Video filename format"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Set the generated filename used for recording output files"),
            QStringLiteral("screen_recording/video_filename_format"),
            SettingsTextBinding::ScreenRecordingVideoFilenameFormat),
    };
}

SettingsItemDefinition screenshotOcrActionItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot.auto-execute-after-text-recognition"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto execute after text recognition"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose what happens automatically when text recognition completes"),
        QStringLiteral("screenshot/auto_execute_after_text_recognition"),
        SettingsSelectBinding::ScreenshotOcrAction,
        {
            {QStringLiteral("no_action"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "No action"))},
            {QStringLiteral("copy_text"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy text"))},
            {QStringLiteral("copy_text_and_end_screenshot"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy text and end screenshot"))},
            {QStringLiteral("quick_copy_text"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy text (global)"))},
            {QStringLiteral("quick_copy_text_and_end_screenshot"),
             settingsText(
                 QT_TRANSLATE_NOOP("SettingsCatalog", "Copy text and end screenshot (global)"))},
            {QStringLiteral("enable_edit_mode"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Enable edit mode"))},
        });
}

SettingsItemDefinition quickSelectionModificationItem() {
    return switchItem(
        QStringLiteral("screenshot.quick-selection-modification"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Quick selection modification"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Allow resizing the selection from its borders while non-move tools are active"),
        QStringLiteral("screenshot/quick_selection_modification"),
        SettingsSwitchBinding::ScreenshotQuickSelectionModification);
}

SettingsItemDefinition preciseScrollingCropItem() {
    return switchItem(
        QStringLiteral("screenshot.precise-scrolling-crop"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Precise cropping for scrolling screenshots"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Crop the image based on the actual distance the mouse moves for finer "
                          "control over the crop position"),
        QStringLiteral("screenshot/precise_scrolling_crop"),
        SettingsSwitchBinding::ScreenshotPreciseScrollingCrop);
}

SettingsItemDefinition hiDpiImageScalingItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot.hidpi-image-scaling"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "HiDPI image scaling"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Automatically downscale exported screenshots based on the display "
                          "scale factor. Enabling this option will blur the image, so use it "
                          "with caution"),
        QStringLiteral("screenshot/hidpi_image_scaling"),
        SettingsSelectBinding::ScreenshotHiDpiImageScaling,
        {
            {QStringLiteral("disabled"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))},
            {QStringLiteral("auto"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Auto"))},
            {QStringLiteral("125"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 80% (125%)"))},
            {QStringLiteral("150"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 66.7% (150%)"))},
            {QStringLiteral("175"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 57.1% (175%)"))},
            {QStringLiteral("200"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 50% (200%)"))},
            {QStringLiteral("225"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 44.4% (225%)"))},
            {QStringLiteral("250"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 40% (250%)"))},
            {QStringLiteral("275"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 36.4% (275%)"))},
            {QStringLiteral("300"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 33.3% (300%)"))},
            {QStringLiteral("325"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 30.8% (325%)"))},
            {QStringLiteral("350"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale down to 28.6% (350%)"))},
        });
}

SettingsItemDefinition selectionResizeModeItem() {
    return fixedSelectItem(
        QStringLiteral("screenshot.selection-resize-mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Selection resize mode"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Choose how the dragged selection border follows the mouse while resizing"),
        QStringLiteral("screenshot/selection_resize_mode"),
        SettingsSelectBinding::ScreenshotSelectionResizeMode,
        {
            {QStringLiteral("follow_mouse_movement"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Follow mouse movement"))},
            {QStringLiteral("follow_mouse_position"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Follow mouse position"))},
        });
}

#ifndef Q_OS_MACOS
SettingsItemDefinition screenshotRestoreOriginalScreenColorsItem() {
    return switchItem(
        QStringLiteral("screenshot.restore-original-screen-colors"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Restore original screen colors"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Reverse supported full-screen color filters in screenshots"),
        QStringLiteral("screenshot/restore_original_screen_colors"),
        SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors);
}

#endif

SettingsMultiSelectDefinition screenshotScenarios(SettingsMultiSelectBinding binding) {
    SettingsMultiSelectDefinition payload;
    payload.binding = binding;
    payload.placeholder = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select scenarios"));
    payload.options = {
        {QStringLiteral("normal_screenshot"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Normal screenshot"))},
        {QStringLiteral("current_monitor"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Current monitor"))},
        {QStringLiteral("focused_window"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Focused window"))},
        {QStringLiteral("repeat_last_capture"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Last screenshot selection"))},
    };
    return payload;
}

SettingsItemDefinition screenshotShowCursorItem() {
    return {
        QStringLiteral("screenshot.capture-cursor"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show cursor")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Choose when to show the captured mouse cursor by default")),
        {},
        QStringLiteral("screenshot/capture_cursor"),
        screenshotScenarios(SettingsMultiSelectBinding::ScreenshotShowCursor),
    };
}

SettingsItemDefinition screenshotCaptureUiInScrollingScreenshotItem() {
    return switchItem(
        QStringLiteral("screenshot.capture-ui-in-scrolling-screenshot"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Capture UI during scrolling screenshots"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Include the screenshot window and its toolbar in the stitched "
                          "scrolling screenshot"),
        QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot"),
        SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot);
}

SettingsItemDefinition screenshotShutterSoundNotificationItem() {
    return {
        QStringLiteral("screenshot.shutter-sound-notification"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Shutter sound notification")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Choose when to play the shutter sound")),
        {},
        QStringLiteral("screenshot/shutter_sound_notification"),
        screenshotScenarios(SettingsMultiSelectBinding::ScreenshotShutterSoundNotification),
    };
}

SettingsItemDefinition screenshotPlayShutterSoundOnExportItem() {
    return switchItem(
        QStringLiteral("screenshot.play-shutter-sound-on-export"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Play shutter sound on export"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Applies when Normal screenshot is selected"),
        QStringLiteral("screenshot/play_shutter_sound_on_export"),
        SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport);
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
SettingsItemDefinition screenshotAutoRecognizeQrCodeItem() {
    return switchItem(
        QStringLiteral("screenshot.auto-recognize-qr-code"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto-recognize QR code"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Recognize QR codes automatically after confirming the screenshot selection area"),
        QStringLiteral("screenshot/auto_recognize_qr_code"),
        SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode);
}
#endif

SettingsItemDefinition screenshotConfirmBeforeExitingViaShortcutItem() {
    return switchItem(
        QStringLiteral("screenshot.confirm-before-exiting-via-shortcut"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Confirm before exiting screenshot via shortcut"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Ask for confirmation when using the cancel screenshot shortcut"),
        QStringLiteral("screenshot/confirm_before_exiting_via_shortcut"),
        SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut);
}

SettingsItemDefinition drawingAutomaticallySelectNewlyCreatedElementsItem() {
    return switchItem(
        QStringLiteral("drawing.automatically-select-newly-created-elements"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Automatically select newly created elements"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Select each newly created element while keeping the current drawing tool active"),
        QStringLiteral("drawing/automatically_select_newly_created_elements"),
        SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements);
}

QVector<SettingsOptionDefinition> drawingSelectableToolOptions() {
    return {
        {QStringLiteral("shape"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Shape tool"))},
        {QStringLiteral("speech-bubble"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Speech bubble"))},
        {QStringLiteral("arrow"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Arrow"))},
        {QStringLiteral("line"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Line"))},
        {QStringLiteral("distance"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Distance annotation"))},
        {QStringLiteral("angle"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Angle annotation"))},
        {QStringLiteral("bracket"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Symbol annotation"))},
        {QStringLiteral("free-draw"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Brush"))},
        {QStringLiteral("rectangle-highlight"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Rectangle highlight"))},
        {QStringLiteral("pen-highlight"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Brush highlight"))},
        {QStringLiteral("spotlight"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Spotlight"))},
        {QStringLiteral("magnifier"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Magnifier"))},
        {QStringLiteral("rectangle-filter"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Rectangle mosaic"))},
        {QStringLiteral("pen-filter"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Brush mosaic"))},
        {QStringLiteral("text"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text"))},
        {QStringLiteral("serial-number"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Sequence number"))},
    };
}

SettingsItemDefinition drawingAutomaticSelectionExcludedToolsItem() {
    SettingsMultiSelectDefinition payload;
    payload.binding = SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools;
    payload.options = drawingSelectableToolOptions();
    return {
        QStringLiteral("drawing.automatic-selection-excluded-tools"),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Tools excluded from automatic selection")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Do not automatically select elements created with these tools")),
        {},
        QStringLiteral("drawing/automatic_selection_excluded_tools"),
        std::move(payload),
    };
}

SettingsItemDefinition drawingQuickSelectionItem() {
    SettingsMultiSelectDefinition payload;
    payload.options = drawingSelectableToolOptions();
    payload.options.append(
        {QStringLiteral("eraser"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Eraser"))});
    payload.options.append({QStringLiteral("watermark"),
                            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Watermark"))});
    return {
        QStringLiteral("drawing.quick-selection-disabled-tools"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Tools that forbid quick selection of same-type elements")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Prevent left-click selection of matching elements while these tools are active")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Quick selection"))},
        QStringLiteral("drawing/quick_selection_disabled_tools"),
        std::move(payload),
    };
}

SettingsItemDefinition drawingDeleteTextAfterCursorItem() {
    return switchItem(
        QStringLiteral("drawing.delete-text-after-cursor"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Delete text after the cursor"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "While editing text, press Delete to remove selected text or the "
                          "character after the cursor"),
        QStringLiteral("drawing/delete_text_after_cursor"),
        SettingsSwitchBinding::DrawingDeleteTextAfterCursor);
}

SettingsItemDefinition drawingCursorModeItem() {
    return fixedSelectItem(
        QStringLiteral("drawing.crosshair-cursor-type"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Crosshair cursor type"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose how the cursor previews the active tool's stroke"),
        storage::drawing_cursor::configurationKey(), SettingsSelectBinding::DrawingCursorMode,
        {
            {storage::drawing_cursor::plain.toString(),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Plain"))},
            {storage::drawing_cursor::strokePreview.toString(),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stroke style preview"))},
            {storage::drawing_cursor::brushTipPreview.toString(),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Brush tip style preview"))},
        });
}

SettingsItemDefinition drawingRememberLastUsedToolItem() {
    return switchItem(QStringLiteral("drawing.remember-last-used-tool"),
                      QT_TRANSLATE_NOOP("SettingsCatalog", "Remember last used tool"),
                      QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Start new screenshot sessions and pin-to-screen "
                                        "annotation mode with the last used annotation tool "
                                        "instead of the move tool"),
                      QStringLiteral("drawing/remember_last_used_tool"),
                      SettingsSwitchBinding::DrawingRememberLastUsedTool,
                      {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Last used tool"))});
}

SettingsItemDefinition drawingAlwaysShowFirstToolbarGroupButtonItem() {
    return switchItem(
        QStringLiteral("drawing.always-show-first-toolbar-group-button"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Keep group main buttons visible"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Each group's main button shows the active tool's icon and tooltip. "
            "When the group has no active tool, it shows the first item in its popover"),
        QStringLiteral("drawing/always_show_first_toolbar_group_button"),
        SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton,
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Last used tool"))});
}

SettingsItemDefinition pinZoomModeItem() {
    return fixedSelectItem(
        QStringLiteral("pin-to-screen.mouse-wheel-zoom-mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse wheel zoom mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose the fixed point used when zooming a pinned screenshot"),
        QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode"),
        SettingsSelectBinding::PinMouseWheelZoomMode,
        {
            {QStringLiteral("mouse_position"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Center on mouse position"))},
            {QStringLiteral("top_left"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fix top-left corner"))},
            {QStringLiteral("top_right"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fix top-right corner"))},
            {QStringLiteral("bottom_left"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fix bottom-left corner"))},
            {QStringLiteral("bottom_right"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fix bottom-right corner"))},
            {QStringLiteral("center"),
             settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Fix center point"))},
        });
}

SettingsItemDefinition saveRecognitionResultAsImageItem() {
    return switchItem(QStringLiteral("text-recognition.save-recognition-result-as-image"),
                      QT_TRANSLATE_NOOP("SettingsCatalog", "Export recognition result as image"),
                      QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Include recognition results when exporting an image with "
                                        "the text recognition tool active"),
                      QStringLiteral("text_recognition/save_recognition_result_as_image"),
                      SettingsSwitchBinding::SaveRecognitionResultAsImage);
}

SettingsItemDefinition showOriginalImagePreviewItem() {
    return switchItem(
        QStringLiteral("text-recognition.show-original-image-preview"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Show original image preview"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Display the original image beside recognition and translation results"),
        QStringLiteral("text_recognition/show_original_image_preview"),
        SettingsSwitchBinding::ShowOriginalImagePreview);
}

QVector<SettingsOptionDefinition> ocrSelectOptions(const QVector<OcrTextOption>& options) {
    QVector<SettingsOptionDefinition> result;
    result.reserve(options.size());
    for (const auto& option : options) {
        result.append({option.value, {kOcrTextOptionsTranslationContext, option.label}});
    }
    return result;
}

SettingsItemDefinition defaultOcrFormattingItem() {
    return fixedSelectItem(
        QStringLiteral("text-recognition.default-formatting"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Default formatting"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Apply to recognized text when editing or copying"),
        QStringLiteral("text_recognition/default_formatting"),
        SettingsSelectBinding::OcrDefaultFormatting, ocrSelectOptions(ocrFormattingOptions()));
}

SettingsItemDefinition defaultOcrPunctuationItem() {
    return fixedSelectItem(
        QStringLiteral("text-recognition.default-punctuation"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Default punctuation"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Apply to recognized text when editing or copying"),
        QStringLiteral("text_recognition/default_punctuation"),
        SettingsSelectBinding::OcrDefaultPunctuation, ocrSelectOptions(ocrPunctuationOptions()));
}

SettingsItemDefinition pinShowWindowButtonsItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.show-window-buttons"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Show window buttons"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Show the annotation and close buttons in the upper-right corner of pinned windows"),
        QStringLiteral("pin_to_screen/show_window_buttons"),
        SettingsSwitchBinding::PinShowWindowButtons);
}

SettingsItemDefinition pinShakeWindowToHideOthersItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.shake-window-to-hide-others"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Shake a window to hide/show other windows"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Rapidly drag a pinned window back and forth to show hidden pinned "
                          "windows in the current group, or hide the other pinned windows when "
                          "none are hidden"),
        QStringLiteral("pin_to_screen/shake_window_to_hide_others"),
        SettingsSwitchBinding::PinShakeWindowToHideOthers);
}

SettingsItemDefinition pinExitAnnotationModeBeforeClosingItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.exit-annotation-mode-before-closing"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Exit annotation mode before closing"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Exit annotation mode and keep the pinned window open when closing"),
        QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing"),
        SettingsSwitchBinding::PinExitAnnotationModeBeforeClosing);
}

SettingsItemDefinition pinConfirmBeforeClosingWindowItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.confirm-before-closing-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Confirm before closing window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Ask for confirmation before closing a pinned window"),
        QStringLiteral("pin_to_screen/confirm_before_closing_window"),
        SettingsSwitchBinding::PinConfirmBeforeClosingWindow);
}

SettingsItemDefinition pinConfirmBeforeDestroyingWindowItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.confirm-before-destroying-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Confirm before destroying window"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Ask for confirmation before permanently destroying a pinned window"),
        QStringLiteral("pin_to_screen/confirm_before_destroying_window"),
        SettingsSwitchBinding::PinConfirmBeforeDestroyingWindow);
}

SettingsItemDefinition pinAutomaticOcrItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.automatic-text-recognition"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Automatic text recognition"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Recognize text automatically when a pinned screenshot is created"),
        QStringLiteral("pin_to_screen/automatic_text_recognition"),
        SettingsSwitchBinding::PinAutomaticTextRecognition);
}

SettingsItemDefinition pinQuickTextSelectionItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.text-selection-on-recognition-results"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Quick text selection"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Drag to select text directly in a pinned window even when recognition "
                          "results are hidden."),
        QStringLiteral("pin_to_screen/text_selection_on_recognition_results"),
        SettingsSwitchBinding::PinQuickTextSelection);
}

SettingsItemDefinition pinDuplicateContentItem() {
    return fixedSelectItem(
        QStringLiteral("pin-to-screen.duplicate-content-action"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "When pinning duplicate content"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Choose what happens when the clipboard content or selected file is already pinned"),
        QStringLiteral("pin_to_screen/duplicate_content_action"),
        SettingsSelectBinding::PinDuplicateContentAction,
        {{QStringLiteral("none"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "None"))},
         {QStringLiteral("shake_window"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Shake window"))},
         {QStringLiteral("restore_last_closed_window"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restore last closed window"))},
         {QStringLiteral("repeat_action"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Repeat action"))}});
}

SettingsItemDefinition pinImageScalingEffectItem() {
    return fixedSelectItem(
        QStringLiteral("pin-to-screen.image-scaling-effect"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Image scaling effect"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Sharp keeps pixel edges crisp when enlarging. Both modes smooth reductions"),
        QStringLiteral("pin_to_screen/image_scaling_effect"),
        SettingsSelectBinding::PinImageScalingEffect,
        {{QStringLiteral("smooth"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Smooth"))},
         {QStringLiteral("sharp"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Sharp"))}});
}

SettingsItemDefinition pinRectangularTextSelectionItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.rectangular-text-selection-when-displayed"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Rectangular text selection when text is displayed"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Drag from a blank area to select text in a rectangle"),
        QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"),
        SettingsSwitchBinding::PinRectangularTextSelectionWhenDisplayed);
}

SettingsItemDefinition pinQuickTextAnnotationItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.quick-annotation-for-selected-text"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Quick annotation for selected text"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Show the annotation toolbar when you select text with recognition "
                          "results hidden"),
        QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"),
        SettingsSwitchBinding::PinQuickAnnotationForSelectedText);
}

SettingsItemDefinition pinWheelOpacityStepItem() {
    return {QStringLiteral("pin-to-screen.mouse-wheel-opacity-step"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse wheel opacity step")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Set how much Ctrl+mouse wheel changes pinned window opacity")),
            {},
            QStringLiteral("pin_to_screen/mouse_wheel_opacity_step"),
            SettingsSliderDefinition{SettingsSliderBinding::PinMouseWheelOpacityStep,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}};
}

SettingsItemDefinition pinWheelZoomStepItem() {
    return {QStringLiteral("pin-to-screen.mouse-wheel-zoom-step"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse wheel zoom step")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Set the zoom percentage levels used by the mouse wheel")),
            {},
            QStringLiteral("pin_to_screen/mouse_wheel_zoom_step"),
            SettingsSliderDefinition{SettingsSliderBinding::PinMouseWheelZoomStep,
                                     settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}};
}

SettingsItemDefinition pinAutoResizeItem() {
    return switchItem(
        QStringLiteral("pin-to-screen.auto-resize-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto resize window"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Resize scrolling screenshots automatically to remain inside the monitor"),
        QStringLiteral("pin_to_screen/auto_resize_window"),
        SettingsSwitchBinding::PinAutoResizeWindow);
}

SettingsItemDefinition pinIgnoredExportImageProcessingItem() {
    SettingsMultiSelectDefinition payload;
    payload.binding = SettingsMultiSelectBinding::PinIgnoredExportImageProcessing;
    payload.options = {
        {QStringLiteral("opacity"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Opacity"))},
        {QStringLiteral("scale"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Scale"))},
        {QStringLiteral("transform"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Transform"))},
    };
    payload.placeholder =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image processing options"));
    return {
        QStringLiteral("pin-to-screen.ignore-image-processing-on-export"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Ignore image processing on export")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Transform includes rotation and both flips")),
        {},
        QStringLiteral("pin_to_screen/ignore_image_processing_on_export"),
        std::move(payload),
    };
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
SettingsItemDefinition originalImageTranslationItem() {
    return switchItem(
        QStringLiteral("translation.original-image"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Show translation on the original image by default"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Open the plain-text editor first when this setting is off"),
        QStringLiteral("screenshot_translation/original_image_translation"),
        SettingsSwitchBinding::OriginalImageTranslation);
}

SettingsItemDefinition copyTranslationResultsAsImageItem() {
    return switchItem(
        QStringLiteral("translation.copy-results-as-image"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Copy translation results as an image"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Copy the full translation result as an image when no text is selected"),
        QStringLiteral("screenshot_translation/copy_translation_results_as_image"),
        SettingsSwitchBinding::CopyTranslationResultsAsImage);
}
#endif

QVector<SettingsOptionDefinition> trayClickActionOptions() {
    return {
        {QStringLiteral("none"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "None"))},
        {QStringLiteral("screenshot"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot"))},
        {QStringLiteral("show_main_window"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show main window"))},
        {QStringLiteral("screenshot_copy"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard"))},
        {QStringLiteral("screenshot_fixed"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"))},
        {QStringLiteral("pin_clipboard_content"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin clipboard content to screen"))},
        {QStringLiteral("restore_last_closed_windows"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restore last closed window"))},
        {QStringLiteral("hide_show_all_windows"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hide/show all windows"))},
        {QStringLiteral("open_capture_history"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Open screenshot history"))},
        {QStringLiteral("open_pin_to_screen_management"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Open pin to screen management"))},
        {QStringLiteral("open_function_settings"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Open screenshot settings"))},
    };
}

SettingsItemDefinition trayLeftClickItem() {
    return fixedSelectItem(
        QStringLiteral("tray.left-click-action"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Left-click action"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose what left-clicking the tray icon does"),
        QStringLiteral("tray/left_click_action"), SettingsSelectBinding::TrayLeftClickAction,
        trayClickActionOptions());
}

#ifndef Q_OS_MACOS
SettingsItemDefinition trayMiddleClickItem() {
    return fixedSelectItem(
        QStringLiteral("tray.middle-click-action"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Middle mouse button action"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose what middle-clicking the tray icon does"),
        QStringLiteral("tray/middle_click_action"), SettingsSelectBinding::TrayMiddleClickAction,
        trayClickActionOptions());
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
QVector<SettingsOptionDefinition> translationLanguageOptions(bool source) {
    QVector<SettingsOptionDefinition> options;
    if (source)
        options.append({QStringLiteral("auto"),
                        {"TranslationLanguages",
                         QT_TRANSLATE_NOOP("TranslationLanguages", "Auto-detect language")}});
    for (const auto& language : translation::translationLanguages())
        options.append(
            {QString::fromLatin1(language.code), {"TranslationLanguages", language.name}});
    return options;
}

SettingsItemDefinition translationServiceItem() {
    auto item = fixedSelectItem(
        QStringLiteral("translation.service"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Translation service"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the translation service or AI model"),
        QStringLiteral("screenshot_translation/model"), SettingsSelectBinding::TranslationService,
        {});
    std::get<SettingsSelectDefinition>(item.payload).source =
        SettingsSelectSource::TranslationServices;
    return item;
}

SettingsItemDefinition translationLayoutProcessingItem() {
    return fixedSelectItem(
        QStringLiteral("translation.layout-processing"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Layout processing"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Group recognized text before translating"),
        QStringLiteral("screenshot_translation/layout_processing"),
        SettingsSelectBinding::TranslationLayoutProcessing,
        {{QStringLiteral("smart_merge"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Smart merge"))},
         {QStringLiteral("original"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Original"))}});
}
#endif

QVector<SettingsOptionDefinition> clarityOptions(bool includeHighRes) {
    QVector<SettingsOptionDefinition> options;
    if (includeHighRes) {
        options.push_back(
            {QStringLiteral("4k"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "4K"))});
        options.push_back(
            {QStringLiteral("2k"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "2K"))});
    }
    options.push_back(
        {QStringLiteral("1080p"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "1080p"))});
    options.push_back(
        {QStringLiteral("720p"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "720p"))});
    options.push_back(
        {QStringLiteral("480p"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "480p"))});
    return options;
}

QVector<SettingsOptionDefinition> frameRateOptions(std::initializer_list<int> frameRates) {
    QVector<SettingsOptionDefinition> options;
    options.reserve(static_cast<qsizetype>(frameRates.size()));
    for (int frameRate : frameRates) {
        options.push_back({frameRate, {}});
        options.last().label =
            frameRate == 83    ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "83"))
            : frameRate == 120 ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "120"))
            : frameRate == 60  ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "60"))
            : frameRate == 30  ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "30"))
            : frameRate == 24  ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "24"))
            : frameRate == 15  ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "15"))
            : frameRate == 10  ? settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "10"))
                               : settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "5"));
    }
    return options;
}

QVector<SettingsItemDefinition> screenRecordingVideoItems() {
    constexpr auto defaultDevice =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default device"));
    SettingsSelectDefinition microphone;
    microphone.binding = SettingsSelectBinding::ScreenRecordingMicrophoneDevice;
    microphone.source = SettingsSelectSource::LocalDevices;
    microphone.placeholder = defaultDevice;
    microphone.fitPopupToContents = true;
    microphone.options = {{QStringLiteral(""), defaultDevice}};
    return {
        fixedSelectItem(
            QStringLiteral("screen-recording.clarity"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording clarity"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Scale recordings that exceed the selected maximum resolution"),
            QStringLiteral("screen_recording/clarity"),
            SettingsSelectBinding::ScreenRecordingClarity, clarityOptions(true)),
        fixedSelectItem(QStringLiteral("screen-recording.frame-rate"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Frame rate"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the screen recording frame rate"),
                        QStringLiteral("screen_recording/frame_rate"),
                        SettingsSelectBinding::ScreenRecordingFrameRate,
                        frameRateOptions({5, 10, 15, 24, 30, 60, 120, 83})),
        {QStringLiteral("screen-recording.video-quality"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Video quality")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Adjust MP4 quality and file size")),
         {},
         QStringLiteral("screen_recording/video_quality"),
         SettingsSliderDefinition{SettingsSliderBinding::ScreenRecordingVideoQuality,
                                  settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%"))}},
        {QStringLiteral("screen-recording.microphone-device"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Microphone device")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Choose the microphone for MP4 and M4A recordings")),
         {},
         QStringLiteral("screen_recording/microphone_device_id"),
         microphone},
        fixedSelectItem(
            QStringLiteral("screen-recording.microphone-noise-reduction"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Microphone noise reduction"),
            QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Reduce background noise and keyboard clicks in microphone recordings"),
            QStringLiteral("screen_recording/microphone_noise_reduction"),
            SettingsSelectBinding::ScreenRecordingMicrophoneNoiseReduction,
            {{microphoneNoiseReductionId(MicrophoneNoiseReduction::Disabled).toString(),
              {"MicrophoneNoiseReduction",
               QT_TRANSLATE_NOOP("MicrophoneNoiseReduction", "Disabled")}},
             {microphoneNoiseReductionId(MicrophoneNoiseReduction::Low).toString(),
              {"MicrophoneNoiseReduction", QT_TRANSLATE_NOOP("MicrophoneNoiseReduction", "Low")}},
             {microphoneNoiseReductionId(MicrophoneNoiseReduction::Medium).toString(),
              {"MicrophoneNoiseReduction",
               QT_TRANSLATE_NOOP("MicrophoneNoiseReduction", "Medium")}},
             {microphoneNoiseReductionId(MicrophoneNoiseReduction::High).toString(),
              {"MicrophoneNoiseReduction",
               QT_TRANSLATE_NOOP("MicrophoneNoiseReduction", "High")}}}),
        fixedSelectItem(
            QStringLiteral("screen-recording.audio-quality"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Audio quality"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Set the target bitrate for each MP4 or M4A audio track"),
            QStringLiteral("screen_recording/audio_quality"),
            SettingsSelectBinding::ScreenRecordingAudioQuality,
            {{QStringLiteral("medium"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium"))},
             {QStringLiteral("high"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "High"))},
             {QStringLiteral("highest"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Highest"))}}),
        switchItem(QStringLiteral("screen-recording.separate-audio-tracks"),
                   QT_TRANSLATE_NOOP("SettingsCatalog", "Record separate audio tracks"),
                   QT_TRANSLATE_NOOP(
                       "SettingsCatalog",
                       "Save system audio and microphone audio as separate MP4 or M4A tracks for "
                       "independent editing. Most players play one track at a time"),
                   QStringLiteral("screen_recording/separate_audio_tracks"),
                   SettingsSwitchBinding::SeparateRecordingAudioTracks)};
}

QVector<SettingsItemDefinition> screenRecordingAnimationItems() {
    return {
        fixedSelectItem(QStringLiteral("screen-recording.animated-image-clarity"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Animated image clarity"),
                        QT_TRANSLATE_NOOP("SettingsCatalog",
                                          "Set the maximum resolution of exported animated images"),
                        QStringLiteral("screen_recording/animated_image_clarity"),
                        SettingsSelectBinding::AnimatedImageClarity, clarityOptions(false)),
        fixedSelectItem(
            QStringLiteral("screen-recording.animated-image-frame-rate"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Animated image frame rate"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Set the frame rate of exported animated images"),
            QStringLiteral("screen_recording/animated_image_frame_rate"),
            SettingsSelectBinding::AnimatedImageFrameRate, frameRateOptions({5, 10, 15, 24})),
        switchItem(QStringLiteral("screen-recording.loop-animated-images"),
                   QT_TRANSLATE_NOOP("SettingsCatalog", "Loop animated images"),
                   QT_TRANSLATE_NOOP("SettingsCatalog",
                                     "Play saved GIF, APNG, and WebP recordings repeatedly"),
                   QStringLiteral("screen_recording/loop_animated_images"),
                   SettingsSwitchBinding::LoopAnimatedImages)};
}

QVector<SettingsItemDefinition> screenRecordingEncodingItems() {
    const QVector<SettingsOptionDefinition> presets = {
        {QStringLiteral("ultrafast"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Ultra fast"))},
        {QStringLiteral("veryfast"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Very fast"))},
        {QStringLiteral("medium"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium"))},
        {QStringLiteral("veryslow"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Very slow"))},
        {QStringLiteral("placebo"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum compression"))}};
    auto exportPresets = presets;
    exportPresets.prepend({QStringLiteral("disabled"),
                           settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))});
    return {
        fixedSelectItem(
            QStringLiteral("screen-recording.encoder"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Encoder"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Choose the MP4 video encoder. Hardware encoding falls back to "
                              "software with the same codec if unavailable. H.265 can "
                              "produce smaller files but requires a compatible player"),
            QStringLiteral("screen_recording/encoder"),
            SettingsSelectBinding::ScreenRecordingEncoder,
            {{QStringLiteral("h264_hw"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "H.264 (hardware)"))},
             {QStringLiteral("h265_hw"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "H.265 (hardware)"))},
             {QStringLiteral("h264"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "H.264"))},
             {QStringLiteral("h265"),
              settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "H.265"))}}),
        fixedSelectItem(
            QStringLiteral("screen-recording.encoding-preset"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Encoding preset"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Balance encoding speed against compression efficiency. Some "
                              "hardware encoders use the same settings for multiple presets"),
            QStringLiteral("screen_recording/encoding_preset"),
            SettingsSelectBinding::ScreenRecordingEncodingPreset, presets),
        fixedSelectItem(QStringLiteral("screen-recording.export-encoding-preset"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Export encoding preset"),
                        QT_TRANSLATE_NOOP("SettingsCatalog", "Re-encode MP4 video to save space"),
                        QStringLiteral("screen_recording/export_encoding_preset"),
                        SettingsSelectBinding::ScreenRecordingExportEncodingPreset, exportPresets)};
}

SettingsItemDefinition screenRecordingCaptureToolbarItem() {
    return switchItem(
        QStringLiteral("screen-recording.capture-toolbar"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Capture toolbar during recording"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Include the screen recording toolbar in the recorded video"),
        QStringLiteral("screen_recording/capture_toolbar_in_recording"),
        SettingsSwitchBinding::ScreenRecordingCaptureToolbar);
}

SettingsItemDefinition screenRecordingAutoExitAfterRecordingEndsItem() {
    return switchItem(
        QStringLiteral("screen-recording.auto-exit-after-recording-ends"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto exit after recording ends"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Close the recording controls when export starts"),
        QStringLiteral("screen_recording/auto_exit_after_recording_ends"),
        SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds);
}

SettingsItemDefinition screenRecordingAutoHideToolbarItem() {
    return switchItem(
        QStringLiteral("screen-recording.auto-hide-toolbar"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto-hide toolbar"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Hide the toolbar near the left or right screen edge. Hover over the "
                          "edge control to show it again"),
        QStringLiteral("screen_recording/auto_hide_toolbar"),
        SettingsSwitchBinding::ScreenRecordingAutoHideToolbar);
}

SettingsItemDefinition screenRecordingShowStatusPromptsItem() {
    return switchItem(
        QStringLiteral("screen-recording.show-status-prompts"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Show recording status prompts"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Show the recording format and audio source states in the recording region"),
        QStringLiteral("screen_recording/show_status_prompts"),
        SettingsSwitchBinding::ScreenRecordingShowStatusPrompts);
}

SettingsItemDefinition screenRecordingNotifyAfterExportCompletesItem() {
    return switchItem(QStringLiteral("screen-recording.notify-after-export-completes"),
                      QT_TRANSLATE_NOOP("SettingsCatalog", "Notify after export completes"),
                      QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Show a system notification when export finishes. "
                                        "Click it to locate the exported file"),
                      QStringLiteral("screen_recording/notify_after_export_completes"),
                      SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes);
}

SettingsItemDefinition screenRecordingDeleteFilesOnRecordingCloseItem() {
    return switchItem(
        QStringLiteral("screen-recording.delete-files-on-recording-close"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Delete files on recording close"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Delete the current recording files when closing an active recording. "
                          "Stopping recording still saves the output"),
        QStringLiteral("screen_recording/delete_files_on_recording_close"),
        SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose);
}

SettingsItemDefinition focusedWindowSuppressionItem() {
    return switchItem(
        QStringLiteral("global-hotkeys.disable-on-focused-fullscreen-window"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Automatically disable based on the focused window"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Pause the selected inputs when the focused window matches either rule below"),
        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window"),
        SettingsSwitchBinding::FocusedWindowRulesEnabled);
}

SettingsItemDefinition fullscreenWindowFilterItem() {
    return fixedSelectItem(
        QStringLiteral("global-hotkeys.window-filter-type"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Fullscreen window filter type"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose which types of fullscreen windows trigger automatic disabling"),
        QStringLiteral("global_shortcuts/fullscreen_window_filter"),
        SettingsSelectBinding::FullscreenWindowFilter,
        {{QStringLiteral("all_windows"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "All windows"))},
         {QStringLiteral("game_windows"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Game windows"))},
         {QStringLiteral("none"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "None"))}});
}

SettingsItemDefinition specificAppsItem() {
    return {
        QStringLiteral("global-hotkeys.specific-apps"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Specific apps")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Pause the selected inputs when a window of any selected app gains focus")),
        {},
        QStringLiteral("global_shortcuts/specific_apps"),
        SettingsCustomDefinition{SettingsCustomRenderer::SpecificApps},
    };
}

SettingsItemDefinition silentExecutionScenariosItem() {
    SettingsMultiSelectDefinition options;
    options.fitPopupToContents = true;
    options.binding = SettingsMultiSelectBinding::SilentExecutionScenarios;
    options.placeholder = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select scenarios"));
    options.options = {
        {QStringLiteral("global_shortcuts"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global shortcuts"))},
        {QStringLiteral("global_mouse"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global mouse"))},
    };
    return {QStringLiteral("silent-execution.applies-to"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Applies to")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Close the screenshot window after selection and finish the action in the "
                "background")),
            {},
            QStringLiteral("silent_execution/applies_to"),
            std::move(options)};
}

SettingsItemDefinition silentExecutionMinimalModeItem() {
    return switchItem(
        QStringLiteral("silent-execution.minimal-mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Minimal mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Hide the mask and hints while selecting an area"),
        QStringLiteral("silent_execution/minimal_mode"),
        SettingsSwitchBinding::SilentExecutionMinimalMode);
}

SettingsItemDefinition silentExecutionExclusionsItem() {
    SettingsMultiSelectDefinition options;
    options.fitPopupToContents = true;
    options.binding = SettingsMultiSelectBinding::SilentExecutionExcludedActions;
    options.placeholder = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select actions"));
    options.options = {
        {QStringLiteral("copy_to_clipboard"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard"))},
        {QStringLiteral("pin_to_screen"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"))},
        {QStringLiteral("text_recognition_copy"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy after text recognition"))},
        {QStringLiteral("quick_save"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Quick save"))},
    };
    return {QStringLiteral("silent-execution.excluded-actions"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Excluded actions")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog", "Use the standard screenshot interface for these actions")),
            {},
            QStringLiteral("silent_execution/excluded_actions"),
            std::move(options)};
}

SettingsItemDefinition windowDisableScopeItem() {
    SettingsMultiSelectDefinition payload;
    payload.binding = SettingsMultiSelectBinding::WindowDisableScope;
    payload.options = {
        {QStringLiteral("global_shortcuts"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global shortcuts"))},
        {QStringLiteral("global_mouse"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global mouse"))},
    };
    return {
        QStringLiteral("global-hotkeys.disable-scope"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disable scope")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Choose which inputs to disable")),
        {},
        QStringLiteral("global_shortcuts/fullscreen_disable_scope"),
        std::move(payload),
    };
}

#ifndef Q_OS_MACOS
SettingsItemDefinition launchAsAdministratorItem() {
    return switchItem(
        QStringLiteral("system.launch-as-administrator"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Launch as administrator"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Start Snow Shot with administrator privileges when you sign in"),
        QStringLiteral("system/launch_as_administrator"),
        SettingsSwitchBinding::LaunchAsAdministrator);
}
SettingsItemDefinition restartAsAdministratorItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::RestartAsAdministrator;
    payload.iconFactory = [] { return outlined_icons::Reload(); };
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restart"));
    return {QStringLiteral("system.restart-as-administrator"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restart as administrator")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "Restart Snow Shot with administrator privileges")),
            {},
            {},
            payload};
}
#endif
SettingsItemDefinition autoStartItem() {
    if (app::distribution::isStoreManaged())
        return switchItem(QStringLiteral("system.auto-start-at-boot"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Launch at login"),
                          QT_TRANSLATE_NOOP("SettingsCatalog",
                                            "Start Snow Shot in the background when you log in"),
                          QStringLiteral("system/auto_start_at_boot"),
                          SettingsSwitchBinding::AutoStartAtBoot);
    return switchItem(
        QStringLiteral("system.auto-start-at-boot"),
#ifdef Q_OS_MACOS
        QT_TRANSLATE_NOOP("SettingsCatalog", "Open at login"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Automatically start Snow Shot in the background when you log in to your Mac"),
#else
        QT_TRANSLATE_NOOP("SettingsCatalog", "Auto start at boot"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Start Snow Shot in the background when Windows starts"),
#endif
        QStringLiteral("system/auto_start_at_boot"), SettingsSwitchBinding::AutoStartAtBoot);
}

#ifdef Q_OS_WIN
SettingsItemDefinition defaultAppItem() {
    SettingsActionDefinition payload;
    payload.binding = SettingsActionBinding::OpenDefaultApps;
    payload.iconFactory = [] { return outlined_icons::Export(); };
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Open settings"));
    return {QStringLiteral("system.default-app"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Default app")),
            settingsText(QT_TRANSLATE_NOOP(
                "SettingsCatalog",
                "Set Snow Shot as your default screenshot app (MS-SCREENCLIP) to quickly launch "
                "it with system screenshot shortcuts")),
            {},
            {},
            std::move(payload)};
}

SettingsItemDefinition contextMenuOptionsItem() {
    SettingsMultiSelectDefinition payload;
    payload.binding = SettingsMultiSelectBinding::ContextMenuOptions;
    payload.placeholder = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Select actions"));
    payload.options = {
        {QStringLiteral("pin_to_screen"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"))},
        {QStringLiteral("pin_to_screen_and_annotate"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen and annotate"))},
        {QStringLiteral("stitch_images"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stitch images"))},
        {QStringLiteral("split_images"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Split images"))},
        {QStringLiteral("edit_images"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Edit images"))},
        {QStringLiteral("compress_images"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Compress images"))},
    };
    return {
        QStringLiteral("system.context-menu-options"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Windows context menu options")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the actions to show in File Explorer")),
        {},
        QStringLiteral("system/context_menu_options"),
        std::move(payload),
    };
}

SettingsItemDefinition contextMenuMergeItem() {
    return switchItem(
        QStringLiteral("system.context-menu-merge"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Merge Windows context menu items"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Group two or more checked actions in a submenu in "
                                             "the classic File Explorer context menu"),
        QStringLiteral("system/context_menu_merge"), SettingsSwitchBinding::ContextMenuMerge);
}

SettingsItemDefinition contextMenuModeItem() {
    return fixedSelectItem(
        QStringLiteral("system.context-menu-mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Windows context menu scope"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose which file types show Snow Shot actions in File Explorer"),
        QStringLiteral("system/context_menu_mode"), SettingsSelectBinding::ContextMenuMode,
        {{QStringLiteral("images_only"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image files"))},
         {QStringLiteral("image_files"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image and document files"))},
         {QStringLiteral("disabled"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disabled"))}});
}
#endif

SettingsItemDefinition mcpEnabledItem() {
    return switchItem(QStringLiteral("system.mcp-enabled"),
                      QT_TRANSLATE_NOOP("SettingsCatalog", "Enable MCP integration"),
                      QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Allow MCP clients running as your OS user to control "
                                        "Snow Shot. Snow Shot must be running"),
                      QStringLiteral("mcp/enabled"), SettingsSwitchBinding::McpEnabled);
}

SettingsItemDefinition mcpStatusItem() {
    return {QStringLiteral("system.mcp-status"),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "MCP connection and client setup")),
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                           "View connection status and configure your MCP client")),
            {},
            {},
            SettingsCustomDefinition{SettingsCustomRenderer::McpStatus}};
}

const char* generalShortcutDescription(const shortcuts::LocalShortcut& action) {
    if (!action.targetsWindow(shortcuts::ShortcutTarget::PinnedWindow))
        return QT_TRANSLATE_NOOP("SettingsCatalog", "Available in screenshots and Image editing");
    if (!action.targetsWindow(shortcuts::ShortcutTarget::ImageEditor))
        return QT_TRANSLATE_NOOP("SettingsCatalog", "Available in screenshots and pinned images");
    return QT_TRANSLATE_NOOP("SettingsCatalog",
                             "Available in screenshots, pinned images and Image editing");
}

SettingsItemDefinition localShortcutItem(shortcuts::LocalShortcutCategory category,
                                         const QString& shortcutId, const char* title,
                                         std::function<adqt::icons::IconRef()> iconFactory) {
    using Category = shortcuts::LocalShortcutCategory;
    const auto* action = shortcuts::localShortcut(category, shortcutId);
    Q_ASSERT(action);
    QStringView fieldPrefix;
    const char* description = nullptr;
    const char* alias = nullptr;
    switch (category) {
    case Category::Screenshot:
        fieldPrefix = u"screenshot-shortcut.";
        description = QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Set up to two shortcuts for this screenshot action");
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot shortcut");
        break;
    case Category::General:
        fieldPrefix = u"general-shortcut.";
        description = generalShortcutDescription(*action);
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "General action shortcut");
        break;
    case Category::ImageRecognition:
        fieldPrefix = u"image-recognition-shortcut.";
        description = QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Set up to two shortcuts for this image recognition action");
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "Image recognition shortcut");
        break;
    case Category::Annotation:
        fieldPrefix = u"annotation-shortcut.";
        description = QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Set up to two shortcuts for this annotation action");
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation shortcut");
        break;
    case Category::ScreenRecording:
        fieldPrefix = u"screen-recording-shortcut.";
        description = QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Set up to two shortcuts for this recording action");
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording shortcut");
        break;
    case Category::PinToScreen:
        fieldPrefix = u"pin-to-screen-shortcut.";
        description = QT_TRANSLATE_NOOP("SettingsCatalog",
                                        "Set up to two shortcuts for this pinned window action");
        alias = QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen shortcut");
        break;
    case Category::WindowsContextMenu:
    case Category::Unknown:
        Q_UNREACHABLE();
    }
    return {
        fieldPrefix + shortcutId,
        settingsText(title),
        settingsText(description),
        {settingsText(alias)},
        action->key(),
        SettingsLocalShortcutDefinition{shortcutId, std::move(iconFactory), category},
    };
}

QVector<SettingsItemDefinition> generalShortcutItems() {
    return {
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("copy_to_clipboard"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard"),
                          []() { return outlined_icons::Copy(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General, QStringLiteral("save_as_file"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Save as file"),
                          []() { return custom_outlined_icons::Save(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General, QStringLiteral("quick_save"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Quick save"),
                          []() { return custom_outlined_icons::QuickSave(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General, QStringLiteral("print"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Print"),
                          []() { return outlined_icons::Printer(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("upload_to_cloud"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Upload to cloud"),
                          []() { return adqt::icons::antd::outlined::CloudUpload(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("open_in_another_app"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Open in another app"),
                          []() { return custom_outlined_icons::OpenInAnotherApp(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("image_editing"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing"),
                          []() { return custom_outlined_icons::ImageEditing(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("pin_to_screen"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"),
                          []() { return custom_outlined_icons::PinToScreen(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("move_cursor_up"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Move cursor up"),
                          []() { return outlined_icons::ArrowUp(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("move_cursor_down"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Move cursor down"),
                          []() { return outlined_icons::ArrowDown(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("move_cursor_left"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Move cursor left"),
                          []() { return outlined_icons::ArrowLeft(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::General,
                          QStringLiteral("move_cursor_right"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Move cursor right"),
                          []() { return outlined_icons::ArrowRight(); }),
    };
}

QVector<SettingsItemDefinition> screenshotShortcutItems() {
    return {
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot, QStringLiteral("move_tool"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Edit selection"),
                          []() { return custom_outlined_icons::ToolMove(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("move_entire_selection"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Move entire selection"),
                          []() { return custom_outlined_icons::ToolMove(); }),
        localShortcutItem(
            shortcuts::LocalShortcutCategory::Screenshot,
            QStringLiteral("keep_selection_width_and_height_consistent"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Keep selection width and height consistent"),
            []() { return outlined_icons::Control(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("selection_aspect_ratio_snap"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Selection aspect ratio snap"),
                          []() { return outlined_icons::Control(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("switch_selection_between_window_and_window_sub_element"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Select window/window sub-element"),
                          []() { return outlined_icons::Function(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("next_selection_type"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Next selection type"),
                          []() { return outlined_icons::Swap(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("previous_selection_type"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Previous selection type"),
                          []() { return outlined_icons::Swap(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("previous_screenshot_history"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Previous screenshot history"),
                          []() { return outlined_icons::History(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("next_screenshot_history"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Next screenshot history"),
                          []() { return outlined_icons::History(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("select_previously_selected_area"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Restore last selection"),
                          []() { return outlined_icons::Rest(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("select_next_previously_selected_area"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Restore next selection"),
                          []() { return outlined_icons::Rest(); }),
        localShortcutItem(
            shortcuts::LocalShortcutCategory::Screenshot, QStringLiteral("duplicate_latest_region"),
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Duplicate the most recently added region at the pointer"),
            []() { return outlined_icons::Copy(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("add_screenshot_region"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Add screenshot region"),
                          []() { return custom_outlined_icons::ScreenshotRegionAdd(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("subtract_screenshot_region"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Subtract screenshot region"),
                          []() { return custom_outlined_icons::ScreenshotRegionReduce(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("toggle_cursor_visibility"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Toggle cursor visibility"),
                          []() { return custom_outlined_icons::RecordingCursor(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot, QStringLiteral("recapture"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Recapture"),
                          []() { return custom_outlined_icons::RefreshCapture(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("copy_color"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy color"),
                          []() { return outlined_icons::Copy(); }),
        localShortcutItem(
            shortcuts::LocalShortcutCategory::Screenshot, QStringLiteral("toggle_coordinate_mode"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Toggle global/relative coordinates"),
            []() { return outlined_icons::Swap(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("toggle_guides"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Toggle guides"),
                          []() { return outlined_icons::Swap(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("pin_window_to_screen"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Pin window to screen"),
                          []() { return custom_outlined_icons::PinWindowToScreen(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("video_recording"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording"),
                          []() { return custom_outlined_icons::RecordScreen(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("scrolling_screenshot"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Scrolling screenshot"),
                          []() { return custom_outlined_icons::ScrollingScreenshot(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Screenshot,
                          QStringLiteral("cancel_screenshot"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel screenshot"),
                          []() { return outlined_icons::Close(); }),
    };
}

QVector<SettingsItemDefinition> imageRecognitionShortcutItems() {
    return {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        localShortcutItem(shortcuts::LocalShortcutCategory::ImageRecognition,
                          QStringLiteral("table_recognition"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Table recognition"),
                          []() { return custom_outlined_icons::TableRecognition(); }),
#endif
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        localShortcutItem(shortcuts::LocalShortcutCategory::ImageRecognition,
                          QStringLiteral("qr_code_recognition"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Barcode recognition"),
                          []() { return outlined_icons::Qrcode(); }),
#endif
        localShortcutItem(shortcuts::LocalShortcutCategory::ImageRecognition,
                          QStringLiteral("text_recognition"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition"),
                          []() { return custom_outlined_icons::TextRecognition(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ImageRecognition,
                          QStringLiteral("text_recognition_copy"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy after text recognition"),
                          []() { return outlined_icons::Copy(); }),
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        localShortcutItem(shortcuts::LocalShortcutCategory::ImageRecognition,
                          QStringLiteral("text_translation"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Text translation"),
                          []() { return outlined_icons::Translation(); }),
#endif
    };
}

QVector<SettingsItemDefinition> annotationShortcutItems() {
    return {
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("select"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Select tool"),
                          []() { return custom_outlined_icons::ToolSelect(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("shape"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Shape tool"),
                          []() { return custom_outlined_icons::ToolRectangle(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation,
                          QStringLiteral("speech_bubble"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Speech bubble"),
                          []() { return custom_outlined_icons::ToolSpeechBubble(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("arrow"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Arrow"),
                          []() { return custom_outlined_icons::ToolArrow(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("distance"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Distance annotation"),
                          []() { return custom_outlined_icons::DistanceAnnotation(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("bracket"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Symbol annotation"),
                          []() { return custom_outlined_icons::BracketAnnotation(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("angle"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Angle annotation"),
                          []() { return custom_outlined_icons::AngleAnnotation(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("line"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Line"),
                          []() { return custom_outlined_icons::ToolLine(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("brush"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Brush"),
                          []() { return custom_outlined_icons::ToolFreeDraw(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("highlight"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Highlight"),
                          []() { return custom_outlined_icons::ToolHighlight(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("magnifier"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Magnifier"),
                          []() { return custom_outlined_icons::ToolMagnifier(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("spotlight"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Spotlight"),
                          []() { return custom_outlined_icons::ToolSpotlight(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("text"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Text"),
                          []() { return custom_outlined_icons::ToolText(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation,
                          QStringLiteral("serial_number"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Sequence number"),
                          []() { return custom_outlined_icons::ToolSerialNumber(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("filter"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Mosaic"),
                          []() { return custom_outlined_icons::ToolFilter(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("eraser"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Eraser"),
                          []() { return custom_outlined_icons::ToolEraser(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation,
                          QStringLiteral("reset_canvas"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Reset canvas"),
                          []() { return outlined_icons::Reload(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("watermark"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Watermark"),
                          []() { return custom_outlined_icons::ToolWatermark(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation,
                          shortcuts::kCycleAnnotationToolOptions,
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Cycle annotation tool options"),
                          []() { return outlined_icons::Reload(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("undo"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Undo"),
                          []() { return outlined_icons::Undo(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::Annotation, QStringLiteral("redo"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Redo"),
                          []() { return outlined_icons::Redo(); }),
    };
}

QVector<SettingsItemDefinition> screenRecordingShortcutItems() {
    return {
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("export"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Stop recording"),
                          []() { return outlined_icons::Export(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("toggle_recording"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Start/pause/resume recording"),
                          []() { return outlined_icons::Pause(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("copy_to_clipboard"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy recording"),
                          []() { return outlined_icons::Copy(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("end_recording"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Close recording window"),
                          []() { return outlined_icons::Close(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("previous_recording_area"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Previous recording area"),
                          []() { return outlined_icons::Left(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::ScreenRecording,
                          QStringLiteral("next_recording_area"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Next recording area"),
                          []() { return outlined_icons::Right(); }),
    };
}

QVector<SettingsItemDefinition> pinToScreenShortcutItems() {
    return {
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("copy_original_content"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy original content"),
                          []() { return outlined_icons::FileImage(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("copy_to_clipboard_and_close"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard and close"),
                          []() { return outlined_icons::Copy(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("copy_text_to_clipboard"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Copy text to clipboard"),
                          []() { return custom_outlined_icons::ToolText(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("drawing_mode"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation mode"),
                          []() { return outlined_icons::Edit(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("toggle_playback"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Play/pause"),
                          []() { return outlined_icons::CaretRight(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("next_frame"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Next frame"),
                          []() { return outlined_icons::Right(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("previous_frame"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Previous frame"),
                          []() { return outlined_icons::Left(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("decrease_playback_speed"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Decrease playback speed"),
                          []() { return outlined_icons::Minus(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("increase_playback_speed"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Increase playback speed"),
                          []() { return outlined_icons::Plus(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("reset_playback_speed"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Reset playback speed"),
                          []() { return outlined_icons::Reload(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("resize_window"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Resize window"),
                          []() { return custom_outlined_icons::ToolMove(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("thumbnail_mode"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Thumbnail mode"),
                          []() { return outlined_icons::Compress(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("hide_to_top"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Hide at top"),
                          []() { return outlined_icons::ArrowUp(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("toggle_click_through"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Click-through"),
                          []() { return custom_outlined_icons::Mouse(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("toggle_lock"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Lock mode"),
                          []() { return outlined_icons::Lock(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("always_on_top"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Always on top"),
                          []() { return outlined_icons::ToTop(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("show_border"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Show border"),
                          []() { return custom_outlined_icons::PinnedWindowBorder(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("show_shadow"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Show shadow"),
                          []() { return custom_outlined_icons::PinnedWindowShadow(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("close_window"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Close window"),
                          []() { return outlined_icons::Close(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("destroy_window"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Destroy"),
                          []() { return custom_outlined_icons::DestroyPinnedWindow(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("increase_opacity"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Increase opacity by 10%"),
                          []() { return outlined_icons::BgColors(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("decrease_opacity"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Decrease opacity by 10%"),
                          []() { return outlined_icons::BgColors(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("increase_scale"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Increase scale by 10%"),
                          []() { return outlined_icons::Percentage(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("decrease_scale"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Decrease scale by 10%"),
                          []() { return outlined_icons::Percentage(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("rotate_clockwise"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Rotate clockwise"),
                          []() { return outlined_icons::RotateRight(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("rotate_counterclockwise"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Rotate counterclockwise"),
                          []() { return outlined_icons::RotateLeft(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("flip_horizontal"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Flip horizontally"),
                          []() { return custom_outlined_icons::FlipHorizontal(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("flip_vertical"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Flip vertically"),
                          []() { return custom_outlined_icons::FlipVertical(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("reset_transform"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Reset transform"),
                          []() { return outlined_icons::Reload(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("batch_select_all"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Batch actions: select all"),
                          []() { return outlined_icons::Appstore(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("batch_image_stitching"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Batch actions: image stitching"),
                          []() { return custom_outlined_icons::ImageStitching(); }),
        localShortcutItem(
            shortcuts::LocalShortcutCategory::PinToScreen,
            QStringLiteral("batch_copy_files_to_clipboard"),
            QT_TRANSLATE_NOOP("SettingsCatalog", "Batch actions: copy files to clipboard"),
            []() { return outlined_icons::Copy(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("batch_save_as_file"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Batch actions: save as file"),
                          []() { return custom_outlined_icons::Save(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("split_image"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Image splitting"),
                          []() { return custom_outlined_icons::ImageSplitting(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("image_compression"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Image compression"),
                          []() { return custom_outlined_icons::ImageCompression(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("apply_crop"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Apply crop"),
                          []() { return custom_outlined_icons::ApplyCrop(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("cancel_crop"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel crop"),
                          []() { return custom_outlined_icons::CancelCrop(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("show_all_windows"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Show all windows"),
                          []() { return outlined_icons::Expand(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("hide_other_windows"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Hide other windows"),
                          []() { return outlined_icons::EyeInvisible(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("close_other_windows"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Close other windows"),
                          []() { return outlined_icons::Close(); }),
        localShortcutItem(shortcuts::LocalShortcutCategory::PinToScreen,
                          QStringLiteral("close_all_windows"),
                          QT_TRANSLATE_NOOP("SettingsCatalog", "Close all windows"),
                          []() { return outlined_icons::CloseCircle(); }),
    };
}

SettingsItemDefinition ocrHardwareAccelerationItem() {
    return {
        QStringLiteral("text-recognition.hardware-acceleration"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Hardware acceleration")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Use the GPU for text recognition when available. If text recognition stops working "
            "after you enable hardware acceleration, turn it off")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "GPU"))},
        QStringLiteral("text_recognition/hardware_acceleration"),
        SettingsSwitchDefinition{SettingsSwitchBinding::OcrHardwareAcceleration},
    };
}

SettingsItemDefinition ocrResidentProcessItem() {
    return {
        QStringLiteral("text-recognition.resident-process"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Resident recognition process")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Keep the recognition process running to avoid "
                                       "startup delays. Uses memory while idle")),
        {},
        QStringLiteral("text_recognition/resident_process"),
        SettingsSwitchDefinition{SettingsSwitchBinding::OcrResidentProcess},
    };
}

SettingsItemDefinition ocrModelHotStartItem() {
    return {
        QStringLiteral("text-recognition.model-hot-start"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Model hot start")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "Preload the selected model for faster recognition. "
                                       "Requires a resident process and uses additional memory")),
        {},
        QStringLiteral("text_recognition/model_hot_start"),
        SettingsSwitchDefinition{SettingsSwitchBinding::OcrModelHotStart},
    };
}

SettingsItemDefinition ocrModelTypeItem() {
    SettingsSelectDefinition payload;
    payload.options = {
        {QStringLiteral("extra_small"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Ultra small V6"))},
        {QStringLiteral("small"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Small V6"))},
        {QStringLiteral("medium"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium V6"))},
        {QStringLiteral("russian_v5"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Russian V5"))},
        {QStringLiteral("korean_v5"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Korean V5"))},
    };
    payload.binding = SettingsSelectBinding::OcrModelType;
    return {
        QStringLiteral("text-recognition.model-type"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Model type")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Choose the OCR model version and size to balance recognition speed and accuracy")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "OCR model"))},
        QStringLiteral("text_recognition/model_type"),
        payload,
    };
}

SettingsItemDefinition ocrTextDetectionProcessingItem() {
    SettingsSelectDefinition payload;
    payload.options = {
        {QStringLiteral("accuracy_first"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Accuracy first"))},
        {QStringLiteral("speed_first"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Speed first"))},
    };
    payload.binding = SettingsSelectBinding::OcrTextDetectionProcessing;
    return {
        QStringLiteral("text-recognition.text-detection-processing"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text detection processing")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Speed first reduces computation on short text and may change "
                               "recognition results")),
        {},
        QStringLiteral("text_recognition/text_detection_processing"),
        payload,
    };
}

SettingsItemDefinition historyIntegerItem(const QString& id, TranslatableText title,
                                          TranslatableText description, const QString& key,
                                          SettingsIntegerBinding binding, TranslatableText suffix,
                                          QVector<TranslatableText> aliases = {}) {
    return {
        id, title, description, aliases, key, SettingsIntegerDefinition{binding, suffix},
    };
}

SettingsItemDefinition clearHistoryItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear"));
    payload.accent = SettingsActionAccent::Danger;
    payload.iconFactory = []() { return outlined_icons::Rest(); };
    payload.confirmation = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear screenshot history?")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                       "This will permanently delete all screenshots, including "
                                       "any favorites with important content.")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear history")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel")),
    };
    return {
        QStringLiteral("history.clear"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear screenshot history")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Permanently remove all saved screenshots")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete history")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Remove screenshots"))},
        {},
        payload,
    };
}

SettingsItemDefinition clearPinnedHistoryItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::ClearPinnedHistory;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear"));
    payload.accent = SettingsActionAccent::Danger;
    payload.iconFactory = []() { return outlined_icons::Rest(); };
    payload.confirmation = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear closed records?")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "All closed pinned windows will be removed; retained windows are protected")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear closed records")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel")),
    };
    return {
        QStringLiteral("pinned-history.clear"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Clear closed records")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Permanently remove closed pinned windows")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete closed windows")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Remove closed windows"))},
        {},
        payload,
    };
}

#if !SNOW_SHOT_EDITION_MINI
SettingsItemDefinition cloudSettingsSyncItem() {
    return {
        QStringLiteral("storage.cloud-settings-sync"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cloud settings sync")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Share preferences across devices signed in to the same account")),
        {},
        {},
        SettingsCustomDefinition{SettingsCustomRenderer::CloudSettingsSync}};
}
#endif

SettingsItemDefinition storageStatusItem() {
    return {
        QStringLiteral("storage.status"),
#ifdef Q_OS_WIN
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Data storage")),
#else
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Storage status")),
#endif
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "App-wide storage usage breakdown, location, mode, and latest errors")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disk usage")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Storage location")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Storage error"))},
        {},
        SettingsCustomDefinition{},
    };
}

SettingsItemDefinition exportLogsItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::ExportLogs;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy"));
    payload.iconFactory = []() { return outlined_icons::Copy(); };
    payload.successMessage =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Logs archive copied to the clipboard"));
    return {
        QStringLiteral("storage.export-logs"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export logs")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Copy all logs and crash reports as a ZIP archive to the clipboard")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Diagnostics")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Crash reports"))},
        {},
        payload,
    };
}

SettingsItemDefinition clearRecordingTempItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::ClearRecordingTemp;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete"));
    payload.iconFactory = []() { return outlined_icons::IconDelete(); };
    payload.confirmation = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete temporary recording files?")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Leftover working files from finished or interrupted recordings will be removed")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete files")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel")),
    };
    return {
        QStringLiteral("storage.clear-recording-temp"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Delete temporary recording files")),
        settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog",
                              "Remove leftover recording working files that are no longer needed")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording temporary files"))},
        {},
        payload,
    };
}

SettingsItemDefinition exportConfigurationItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::ExportConfiguration;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export"));
    payload.iconFactory = []() { return custom_outlined_icons::ExportConfiguration(); };
    payload.successMessage = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Configuration exported to the clipboard"));
    payload.exportOptions = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Canvas style configuration")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Include saved annotation styles in the configuration archive")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel")),
    };
    return {
        QStringLiteral("configuration.export"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export configuration")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Copy application settings as a zip archive to the clipboard")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export settings")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Backup settings"))},
        {},
        payload,
    };
}

SettingsItemDefinition importConfigurationItem() {
    SettingsActionDefinition payload;
    payload.automationEnabled = true;
    payload.binding = SettingsActionBinding::ImportConfiguration;
    payload.buttonText = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import"));
    payload.iconFactory = []() { return custom_outlined_icons::ImportConfiguration(); };
    payload.confirmation = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import configuration?")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "All current application settings will be replaced by the archive's values. Some "
            "changes take effect after the app restarts")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cancel")),
    };
    payload.fileOpen = {
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import configuration")),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Zip archives (*.zip);;All files (*.*)")),
    };
    payload.successMessage =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Configuration imported"));
    return {
        QStringLiteral("configuration.import"),
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import configuration")),
        settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Restore application settings from a configuration archive")),
        {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Import settings")),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restore settings"))},
        {},
        payload,
    };
}

// Keep catalog topology and the parameters of inline controls in static data.
// Existing item/list factories still own dynamic choices and specialized payloads.
using CatalogSingleItemFactory = SettingsItemDefinition (*)();
using CatalogItemListFactory = QVector<SettingsItemDefinition> (*)();
using CatalogIconFactory = adqt::icons::IconRef (*)();

enum class CatalogItemKind {
    GlobalMouse,
    Switch,
    Color,
    Select,
    TranslationSelect,
    Integer,
    Text,
    Custom,
    LocalShortcut,
};

struct CatalogOptionRecord {
    QStringView value;
    TranslatableText label;
};

struct CatalogInlineItem {
    CatalogItemKind kind;
    QStringView id;
    TranslatableText title;
    TranslatableText description;
    QStringView key;
    int binding = 0;
    TranslatableText suffix;
    std::span<const TranslatableText> aliases;
    std::span<const CatalogOptionRecord> options;
    bool translationSource = false;
    QStringView shortcutId;
    CatalogIconFactory icon = nullptr;
    int maximumShortcutCount = 2;
};

struct CatalogItemFactory {
    CatalogSingleItemFactory factory = nullptr;
    const CatalogInlineItem* parameters = nullptr;
};

struct CatalogSectionRecord {
    QStringView id;
    TranslatableText title;
    TranslatableText description;
    SettingsSectionReset reset;
    std::span<const CatalogItemFactory> items;
    CatalogItemListFactory factory = nullptr;
    SettingsSectionItemLayout layout = SettingsSectionItemLayout::VerticalList;
    bool collapsed = false;
};

struct CatalogRelatedLinkRecord {
    TranslatableText title;
    QStringView page;
    QStringView section;
    QStringView item;
};

struct CatalogPageRecord {
    QStringView id;
    QStringView route;
    TranslatableText title;
    TranslatableText description;
    std::span<const CatalogSectionRecord> sections;
    SettingsPageKind kind = SettingsPageKind::GeneratedSettings;
    std::span<const CatalogRelatedLinkRecord> links;
    std::span<const TranslatableText> aliases;
};

static_assert(std::is_trivially_copyable_v<CatalogInlineItem> &&
              std::is_trivially_copyable_v<CatalogItemFactory> &&
              std::is_trivially_copyable_v<CatalogSectionRecord> &&
              std::is_trivially_copyable_v<CatalogPageRecord>);

#ifdef Q_OS_WIN
adqt::icons::IconRef catalogEditIcon() {
    return outlined_icons::Edit();
}
#endif

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshot{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot")),
    .key = u"global_mouse/screenshot",
    .binding = int(SettingsGlobalMouseAction::Screenshot),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotCopy{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-copy",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard")),
    .key = u"global_mouse/screenshot_copy",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotCopy),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotFixed{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-fixed",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
    .key = u"global_mouse/screenshot_fixed",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotPinToScreen),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotOcr{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-ocr",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition")),
    .key = u"global_mouse/screenshot_ocr",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotOcr),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotOcrCopy{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-ocr-copy",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Copy after text recognition")),
    .key = u"global_mouse/screenshot_ocr_copy",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotOcrCopy),
};

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotTranslation{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-translation",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text translation")),
    .key = u"global_mouse/screenshot_translation",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotTranslation),
};

#endif
constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotSave{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-save",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Save as file")),
    .key = u"global_mouse/screenshot_save",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotSave),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenshotQuickSave{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screenshot-quick-save",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Quick save")),
    .key = u"global_mouse/screenshot_quick_save",
    .binding = int(SettingsGlobalMouseAction ::ScreenshotQuickSave),
};

constexpr CatalogInlineItem catalogItemGlobalMouseRadialMenu{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.radial-menu",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Wheel menu")),
    .key = u"global_mouse/radial_menu",
    .binding = int(SettingsGlobalMouseAction::RadialMenu),
};

constexpr CatalogInlineItem catalogItemGlobalMouseScreenRecording{
    .kind = CatalogItemKind::GlobalMouse,
    .id = u"global-mouse.screen-recording",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
    .key = u"global_mouse/screen_recording",
    .binding = int(SettingsGlobalMouseAction ::ScreenRecording),
};

constexpr CatalogInlineItem catalogItemScreenshotKeepAnnotationsEditableAfterPinningToScreen{
    .kind = CatalogItemKind::Switch,
    .id = u"screenshot.keep-annotations-editable-after-pinning-to-screen",
    .title = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Keep annotations editable after pinning to screen")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Keep screenshot annotations editable with undo and redo history. "
                           "Pinned images retain the original layout without layout compaction")),
    .key = u"screenshot/keep_annotations_editable_after_pinning_to_screen",
    .binding = int(SettingsSwitchBinding::ScreenshotKeepAnnotationsEditableAfterPinningToScreen),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotSelectionBorderColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.selection-border-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Selection border color")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Set the border color of the screenshot selection")),
    .key = u"screenshot_ui/selection_border_color",
    .binding = int(SettingsColorBinding ::SelectionBorderColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotSelectionMaskColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.selection-mask-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Selection mask color")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Set the color and opacity outside the screenshot selection")),
    .key = u"screenshot_ui/selection_mask_color",
    .binding = int(SettingsColorBinding ::SelectionMaskColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotCursorGuideLineColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.cursor-guide-line-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Cursor guide line color")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Draw a dashed crosshair at the pointer while guides are enabled")),
    .key = u"screenshot_ui/cursor_guide_line_color",
    .binding = int(SettingsColorBinding ::CursorGuideLineColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotSelectionCenterGuideLineColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.selection-center-guide-line-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Selection center guide color")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Draw a solid crosshair at the screenshot selection center")),
    .key = u"screenshot_ui/selection_center_guide_line_color",
    .binding = int(SettingsColorBinding ::SelectionCenterGuideLineColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotSelectionGridGuideLineColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.selection-grid-guide-line-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Selection grid guide color")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Draw solid grid lines along the screenshot selection edges")),
    .key = u"screenshot_ui/selection_grid_guide_line_color",
    .binding = int(SettingsColorBinding ::SelectionGridGuideLineColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotMonitorCenterGuideLineColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.monitor-center-guide-line-color",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Monitor center guide line color")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Draw a solid crosshair at the active monitor center "
                                             "while guides are enabled")),
    .key = u"screenshot_ui/monitor_center_guide_line_color",
    .binding = int(SettingsColorBinding ::MonitorCenterGuideLineColor),
};

constexpr CatalogInlineItem catalogItemInterfaceScreenshotColorPickerCenterGuideLineColor{
    .kind = CatalogItemKind::Color,
    .id = u"interface.screenshot.color-picker-center-guide-line-color",
    .title =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Color picker center guide line color")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Draw four guide segments around the sampled center pixel")),
    .key = u"screenshot_ui/color_picker_center_guide_line_color",
    .binding = int(SettingsColorBinding ::ColorPickerCenterGuideLineColor),
};

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogInlineItem catalogItemTranslationSourceLanguage{
    .kind = CatalogItemKind::TranslationSelect,
    .id = u"translation.source-language",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Source language")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Choose the source language or detect it automatically")),
    .key = u"screenshot_translation/source_language",
    .binding = int(SettingsSelectBinding ::TranslationSourceLanguage),
    .translationSource = true,
};

#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogInlineItem catalogItemTranslationPrimaryTargetLanguage{
    .kind = CatalogItemKind::TranslationSelect,
    .id = u"translation.primary-target-language",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Primary target language")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the primary target language for translation")),
    .key = u"screenshot_translation/target_language",
    .binding = int(SettingsSelectBinding ::TranslationPrimaryTargetLanguage),
    .translationSource = false,
};

#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogInlineItem catalogItemTranslationSecondaryTargetLanguage{
    .kind = CatalogItemKind::TranslationSelect,
    .id = u"translation.secondary-target-language",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Secondary target language")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Use this language when local language detection matches "
                           "the primary target language at the configured confidence")),
    .key = u"screenshot_translation/secondary_target_language",
    .binding = int(SettingsSelectBinding ::TranslationSecondaryTargetLanguage),
    .translationSource = false,
};

#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogInlineItem catalogItemTranslationLanguageDetectionConfidenceThreshold{
    .kind = CatalogItemKind::Integer,
    .id = u"translation.language-detection-confidence-threshold",
    .title = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Language detection confidence threshold")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog",
        "Minimum confidence required to switch to the secondary target language")),
    .key = u"screenshot_translation/language_detection_confidence_threshold",
    .binding = int(SettingsIntegerBinding ::TranslationLanguageDetectionConfidenceThreshold),
    .suffix = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "%")),
};

#endif
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
constexpr CatalogInlineItem catalogItemExtendedFeaturesTranslationPage{
    .kind = CatalogItemKind::Switch,
    .id = u"extended-features.translation-page",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation page")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Enable the translation page and the translate selected text shortcut")),
    .key = u"extended_features/translation_page_enabled",
    .binding = int(SettingsSwitchBinding ::TranslationPageEnabled),
};

#endif
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
constexpr CatalogInlineItem catalogItemExtendedFeaturesJumpToTranslationPage{
    .kind = CatalogItemKind::Switch,
    .id = u"extended-features.jump-to-translation-page",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Jump to translation page")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog",
        "Show a button in the text recognition toolbar that sends recognized text "
        "to the translation page")),
    .key = u"extended_features/jump_to_translation_page",
    .binding = int(SettingsSwitchBinding ::JumpToTranslationPage),
};

#endif
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
constexpr CatalogInlineItem catalogItemExtendedFeaturesStandaloneTranslationWindow{
    .kind = CatalogItemKind::Switch,
    .id = u"extended-features.standalone-translation-window",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Standalone translation window")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Open selected text translation in a standalone window")),
    .key = u"extended_features/standalone_translation_window",
    .binding = int(SettingsSwitchBinding ::StandaloneTranslationWindow),
};

#endif
#if defined(Q_OS_WIN)
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutPinToScreen{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.pin_to_screen",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/pin_to_screen",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"pin_to_screen",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutPinToScreenAndAnnotate{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.pin_to_screen_and_annotate",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen and annotate")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/pin_to_screen_and_annotate",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"pin_to_screen_and_annotate",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutStitchImages{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.stitch_images",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Stitch images")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/stitch_images",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"stitch_images",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutSplitImages{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.split_images",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Split images")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/split_images",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"split_images",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutEditImages{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.edit_images",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Edit images")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/edit_images",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"edit_images",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};
constexpr CatalogInlineItem catalogItemWindowsContextMenuShortcutCompressImages{
    .kind = CatalogItemKind::LocalShortcut,
    .id = u"windows-context-menu-shortcut.compress_images",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Compress images")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Use one letter (A–Z) or digit (0–9) when the "
                                                  "classic Windows context menu is open")),
    .key = u"context_menu_shortcuts/compress_images",
    .binding = int(shortcuts::LocalShortcutCategory::WindowsContextMenu),
    .shortcutId = u"compress_images",
    .icon = catalogEditIcon,
    .maximumShortcutCount = 1,
};

#endif
constexpr CatalogInlineItem catalogItemHistoryKeepPermanently{
    .kind = CatalogItemKind::Switch,
    .id = u"history.keep-permanently",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Keep records permanently")),
    .description =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "No automatic history cleanup")),
    .key = u"capture_history/keep_permanently",
    .binding = int(SettingsSwitchBinding ::HistoryKeepPermanently),
};

constexpr CatalogOptionRecord catalogItemHistoryCompressionLevelOptions[] = {
    {u"low", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Low"))},
    {u"medium", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium"))},
    {u"high", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "High"))},
};
constexpr CatalogInlineItem catalogItemHistoryCompressionLevel{
    .kind = CatalogItemKind::Select,
    .id = u"history.compression-level",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Compression level")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Choose the compression effort used for display "
                                                  "images saved in screenshot history")),
    .key = u"capture_history/compression_level",
    .binding = int(SettingsSelectBinding ::HistoryCompressionLevel),
    .options = catalogItemHistoryCompressionLevelOptions,
};

constexpr TranslatableText catalogItemHistoryRetentionDaysAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Age")),
};
constexpr CatalogInlineItem catalogItemHistoryRetentionDays{
    .kind = CatalogItemKind::Integer,
    .id = u"history.retention-days",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Retention period")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Delete screenshots after they reach this age, except favorites")),
    .key = u"capture_history/retention_days",
    .binding = int(SettingsIntegerBinding ::HistoryRetentionDays),
    .suffix = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", " days")),
    .aliases = catalogItemHistoryRetentionDaysAliases,
};

constexpr TranslatableText catalogItemHistoryMaxEntriesAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot count")),
};
constexpr CatalogInlineItem catalogItemHistoryMaxEntries{
    .kind = CatalogItemKind::Integer,
    .id = u"history.max-entries",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum entries")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Remove the oldest screenshots when this limit is "
                                             "exceeded. Favorites do not count toward the limit.")),
    .key = u"capture_history/max_entries",
    .binding = int(SettingsIntegerBinding ::HistoryMaxEntries),
    .suffix = {},
    .aliases = catalogItemHistoryMaxEntriesAliases,
};

constexpr TranslatableText catalogItemHistoryMaxDiskMibAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disk limit")),
};
constexpr CatalogInlineItem catalogItemHistoryMaxDiskMib{
    .kind = CatalogItemKind::Integer,
    .id = u"history.max-disk-mib",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum disk usage")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog",
        "Limit disk usage for screenshots outside Favorites. Total usage can exceed this limit.")),
    .key = u"capture_history/max_disk_mib",
    .binding = int(SettingsIntegerBinding ::HistoryMaxDiskMiB),
    .suffix = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", " MiB")),
    .aliases = catalogItemHistoryMaxDiskMibAliases,
};

constexpr CatalogInlineItem catalogItemPinnedHistoryKeepPermanently{
    .kind = CatalogItemKind::Switch,
    .id = u"pinned-history.keep-permanently",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Keep records permanently")),
    .description =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "No automatic history cleanup")),
    .key = u"pinned_history/keep_permanently",
    .binding = int(SettingsSwitchBinding ::PinnedHistoryKeepPermanently),
};

constexpr CatalogOptionRecord catalogItemPinnedHistoryCompressionLevelOptions[] = {
    {u"low", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Low"))},
    {u"medium", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Medium"))},
    {u"high", settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "High"))},
};
constexpr CatalogInlineItem catalogItemPinnedHistoryCompressionLevel{
    .kind = CatalogItemKind::Select,
    .id = u"pinned-history.compression-level",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Compression level")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Choose the compression effort used for display "
                                                  "images saved in closed pinned windows")),
    .key = u"pinned_history/compression_level",
    .binding = int(SettingsSelectBinding ::PinnedHistoryCompressionLevel),
    .options = catalogItemPinnedHistoryCompressionLevelOptions,
};

constexpr TranslatableText catalogItemPinnedHistoryRetentionDaysAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Age")),
};
constexpr CatalogInlineItem catalogItemPinnedHistoryRetentionDays{
    .kind = CatalogItemKind::Integer,
    .id = u"pinned-history.retention-days",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Retention period")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Delete closed windows after they reach this age")),
    .key = u"pinned_history/retention_days",
    .binding = int(SettingsIntegerBinding ::PinnedHistoryRetentionDays),
    .suffix = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", " days")),
    .aliases = catalogItemPinnedHistoryRetentionDaysAliases,
};

constexpr TranslatableText catalogItemPinnedHistoryMaxEntriesAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Closed window count")),
};
constexpr CatalogInlineItem catalogItemPinnedHistoryMaxEntries{
    .kind = CatalogItemKind::Integer,
    .id = u"pinned-history.max-entries",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum entries")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Remove the oldest closed windows when this limit is exceeded")),
    .key = u"pinned_history/max_entries",
    .binding = int(SettingsIntegerBinding ::PinnedHistoryMaxEntries),
    .suffix = {},
    .aliases = catalogItemPinnedHistoryMaxEntriesAliases,
};

constexpr TranslatableText catalogItemPinnedHistoryMaxDiskMibAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Disk limit")),
};
constexpr CatalogInlineItem catalogItemPinnedHistoryMaxDiskMib{
    .kind = CatalogItemKind::Integer,
    .id = u"pinned-history.max-disk-mib",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Maximum disk usage")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Limit how much disk space closed pinned windows can use")),
    .key = u"pinned_history/max_disk_mib",
    .binding = int(SettingsIntegerBinding ::PinnedHistoryMaxDiskMiB),
    .suffix = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", " MiB")),
    .aliases = catalogItemPinnedHistoryMaxDiskMibAliases,
};

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr TranslatableText catalogItemApiCustomModelsAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "API URL")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "API key")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Vision support")),
};
constexpr CatalogInlineItem catalogItemApiCustomModels{
    .kind = CatalogItemKind::Custom,
    .id = u"api.custom-models",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom models")),
    .description =
        settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "OpenAI-compatible Chat Completions")),
    .key = u"api_configuration/custom_models",
    .binding = int(SettingsCustomRenderer ::CustomAiModels),
    .aliases = catalogItemApiCustomModelsAliases,
};

#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr CatalogInlineItem catalogItemApiTextTranslation{
    .kind = CatalogItemKind::Custom,
    .id = u"api.text-translation",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation configurations")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Custom translation endpoints and concurrency")),
    .key = u"api_configuration/text_translation",
    .binding = int(SettingsCustomRenderer ::TextTranslationConfigurations),
};

#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr CatalogInlineItem catalogItemApiServerUrl{
    .kind = CatalogItemKind::Text,
    .id = u"api.server-url",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Server address")),
    .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog",
                                                  "Enter an HTTP or HTTPS address. Changes apply "
                                                  "immediately. Clear to use the default server")),
    .key = u"api_configuration/server_url",
    .binding = int(SettingsTextBinding ::ServerUrl),
};

#endif
constexpr CatalogInlineItem catalogItemNetworkHttpProxy{
    .kind = CatalogItemKind::Text,
    .id = u"network.http-proxy",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "HTTP/HTTPS proxy")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Use an HTTP proxy for HTTP and HTTPS requests, for example "
                           "http://127.0.0.1:7890")),
    .key = u"network/http_proxy",
    .binding = int(SettingsTextBinding ::HttpProxy),
};

#if defined(Q_OS_MACOS)
constexpr CatalogInlineItem catalogItemScreenRecording{
    .kind = CatalogItemKind::Custom,
    .id = u"screen-recording",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen & System Audio Recording")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Capture screenshots and record your screen and system audio")),
    .key = {},
    .binding = int(SettingsCustomRenderer ::PermissionScreenRecording),
};

#endif
#if defined(Q_OS_MACOS)
constexpr CatalogInlineItem catalogItemAccessibility{
    .kind = CatalogItemKind::Custom,
    .id = u"accessibility",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Accessibility")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Use global mouse gestures, select individual window "
                                             "elements, and translate selected text")),
    .key = {},
    .binding = int(SettingsCustomRenderer ::PermissionAccessibility),
};

#endif
#if defined(Q_OS_MACOS)
constexpr CatalogInlineItem catalogItemInputMonitoring{
    .kind = CatalogItemKind::Custom,
    .id = u"input-monitoring",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Input Monitoring")),
    .description = settingsText(QT_TRANSLATE_NOOP(
        "SettingsCatalog", "Recognize global mouse gestures while you use other apps")),
    .key = {},
    .binding = int(SettingsCustomRenderer ::PermissionInputMonitoring),
};

#endif
#if defined(Q_OS_MACOS)
constexpr CatalogInlineItem catalogItemMicrophone{
    .kind = CatalogItemKind::Custom,
    .id = u"microphone",
    .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Microphone")),
    .description = settingsText(
        QT_TRANSLATE_NOOP("SettingsCatalog", "Optional. Record your microphone when microphone "
                                             "audio is enabled for recording")),
    .key = {},
    .binding = int(SettingsCustomRenderer ::PermissionMicrophone),
};

#endif
constexpr CatalogItemFactory catalogPageGlobalHotkeysSectionScreenshotItems[] = {
    {screenshotItem},
    {screenshotDelayItem},
    {screenshotPinToScreenItem},
    {screenshotOcrItem},
    {screenshotOcrCopyItem},
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {screenshotTranslationItem},
#endif
    {screenshotScrollingItem},
    {screenshotCopyItem},
    {screenshotSaveItem},
    {screenshotQuickSaveItem},
    {screenshotPinWindowToScreenItem},
    {screenshotFullScreenItem},
    {screenshotFocusedWindowItem},
    {screenshotRepeatLastCaptureItem},
    {openCaptureHistoryItem},
};

constexpr CatalogItemFactory catalogPageGlobalHotkeysSectionPinToScreenItems[] = {
    {pinClipboardContentItem}, {pinSelectedFilesItem},  {restoreLastClosedWindowsItem},
    {hideShowAllWindowsItem},  {switchWindowGroupItem}, {openPinToScreenManagementItem},
};

constexpr CatalogItemFactory catalogPageGlobalHotkeysSectionScreenRecordingItems[] = {
    {screenRecordItem},
    {screenRecordCopyItem},
    {openScreenRecordingFolderItem},
};

constexpr CatalogItemFactory catalogPageGlobalHotkeysSectionOtherItems[] = {
    {radialMenuItem},
    {globalCanvasItem},
    {stitchSelectedImagesItem},
    {splitSelectedImagesItem},
    {editSelectedImagesItem},
    {compressSelectedImagesItem},
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {translateSelectedTextItem},
#endif
#if defined(Q_OS_WIN)
    {toggleWindowUnderCursorAlwaysOnTopItem},
#endif
    {toggleGlobalShortcutsItem},
    {toggleGlobalMouseItem},
    {toggleFocusedWindowRulesItem},
};

constexpr CatalogItemFactory silentExecutionItems[] = {
    {silentExecutionScenariosItem},
    {silentExecutionMinimalModeItem},
    {silentExecutionExclusionsItem},
};

constexpr CatalogItemFactory catalogPageGlobalHotkeysSectionGlobalHotkeysItems[] = {
    {focusedWindowSuppressionItem},
    {fullscreenWindowFilterItem},
    {specificAppsItem},
    {windowDisableScopeItem},
};

constexpr CatalogSectionRecord catalogPageGlobalHotkeysSections[] = {
    {
        .id = u"screenshot",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot shortcuts and actions")),
        .reset = SettingsSectionReset::ScreenshotShortcuts,
        .items = catalogPageGlobalHotkeysSectionScreenshotItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen shortcuts and actions")),
        .reset = SettingsSectionReset::GlobalPinToScreenShortcuts,
        .items = catalogPageGlobalHotkeysSectionPinToScreenItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording shortcuts and actions")),
        .reset = SettingsSectionReset::None,
        .items = catalogPageGlobalHotkeysSectionScreenRecordingItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"other",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Other")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Other application shortcuts and actions")),
        .reset = SettingsSectionReset::OtherShortcuts,
        .items = catalogPageGlobalHotkeysSectionOtherItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"silent-execution",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Silent execution")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Run screenshot actions in the background")),
        .reset = SettingsSectionReset::SilentExecution,
        .items = silentExecutionItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"global-hotkeys",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Automatic disabling")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Focused window settings")),
        .reset = SettingsSectionReset::GlobalShortcuts,
        .items = catalogPageGlobalHotkeysSectionGlobalHotkeysItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogItemFactory catalogPageGlobalMouseSectionScreenshotItems[] = {
    {nullptr, &catalogItemGlobalMouseScreenshot},
    {nullptr, &catalogItemGlobalMouseScreenshotCopy},
    {nullptr, &catalogItemGlobalMouseScreenshotFixed},
    {nullptr, &catalogItemGlobalMouseScreenshotOcr},
    {nullptr, &catalogItemGlobalMouseScreenshotOcrCopy},
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {nullptr, &catalogItemGlobalMouseScreenshotTranslation},
#endif
    {nullptr, &catalogItemGlobalMouseScreenshotSave},
    {nullptr, &catalogItemGlobalMouseScreenshotQuickSave},
};

constexpr CatalogItemFactory catalogPageGlobalMouseSectionScreenRecordingItems[] = {
    {nullptr, &catalogItemGlobalMouseScreenRecording},
};

constexpr CatalogItemFactory catalogPageGlobalMouseSectionOtherItems[] = {
    {nullptr, &catalogItemGlobalMouseRadialMenu},
};

constexpr CatalogSectionRecord catalogPageGlobalMouseSections[] = {
    {
        .id = u"screenshot",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse combinations for screenshot actions")),
        .reset = SettingsSectionReset::GlobalMouseScreenshot,
        .items = catalogPageGlobalMouseSectionScreenshotItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
        .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
        .reset = SettingsSectionReset::GlobalMouseScreenRecording,
        .items = catalogPageGlobalMouseSectionScreenRecordingItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"other",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Other")),
        .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Other")),
        .reset = SettingsSectionReset::GlobalMouseOther,
        .items = catalogPageGlobalMouseSectionOtherItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogItemFactory catalogPageGeneralSectionLanguageItems[] = {
    {languageItem},
};

constexpr CatalogItemFactory catalogPageGeneralSectionSystemGeneralItems[] = {
    {autoStartItem},
#if !defined(Q_OS_MACOS)
    {launchAsAdministratorItem},
#endif
#if !defined(Q_OS_MACOS)
    {restartAsAdministratorItem},
#endif
#if defined(Q_OS_WIN)
    {defaultAppItem},
    {contextMenuOptionsItem},
    {contextMenuMergeItem},
    {contextMenuModeItem},
#endif
    {updateModeItem},
};

constexpr CatalogItemFactory catalogPageGeneralSectionCoreItems[] = {
#if !defined(Q_OS_MACOS)
    {applicationPriorityItem},
#endif
#if defined(Q_OS_WIN)
    {powerQoSItem},
#endif
#if defined(Q_OS_MACOS)
    {applicationQoSItem},
#endif
#if (defined(Q_OS_WIN)) || (defined(Q_OS_MACOS))
    {memoryOptimizationPolicyItem},
#endif
};

constexpr CatalogSectionRecord catalogPageGeneralSections[] = {
    {
        .id = u"language",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Language")),
        .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application language")),
        .reset = SettingsSectionReset ::Language,
        .items = catalogPageGeneralSectionLanguageItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"system-general",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Startup & updates")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "General system integration settings")),
        .reset = SettingsSectionReset ::SystemGeneral,
        .items = catalogPageGeneralSectionSystemGeneralItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"core",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application performance")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Core application settings")),
        .reset = SettingsSectionReset ::SystemSettings,
        .items = catalogPageGeneralSectionCoreItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout ::VerticalList,
        .collapsed = false,
    },
};

constexpr TranslatableText catalogPageGeneralAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "System settings")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Autostart")),
};

constexpr CatalogItemFactory catalogPageGeneralAppearanceSectionGeneralItems[] = {
    {themeItem},
    {themePrimaryColorItem},
    {appFontItem},
    {appFontSizeItem},
};

constexpr CatalogItemFactory catalogPageGeneralAppearanceSectionToolbarItems[] = {
    {screenshotToolbarSizeItem},
    {toolbarTooltipDelayItem},
};

constexpr CatalogSectionRecord catalogPageGeneralAppearanceSections[] = {
    {
        .id = u"general",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Theme configuration")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Theme, accent color and application font")),
        .reset = SettingsSectionReset ::GeneralSettings,
        .items = catalogPageGeneralAppearanceSectionGeneralItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar size")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Configure the screenshot, pinned, and recording toolbars")),
        .reset = SettingsSectionReset ::Toolbar,
        .items = catalogPageGeneralAppearanceSectionToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"skin",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Skins")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Customize the main interface, toolbar rows and custom tray menu")),
        .reset = SettingsSectionReset ::Skin,
        .items = {},
        .factory = skinItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr TranslatableText catalogPageGeneralAppearanceAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Interface settings")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Appearance")),
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionScreenshotSettingsItems[] = {
    {smartSelectionItem},
    {selectionResizeModeItem},
    {screenshotOcrActionItem},
    {quickSelectionModificationItem},
    {preciseScrollingCropItem},
    {hiDpiImageScalingItem},
    {nullptr, &catalogItemScreenshotKeepAnnotationsEditableAfterPinningToScreen},
    {screenshotShutterSoundNotificationItem},
    {screenshotPlayShutterSoundOnExportItem},
    {screenshotConfirmBeforeExitingViaShortcutItem},
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    {screenshotAutoRecognizeQrCodeItem},
#endif
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionInterfaceScreenshotItems[] = {
    {selectionTransitionAnimationItem},
    {colorPickerDisplayModeItem},
    {nullptr, &catalogItemInterfaceScreenshotSelectionBorderColor},
    {nullptr, &catalogItemInterfaceScreenshotSelectionMaskColor},
    {shortcutHintOpacityItem},
    {screenshotAreaTypeHintItem},
    {showGuidesByDefaultItem},
    {adaptiveGuideColorsItem},
    {nullptr, &catalogItemInterfaceScreenshotCursorGuideLineColor},
    {nullptr, &catalogItemInterfaceScreenshotSelectionCenterGuideLineColor},
    {nullptr, &catalogItemInterfaceScreenshotSelectionGridGuideLineColor},
    {nullptr, &catalogItemInterfaceScreenshotMonitorCenterGuideLineColor},
    {nullptr, &catalogItemInterfaceScreenshotColorPickerCenterGuideLineColor},
    {showEditSelectionToolbarItem},
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionScreenshotActionToolbarItems[] = {
    {screenshotToolbarEditorItem},
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionDrawingSettingsItems[] = {
    {drawingAutomaticallySelectNewlyCreatedElementsItem},
    {drawingAutomaticSelectionExcludedToolsItem},
    {drawingQuickSelectionItem},
    {drawingDeleteTextAfterCursorItem},
    {drawingCursorModeItem},
    {drawingRememberLastUsedToolItem},
    {drawingAlwaysShowFirstToolbarGroupButtonItem},
    {syncToolColorsItem},
    {strokeColorPresetsItem},
    {fillColorPresetsItem},
    {highlightColorPresetsItem},
    {strokeWidthPresetsItem},
    {sizePresetsItem},
    {watermarkFontSizePresetsItem},
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionDrawingItems[] = {
    {drawingToolbarEditorItem},
};

constexpr CatalogItemFactory catalogPageScreenshotsSectionScreenshotCaptureItems[] = {
    {screenshotShowCursorItem},
    {screenshotCaptureUiInScrollingScreenshotItem},
};

#if !defined(Q_OS_MACOS)
constexpr CatalogItemFactory catalogPageScreenshotsSectionCaptureCompatibilityItems[] = {
    {screenshotApiModeItem},
    {windowElementApiItem},
    {screenshotRestoreOriginalScreenColorsItem},
};

#endif
constexpr CatalogSectionRecord catalogPageScreenshotsSections[] = {
    {
        .id = u"screenshot-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Interaction")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot selection behavior")),
        .reset = SettingsSectionReset ::ScreenshotSettings,
        .items = catalogPageScreenshotsSectionScreenshotSettingsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"interface-screenshot",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture interface")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Screenshot interface and visual guidance settings")),
        .reset = SettingsSectionReset ::ScreenshotInterfaceSettings,
        .items = catalogPageScreenshotsSectionInterfaceScreenshotItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screenshot-action-toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Action toolbar")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Customize the screenshot action toolbar")),
        .reset = SettingsSectionReset ::ScreenshotActionToolbar,
        .items = catalogPageScreenshotsSectionScreenshotActionToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"drawing-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation tools")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Configure annotation tools and the screenshot annotation toolbar")),
        .reset = SettingsSectionReset ::AnnotationTools,
        .items = catalogPageScreenshotsSectionDrawingSettingsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"drawing",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation toolbar")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Configure annotation tools and the screenshot annotation toolbar")),
        .reset = SettingsSectionReset ::DrawingToolbar,
        .items = catalogPageScreenshotsSectionDrawingItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screenshot-capture",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture content")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Include the pointer and capture controls in screenshots")),
        .reset = SettingsSectionReset ::ScreenshotCaptureBehavior,
        .items = catalogPageScreenshotsSectionScreenshotCaptureItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#if !defined(Q_OS_MACOS)
    {
        .id = u"capture-compatibility",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Advanced capture")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Capture APIs, window detection and color compatibility")),
        .reset = SettingsSectionReset ::ScreenshotCaptureCompatibility,
        .items = catalogPageScreenshotsSectionCaptureCompatibilityItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout ::VerticalList,
        .collapsed = false,
    },
#endif
};

constexpr CatalogRelatedLinkRecord catalogPageScreenshotsLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image export")),
     u"files-history",
     u"screenshots",
     {}},
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot shortcuts")),
     u"shortcuts-mouse",
     u"screenshot-shortcuts",
     {}},
    {textToolsTitle(), u"text-recognition-translation", {}, {}},
};

constexpr TranslatableText catalogPageScreenshotsAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Function settings")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen capture")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Capture & annotation")),
};

constexpr CatalogItemFactory catalogPagePinnedWindowsSectionPinToScreenSettingsItems[] = {
    {pinZoomModeItem},
    {pinAutomaticOcrItem},
    {pinQuickTextSelectionItem},
    {pinRectangularTextSelectionItem},
    {pinQuickTextAnnotationItem},
    {pinAutoResizeItem},
    {pinIgnoredExportImageProcessingItem},
    {pinDuplicateContentItem},
    {pinShakeWindowToHideOthersItem},
    {pinWheelOpacityStepItem},
    {pinWheelZoomStepItem},
    {pinShowWindowButtonsItem},
    {pinExitAnnotationModeBeforeClosingItem},
    {pinConfirmBeforeClosingWindowItem},
    {pinConfirmBeforeDestroyingWindowItem},
};

constexpr CatalogItemFactory catalogPagePinnedWindowsSectionPinToScreenItems[] = {
    {pinShowBorderByDefaultItem}, {pinBorderWidthItem},       {pinBorderColorItem},
    {pinBorderActiveColorItem},   {pinLockedBorderColorItem}, {pinShowShadowByDefaultItem},
    {pinShadowColorItem},         {pinShadowActiveColorItem}, {pinLockedShadowColorItem},
};

constexpr CatalogItemFactory catalogPagePinnedWindowsSectionPinToScreenToolbarItems[] = {
    {pinnedToolbarEditorItem},
};

constexpr CatalogItemFactory catalogPagePinnedWindowsSectionImageRenderingItems[] = {
    {pinImageScalingEffectItem},
};

constexpr CatalogSectionRecord catalogPagePinnedWindowsSections[] = {
    {
        .id = u"pin-to-screen-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Interaction")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window behavior settings")),
        .reset = SettingsSectionReset ::PinToScreenBehavior,
        .items = catalogPagePinnedWindowsSectionPinToScreenSettingsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window interface")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window appearance settings")),
        .reset = SettingsSectionReset ::PinToScreen,
        .items = catalogPagePinnedWindowsSectionPinToScreenItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen-text-style",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text style")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Defaults for newly pinned text; source formatting is preserved")),
        .reset = SettingsSectionReset ::PinTextStyle,
        .items = {},
        .factory = pinTextStyleItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen-image-rendering",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image rendering")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Image sampling for pinned content and scaled exports")),
        .reset = SettingsSectionReset::PinImageRendering,
        .items = catalogPagePinnedWindowsSectionImageRenderingItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen-toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Action toolbar")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Customize the pinned window toolbar")),
        .reset = SettingsSectionReset ::PinToScreenToolbar,
        .items = catalogPagePinnedWindowsSectionPinToScreenToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogRelatedLinkRecord catalogPagePinnedWindowsLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image export")),
     u"files-history",
     u"screenshots",
     {}},
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen management")),
     u"files-history",
     u"pinned-history",
     {}},
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned-window shortcuts")),
     u"shortcuts-mouse",
     u"pin-to-screen-shortcuts",
     {}},
};

constexpr CatalogItemFactory catalogPageScreenRecordingSectionScreenRecordingCaptureItems[] = {
#if !defined(Q_OS_MACOS)
    {screenRecordingApiModeItem},
#endif
    {screenRecordingCaptureToolbarItem},
};

constexpr CatalogItemFactory catalogPageScreenRecordingSectionScreenRecordingActionToolbarItems[] =
    {
        {recordingToolbarEditorItem},
};

constexpr CatalogItemFactory catalogPageScreenRecordingSectionScreenRecordingInteractionItems[] = {
    {screenRecordingAutoHideToolbarItem},
    {screenRecordingAutoExitAfterRecordingEndsItem},
    {screenRecordingNotifyAfterExportCompletesItem},
    {screenRecordingDeleteFilesOnRecordingCloseItem},
    {screenRecordingShowStatusPromptsItem},
};

constexpr CatalogSectionRecord catalogPageScreenRecordingSections[] = {
    {
        .id = u"screen-recording-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Video & audio")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Screen recording and animated image export settings")),
        .reset = SettingsSectionReset ::ScreenRecordingVideo,
        .items = {},
        .factory = screenRecordingVideoItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"animated-images",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Animated images")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "GIF, APNG and WebP resolution, frame rate and looping")),
        .reset = SettingsSectionReset ::ScreenRecordingAnimation,
        .items = {},
        .factory = screenRecordingAnimationItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"encoding",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Encoding options")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Video encoder and compression speed")),
        .reset = SettingsSectionReset ::ScreenRecordingEncoding,
        .items = {},
        .factory = screenRecordingEncodingItems,
        .layout = SettingsSectionItemLayout ::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording-capture",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording content")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording capture settings")),
        .reset = SettingsSectionReset ::ScreenRecordingCapture,
        .items = catalogPageScreenRecordingSectionScreenRecordingCaptureItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording-action-toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Action toolbar")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Customize the screen recording action toolbar")),
        .reset = SettingsSectionReset ::ScreenRecordingActionToolbar,
        .items = catalogPageScreenRecordingSectionScreenRecordingActionToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording-interaction",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Interaction")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording behavior")),
        .reset = SettingsSectionReset ::ScreenRecordingInteraction,
        .items = catalogPageScreenRecordingSectionScreenRecordingInteractionItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogRelatedLinkRecord catalogPageScreenRecordingLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Video export")),
     u"files-history",
     u"screen-recording-output",
     {}},
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording shortcuts")),
     u"shortcuts-mouse",
     u"screen-recording-shortcuts",
     {}},
};

constexpr TranslatableText catalogPageScreenRecordingAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "GIF")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Record video")),
};

constexpr CatalogItemFactory
    catalogPageTextRecognitionTranslationSectionTextRecognitionSettingsItems[] = {
        {saveRecognitionResultAsImageItem},
        {defaultOcrFormattingItem},
        {defaultOcrPunctuationItem},
        {showOriginalImagePreviewItem},
};

constexpr CatalogItemFactory
    catalogPageTextRecognitionTranslationSectionInterfaceTextRecognitionItems[] = {
        {ocrFillStyleItem},
        {showTextHighlightingItem},
};

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
constexpr CatalogItemFactory
    catalogPageTextRecognitionTranslationSectionTranslationSettingsItems[] = {
        {nullptr, &catalogItemTranslationSourceLanguage},
        {nullptr, &catalogItemTranslationPrimaryTargetLanguage},
        {nullptr, &catalogItemTranslationSecondaryTargetLanguage},
        {nullptr, &catalogItemTranslationLanguageDetectionConfidenceThreshold},
        {translationServiceItem},
        {originalImageTranslationItem},
        {copyTranslationResultsAsImageItem},
        {translationLayoutProcessingItem},
};

#endif
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
constexpr CatalogItemFactory catalogPageTextRecognitionTranslationSectionTranslationItems[] = {
    {nullptr, &catalogItemExtendedFeaturesTranslationPage},
    {nullptr, &catalogItemExtendedFeaturesJumpToTranslationPage},
    {nullptr, &catalogItemExtendedFeaturesStandaloneTranslationWindow},
};

#endif
constexpr CatalogItemFactory catalogPageTextRecognitionTranslationSectionTextRecognitionItems[] = {
    {ocrModelTypeItem},       {ocrTextDetectionProcessingItem}, {ocrHardwareAccelerationItem},
    {ocrResidentProcessItem}, {ocrModelHotStartItem},
};

constexpr CatalogSectionRecord catalogPageTextRecognitionTranslationSections[] = {
    {
        .id = u"text-recognition-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recognition output")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition output settings")),
        .reset = SettingsSectionReset ::TextRecognitionBehavior,
        .items = catalogPageTextRecognitionTranslationSectionTextRecognitionSettingsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"interface-text-recognition",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text background")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition appearance")),
        .reset = SettingsSectionReset ::TextRecognitionInterfaceSettings,
        .items = catalogPageTextRecognitionTranslationSectionInterfaceTextRecognitionItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {
        .id = u"translation-settings",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation settings")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot translation settings")),
        .reset = SettingsSectionReset ::Translation,
        .items = catalogPageTextRecognitionTranslationSectionTranslationSettingsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#endif
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    {
        .id = u"translation",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation extensions")),
        .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation")),
        .reset = SettingsSectionReset ::ExtendedTranslation,
        .items = catalogPageTextRecognitionTranslationSectionTranslationItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#endif
    {
        .id = u"text-recognition",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "OCR models & performance")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Configure text recognition models and processing")),
        .reset = SettingsSectionReset ::TextRecognition,
        .items = catalogPageTextRecognitionTranslationSectionTextRecognitionItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout ::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogRelatedLinkRecord catalogPageTextRecognitionTranslationLinks[] = {
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation services & AI models")),
     u"connections-services",
     {},
     {}},
#endif
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recognition shortcuts")),
     u"shortcuts-mouse",
     u"image-recognition-shortcuts",
     {}},
};

constexpr TranslatableText catalogPageTextRecognitionTranslationAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "OCR")),
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Extended features settings")),
#endif
};

#if defined(Q_OS_WIN)
constexpr CatalogItemFactory catalogPageShortcutsMouseSectionWindowsContextMenuShortcutsItems[] = {
    {nullptr, &catalogItemWindowsContextMenuShortcutPinToScreen},
    {nullptr, &catalogItemWindowsContextMenuShortcutPinToScreenAndAnnotate},
    {nullptr, &catalogItemWindowsContextMenuShortcutStitchImages},
    {nullptr, &catalogItemWindowsContextMenuShortcutSplitImages},
    {nullptr, &catalogItemWindowsContextMenuShortcutEditImages},
    {nullptr, &catalogItemWindowsContextMenuShortcutCompressImages},
};

#endif
template <mouse::Category category> QVector<SettingsItemDefinition> mouseOperationItems() {
    QVector<SettingsItemDefinition> items;
    for (const auto& a : mouse::definitions()) {
        if (a.category != category)
            continue;
        const QString key = a.key();
        if (key.isEmpty())
            continue;
        const QString prefix = category == mouse::Category::Screenshot
                                   ? QStringLiteral("mouse.screenshot.")
                                   : QStringLiteral("mouse.pinned.");
        const TranslatableText title{"MouseOperations", a.title};
        items.append(SettingsItemDefinition{prefix + QLatin1StringView(a.id),
                                            title,
                                            title,
                                            {},
                                            key,
                                            SettingsMouseOperationDefinition{a.action}});
    }
    return items;
}
constexpr CatalogSectionRecord mouseOperationSections[] = {
    {.id = u"screenshots",
     .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshots")),
     .description = settingsText(QT_TRANSLATE_NOOP(
         "SettingsCatalog", "Mouse actions for the current selection or smart selection preview")),
     .reset = SettingsSectionReset::ScreenshotMouse,
     .items = {},
     .factory = mouseOperationItems<mouse::Category::Screenshot>,
     .layout = SettingsSectionItemLayout::TwoColumnGrid,
     .collapsed = false},
    {.id = u"pin-to-screen",
     .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
     .description = settingsText(
         QT_TRANSLATE_NOOP("SettingsCatalog", "Click, wheel, and drag actions for pinned windows")),
     .reset = SettingsSectionReset::PinnedMouse,
     .items = {},
     .factory = mouseOperationItems<mouse::Category::Pinned>,
     .layout = SettingsSectionItemLayout::TwoColumnGrid,
     .collapsed = false}};

constexpr CatalogSectionRecord catalogPageShortcutsMouseSections[] = {
    {
        .id = u"screenshot-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshots")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Shortcut keys for screenshot tools and selection")),
        .reset = SettingsSectionReset::ScreenshotEditorShortcuts,
        .items = {},
        .factory = screenshotShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
    {
        .id = u"general-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "General actions")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Shortcuts for actions available in multiple windows")),
        .reset = SettingsSectionReset::GeneralShortcuts,
        .items = {},
        .factory = generalShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
    {
        .id = u"image-recognition-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image recognition")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcut keys for image recognition tools")),
        .reset = SettingsSectionReset::ImageRecognitionShortcuts,
        .items = {},
        .factory = imageRecognitionShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
    {
        .id = u"annotation-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Annotation")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcuts for drawing tools, Undo and Redo")),
        .reset = SettingsSectionReset::AnnotationShortcuts,
        .items = {},
        .factory = annotationShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
    {
        .id = u"pin-to-screen-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcut keys for pinned-to-screen windows")),
        .reset = SettingsSectionReset::PinToScreenShortcuts,
        .items = {},
        .factory = pinToScreenShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
    {
        .id = u"screen-recording-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcut keys for recording controls")),
        .reset = SettingsSectionReset::ScreenRecordingShortcuts,
        .items = {},
        .factory = screenRecordingShortcutItems,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
#if defined(Q_OS_WIN)
    {
        .id = u"windows-context-menu-shortcuts",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Windows context menu")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Use one letter (A–Z) or digit (0–9) when the "
                                                 "classic Windows context menu is open")),
        .reset = SettingsSectionReset::WindowsContextMenuShortcuts,
        .items = catalogPageShortcutsMouseSectionWindowsContextMenuShortcutsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::TwoColumnGrid,
        .collapsed = false,
    },
#endif
};

constexpr CatalogRelatedLinkRecord globalShortcutsLink{
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global shortcuts")),
    u"global-hotkeys",
    {},
    {}};
constexpr CatalogRelatedLinkRecord globalMouseLink{
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global mouse")), u"global-mouse", {}, {}};

constexpr CatalogRelatedLinkRecord catalogPageShortcutsMouseLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse operations")),
     u"mouse-operations",
     {},
     {}},
    globalShortcutsLink,
    globalMouseLink,
};

constexpr CatalogRelatedLinkRecord catalogPageMouseOperationsLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application shortcuts")),
     u"shortcuts-mouse",
     {},
     {}},
    globalShortcutsLink,
    globalMouseLink,
};

constexpr TranslatableText catalogPageShortcutsMouseAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application shortcuts")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Keyboard shortcuts")),
};

constexpr CatalogItemFactory catalogPageDesktopToolsSectionTrayItems[] = {
    {trayEnabledItem},
#if defined(Q_OS_MACOS)
    {trayUseSystemIconColorItem},
#endif
    {trayIconItem},
    {trayCustomIconItem},
    {trayDarkIconItem},
    {trayDarkCustomIconItem},
    {trayLeftClickItem},
#if !defined(Q_OS_MACOS)
    {trayMiddleClickItem},
#endif
    {trayMenuOptionsItem},
};

SettingsItemDefinition floatingToolbarDropBehaviorItem() {
    return fixedSelectItem(
        QStringLiteral("floating-toolbar.drop-behavior"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Toolbar drop behavior"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
                          "Choose what happens when content is dropped on the floating toolbar"),
        QStringLiteral("floating_toolbar/drop_behavior"),
        SettingsSelectBinding::FloatingToolbarDropBehavior,
        {{QStringLiteral("pin_to_screen"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"))},
         {QStringLiteral("image_stitching"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image stitching"))},
         {QStringLiteral("image_splitting"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image splitting"))},
         {QStringLiteral("image_editing"),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing"))}});
}

constexpr CatalogItemFactory catalogPageDesktopToolsSectionImageEditingToolbarItems[] = {
    {imageEditingToolbarEditorItem},
};

constexpr CatalogItemFactory catalogPageDesktopToolsSectionFloatingToolbarItems[] = {
    {floatingToolbarEnabledItem},
    {floatingToolbarDropBehaviorItem},
    {floatingToolbarOpacityItem},
    {floatingToolbarEditorItem},
};

SettingsItemDefinition radialMenuButtonSizeItem() {
    return fixedSelectItem(
        QStringLiteral("wheel-menu.button-size"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Button size"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the size of the wheel menu buttons and icons"),
        storage::radialMenuButtonSizeKey(), SettingsSelectBinding::RadialMenuButtonSize,
        {{QStringLiteral("small"),
          {"RadialMenuEditor", QT_TRANSLATE_NOOP("RadialMenuEditor", "Small")}},
         {QStringLiteral("medium"),
          {"RadialMenuEditor", QT_TRANSLATE_NOOP("RadialMenuEditor", "Medium")}},
         {QStringLiteral("large"),
          {"RadialMenuEditor", QT_TRANSLATE_NOOP("RadialMenuEditor", "Large")}}});
}

constexpr CatalogItemFactory catalogPageDesktopToolsSectionRadialMenuItems[] = {
    {radialMenuButtonSizeItem},
    {radialMenuEditorItem},
};

constexpr CatalogSectionRecord catalogPageDesktopToolsSections[] = {
    {
        .id = u"tray",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "System tray icon, actions and menu")),
        .reset = SettingsSectionReset::Tray,
        .items = catalogPageDesktopToolsSectionTrayItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"image-editing-action-toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing action toolbar")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Customize the image editing action toolbar")),
        .reset = SettingsSectionReset::ImageEditingActionToolbar,
        .items = catalogPageDesktopToolsSectionImageEditingToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"floating-toolbar",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Floating toolbar")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Customize floating toolbar tools")),
        .reset = SettingsSectionReset::FloatingToolbar,
        .items = catalogPageDesktopToolsSectionFloatingToolbarItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"wheel-menu",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Wheel Menu")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Choose tools for each wheel sector")),
        .reset = SettingsSectionReset::RadialMenu,
        .items = catalogPageDesktopToolsSectionRadialMenuItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogRelatedLinkRecord catalogPageDesktopToolsLinks[] = {
    {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Theme & skins")),
     u"general-appearance",
     {},
     {}},
};

constexpr CatalogItemFactory catalogPageFilesHistorySectionHistoryItems[] = {
    {historyRetentionModeItem},
    {nullptr, &catalogItemHistoryKeepPermanently},
    {nullptr, &catalogItemHistoryCompressionLevel},
    {nullptr, &catalogItemHistoryRetentionDays},
    {nullptr, &catalogItemHistoryMaxEntries},
    {nullptr, &catalogItemHistoryMaxDiskMib},
    {clearHistoryItem},
};

constexpr CatalogItemFactory catalogPageFilesHistorySectionPinnedHistoryItems[] = {
    {pinnedHistoryEnabledItem},
    {nullptr, &catalogItemPinnedHistoryKeepPermanently},
    {nullptr, &catalogItemPinnedHistoryCompressionLevel},
    {nullptr, &catalogItemPinnedHistoryRetentionDays},
    {nullptr, &catalogItemPinnedHistoryMaxEntries},
    {nullptr, &catalogItemPinnedHistoryMaxDiskMib},
    {clearPinnedHistoryItem},
};

constexpr CatalogItemFactory catalogPageFilesHistorySectionStorageStatusItems[] = {
#if !SNOW_SHOT_EDITION_MINI
    {cloudSettingsSyncItem},
#endif
    {exportConfigurationItem}, {importConfigurationItem}, {storageStatusItem},
    {exportLogsItem},          {clearRecordingTempItem},
};

constexpr CatalogSectionRecord catalogPageFilesHistorySections[] = {
    {
        .id = u"screenshots",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Image export")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Shared image export settings for screenshot and pin-to-screen windows")),
        .reset = SettingsSectionReset::ScreenshotOutput,
        .items = {},
        .factory = screenshotOutputItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"export-tasks",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export tasks")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Choose which tasks run after a successful image export")),
        .reset = SettingsSectionReset::ExportTasks,
        .items = {},
        .factory = exportTaskItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"screen-recording-output",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Video export")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Recording output location and filename settings")),
        .reset = SettingsSectionReset::ScreenRecordingOutput,
        .items = {},
        .factory = videoOutputItems,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"history",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot history")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Screenshot history retention and cleanup settings")),
        .reset = SettingsSectionReset::HistoryPolicy,
        .items = catalogPageFilesHistorySectionHistoryItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"pinned-history",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen management")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Retention limits apply only to closed windows; "
                                                 "retained windows are always protected")),
        .reset = SettingsSectionReset::PinnedHistoryPolicy,
        .items = catalogPageFilesHistorySectionPinnedHistoryItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"storage-status",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Data storage")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "App-wide storage usage, location, mode, errors, and cleanup")),
        .reset = SettingsSectionReset::None,
        .items = catalogPageFilesHistorySectionStorageStatusItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr TranslatableText catalogPageFilesHistoryAliases[] = {
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Storage and privacy")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Save location")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export")),
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Backup")),
};

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr CatalogItemFactory catalogPageConnectionsServicesSectionAiModelItems[] = {
    {nullptr, &catalogItemApiCustomModels},
};

#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr CatalogItemFactory catalogPageConnectionsServicesSectionTextTranslationItems[] = {
    {nullptr, &catalogItemApiTextTranslation},
};

#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
constexpr CatalogItemFactory catalogPageConnectionsServicesSectionSnowShotServerItems[] = {
    {nullptr, &catalogItemApiServerUrl},
};

#endif
constexpr CatalogItemFactory catalogPageConnectionsServicesSectionNetworkItems[] = {
    {proxyItem},
    {nullptr, &catalogItemNetworkHttpProxy},
};

constexpr CatalogItemFactory catalogPageConnectionsServicesSectionMcpItems[] = {
    {mcpEnabledItem},
    {mcpStatusItem},
};

constexpr CatalogSectionRecord catalogPageConnectionsServicesSections[] = {
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    {
        .id = u"ai-model",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Custom AI models")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog",
            "Custom OpenAI-compatible models for translation and image conversion")),
        .reset = SettingsSectionReset ::CustomAiModels,
        .items = catalogPageConnectionsServicesSectionAiModelItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    {
        .id = u"text-translation",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation services")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Custom DeepL, DeepLX, Baidu, and Youdao-compatible services")),
        .reset = SettingsSectionReset ::TextTranslationConfigurations,
        .items = catalogPageConnectionsServicesSectionTextTranslationItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    {
        .id = u"snow-shot-server",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Snow Shot server")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the server for built-in online services. "
                                                 "Application updates are not affected")),
        .reset = SettingsSectionReset ::Server,
        .items = catalogPageConnectionsServicesSectionSnowShotServerItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
#endif
    {
        .id = u"network",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Network proxy")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Configure proxy use for network requests")),
        .reset = SettingsSectionReset ::Network,
        .items = catalogPageConnectionsServicesSectionNetworkItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
    {
        .id = u"mcp",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "MCP")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Connect AI clients to Snow Shot")),
        .reset = SettingsSectionReset ::None,
        .items = catalogPageConnectionsServicesSectionMcpItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

constexpr CatalogRelatedLinkRecord catalogPageConnectionsServicesLinks[] = {
    {textToolsTitle(), u"text-recognition-translation", {}, {}},
};

constexpr TranslatableText catalogPageConnectionsServicesAliases[] = {
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "API configuration")),
#endif
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "API key")),
#endif
    settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "MCP")),
};

#if defined(Q_OS_MACOS)
constexpr CatalogItemFactory catalogPageAppPermissionsSectionPermissionsItems[] = {
    {nullptr, &catalogItemScreenRecording},
    {nullptr, &catalogItemAccessibility},
    {nullptr, &catalogItemInputMonitoring},
    {nullptr, &catalogItemMicrophone},
};

#endif
#if defined(Q_OS_MACOS)
constexpr CatalogSectionRecord catalogPageAppPermissionsSections[] = {
    {
        .id = u"permissions",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "App permissions")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Permission status and access")),
        .reset = SettingsSectionReset ::None,
        .items = catalogPageAppPermissionsSectionPermissionsItems,
        .factory = nullptr,
        .layout = SettingsSectionItemLayout::VerticalList,
        .collapsed = false,
    },
};

#endif
constexpr CatalogPageRecord catalogPages[] = {
    {
        .id = u"global-hotkeys",
        .route = u"/",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global shortcuts")),
        .description = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global shortcuts page")),
        .sections = catalogPageGlobalHotkeysSections,
        .kind = SettingsPageKind::GeneratedSettings,
        .links = {},
        .aliases = {},
    },
    {
        .id = u"screenshot-history",
        .route = u"/history",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot history")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Preview and manage saved screenshot history")),
        .sections = {},
        .kind = SettingsPageKind ::ScreenshotHistory,
        .links = {},
        .aliases = {},
    },
    {
        .id = u"pin-to-screen-management",
        .route = u"/pin-to-screen-management",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen management")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Browse, restore, and delete pinned windows")),
        .sections = {},
        .kind = SettingsPageKind ::PinnedWindowManagement,
        .links = {},
        .aliases = {},
    },
    {
        .id = u"global-mouse",
        .route = u"/global-mouse",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Global mouse")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Configure global mouse actions for screenshots, "
                                                 "screen recording, and the wheel menu")),
        .sections = catalogPageGlobalMouseSections,
        .kind = SettingsPageKind::GeneratedSettings,
        .links = {},
        .aliases = {},
    },
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {
        .id = u"translation",
        .route = u"/tools/translation",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translation")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Translate text between languages")),
        .sections = {},
        .kind = SettingsPageKind ::Translation,
        .links = {},
        .aliases = {},
    },
#endif
    {
        .id = u"general",
        .route = u"/settings/general",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "General")),
        .description =
            settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Language, startup and updates")),
        .sections = catalogPageGeneralSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = {},
        .aliases = catalogPageGeneralAliases,
    },
    {
        .id = u"account",
        .route = u"/settings/account",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Account")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Membership, credits and transactions")),
        .sections = {},
        .kind = SettingsPageKind::Account,
        .links = {},
        .aliases = {},
    },
    {
        .id = u"general-appearance",
        .route = u"/settings/general-appearance",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Appearance")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Theme, font, skins and toolbar size")),
        .sections = catalogPageGeneralAppearanceSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = {},
        .aliases = catalogPageGeneralAppearanceAliases,
    },
    {
        .id = u"screenshots",
        .route = u"/settings/screenshots",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshots")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Selection, capture guides and annotation tools")),
        .sections = catalogPageScreenshotsSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageScreenshotsLinks,
        .aliases = catalogPageScreenshotsAliases,
    },
    {
        .id = u"pinned-windows",
        .route = u"/settings/pinned-windows",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Pinned window behavior, appearance and tools")),
        .sections = catalogPagePinnedWindowsSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPagePinnedWindowsLinks,
        .aliases = {},
    },
    {
        .id = u"screen-recording",
        .route = u"/settings/screen-recording",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Video, audio and animated-image recording preferences")),
        .sections = catalogPageScreenRecordingSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageScreenRecordingLinks,
        .aliases = catalogPageScreenRecordingAliases,
    },
    {
        .id = u"text-recognition-translation",
        .route = u"/settings/text-recognition-translation",
        .title = textToolsTitle(),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Recognized text and language tools")),
        .sections = catalogPageTextRecognitionTranslationSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageTextRecognitionTranslationLinks,
        .aliases = catalogPageTextRecognitionTranslationAliases,
    },
    {
        .id = u"shortcuts-mouse",
        .route = u"/settings/shortcuts-mouse",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Application shortcuts")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Keyboard shortcuts used within Snow Shot tools")),
        .sections = catalogPageShortcutsMouseSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageShortcutsMouseLinks,
        .aliases = catalogPageShortcutsMouseAliases,
    },
    {.id = u"mouse-operations",
     .route = u"/settings/mouse-operations",
     .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse operations")),
     .description = settingsText(
         QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse gestures for screenshots and pinned windows")),
     .sections = mouseOperationSections,
     .kind = SettingsPageKind::GeneratedSettings,
     .links = catalogPageMouseOperationsLinks,
     .aliases = {}},
    {
        .id = u"desktop-tools",
        .route = u"/settings/desktop-tools",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Tray and Auxiliary Tools")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Desktop access to your capture tools")),
        .sections = catalogPageDesktopToolsSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageDesktopToolsLinks,
        .aliases = {},
    },
    {
        .id = u"files-history",
        .route = u"/settings/files-history",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Export & storage")),
        .description = settingsText(QT_TRANSLATE_NOOP(
            "SettingsCatalog", "Save locations, clipboard behavior, history and cleanup")),
        .sections = catalogPageFilesHistorySections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = {},
        .aliases = catalogPageFilesHistoryAliases,
    },
    {
        .id = u"connections-services",
        .route = u"/settings/connections-services",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Network & connections")),
        .description = app ::edition ::apiConfiguration
                           ? settingsText(QT_TRANSLATE_NOOP(
                                 "SettingsCatalog",
                                 "Network access, online providers and AI-client connections"))
                           : settingsText(QT_TRANSLATE_NOOP(
                                 "SettingsCatalog", "Network access and AI-client connections")),
        .sections = catalogPageConnectionsServicesSections,
        .kind = SettingsPageKind ::GeneratedSettings,
        .links = catalogPageConnectionsServicesLinks,
        .aliases = catalogPageConnectionsServicesAliases,
    },
#if defined(Q_OS_MACOS)
    {
        .id = u"app-permissions",
        .route = u"/settings/appPermissions",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "App permissions")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Manage macOS permissions for Snow Shot")),
        .sections = catalogPageAppPermissionsSections,
        .kind = SettingsPageKind::GeneratedSettings,
        .links = {},
        .aliases = {},
    },
#endif
    {
        .id = u"about",
        .route = u"/about",
        .title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "About")),
        .description = settingsText(
            QT_TRANSLATE_NOOP("SettingsCatalog", "Software version and license information")),
        .sections = {},
        .kind = SettingsPageKind ::About,
        .links = {},
        .aliases = {},
    },
};

QString catalogString(QStringView value) {
    // Every view belongs to a constexpr record/string literal with program
    // lifetime. Raw data keeps the old literal strings' allocation-free copies;
    // QString still detaches normally if a consumer edits its own copy.
    return QString::fromRawData(value.data(), value.size());
}

QVector<TranslatableText> catalogTexts(std::span<const TranslatableText> records) {
    QVector<TranslatableText> result;
    result.reserve(qsizetype(records.size()));
    for (const auto& record : records) {
        result.push_back(record);
    }
    return result;
}

Q_NEVER_INLINE SettingsItemDefinition catalogInlineItem(const CatalogInlineItem& record) {
    const QString id = catalogString(record.id);
    const QString key = catalogString(record.key);
    switch (record.kind) {
    case CatalogItemKind::GlobalMouse:
        return globalMouseItem(id, record.title.source, SettingsGlobalMouseAction(record.binding),
                               key);
    case CatalogItemKind::Switch:
        return switchItem(id, record.title.source, record.description.source, key,
                          SettingsSwitchBinding(record.binding));
    case CatalogItemKind::Color:
        return screenshotColorItem(id, record.title.source, record.description.source, key,
                                   SettingsColorBinding(record.binding));
    case CatalogItemKind::Select: {
        QVector<SettingsOptionDefinition> options;
        options.reserve(qsizetype(record.options.size()));
        for (const auto& option : record.options) {
            options.push_back({catalogString(option.value), option.label});
        }
        return fixedSelectItem(id, record.title.source, record.description.source, key,
                               SettingsSelectBinding(record.binding), std::move(options));
    }
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    case CatalogItemKind::TranslationSelect:
        return fixedSelectItem(id, record.title.source, record.description.source, key,
                               SettingsSelectBinding(record.binding),
                               translationLanguageOptions(record.translationSource));
#endif
    case CatalogItemKind::Integer:
        return historyIntegerItem(id, record.title, record.description, key,
                                  SettingsIntegerBinding(record.binding), record.suffix,
                                  catalogTexts(record.aliases));
    case CatalogItemKind::Text:
        return textFormatItem(id, record.title.source, record.description.source, key,
                              SettingsTextBinding(record.binding));
    case CatalogItemKind::Custom:
        return {id,
                record.title,
                record.description,
                catalogTexts(record.aliases),
                key,
                SettingsCustomDefinition{SettingsCustomRenderer(record.binding)}};
    case CatalogItemKind::LocalShortcut:
        return {id,
                record.title,
                record.description,
                catalogTexts(record.aliases),
                key,
                SettingsLocalShortcutDefinition{catalogString(record.shortcutId), record.icon,
                                                shortcuts::LocalShortcutCategory(record.binding),
                                                record.maximumShortcutCount}};
    default:
        Q_UNREACHABLE();
    }
}

Q_NEVER_INLINE QVector<SettingsPageDefinition>
materializeCatalogPages(std::span<const CatalogPageRecord> records) {
    QVector<SettingsPageDefinition> pages;
    pages.reserve(qsizetype(records.size()));
    for (const auto& record : records) {
        QVector<SettingsSectionDefinition> sections;
        sections.reserve(qsizetype(record.sections.size()));
        for (const auto& section : record.sections) {
            QVector<SettingsItemDefinition> items;
            if (section.factory != nullptr) {
                items = section.factory();
            } else {
                items.reserve(qsizetype(section.items.size()));
                for (const auto& item : section.items) {
                    items.push_back(item.factory != nullptr ? item.factory()
                                                            : catalogInlineItem(*item.parameters));
                }
            }
            sections.push_back({catalogString(section.id), section.title, section.description,
                                section.reset, std::move(items), section.layout,
                                section.collapsed});
        }
        QVector<SettingsRelatedLink> links;
        links.reserve(qsizetype(record.links.size()));
        for (const auto& link : record.links) {
            links.push_back({link.title,
                             {catalogString(link.page), catalogString(link.section),
                              catalogString(link.item)}});
        }
        pages.push_back({catalogString(record.id), catalogString(record.route), record.title,
                         record.description, std::move(sections), record.kind, std::move(links),
                         catalogTexts(record.aliases)});
    }
    return pages;
}

QVector<SettingsPageDefinition> builtInPages() {
    return materializeCatalogPages(catalogPages);
}

QVector<SettingsNavigationNode> builtInNavigation() {
    SettingsNavigationPageDefinition globalShortcuts;
    globalShortcuts.id = QStringLiteral("nav.global-hotkeys");
    globalShortcuts.pageId = QString::fromLatin1(GLOBAL_SHORTCUTS_PAGE_ID);
    globalShortcuts.iconFactory = []() { return outlined_icons::Thunderbolt(); };

    SettingsNavigationPageDefinition globalMouse;
    globalMouse.id = QStringLiteral("nav.global-mouse");
    globalMouse.pageId = QString::fromLatin1(GLOBAL_MOUSE_PAGE_ID);
    globalMouse.iconFactory = []() { return custom_outlined_icons::WheelMouse(); };

    SettingsNavigationPageDefinition history;
    history.id = QStringLiteral("nav.screenshot-history");
    history.pageId = QString::fromLatin1(HISTORY_PAGE_ID);
    history.iconFactory = []() { return outlined_icons::History(); };

    SettingsNavigationGroupDefinition settingsGroup;
    settingsGroup.id = QStringLiteral("nav.settings");
    settingsGroup.title = settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Settings"));
    settingsGroup.iconFactory = []() { return outlined_icons::Setting(); };
    settingsGroup.pages = {
        {QStringLiteral("nav.general"), QStringLiteral("general"),
         []() { return outlined_icons::Setting(); }},
        {QStringLiteral("nav.account"), QStringLiteral("account"),
         []() { return outlined_icons::User(); }},
        {QStringLiteral("nav.general-appearance"), QStringLiteral("general-appearance"),
         []() { return outlined_icons::Control(); }},
        {QStringLiteral("nav.screenshots"), QStringLiteral("screenshots"),
         []() { return outlined_icons::Function(); }},
        {QStringLiteral("nav.pinned-windows"), QStringLiteral("pinned-windows"),
         []() { return custom_outlined_icons::PinToScreen(); }},
        {QStringLiteral("nav.screen-recording"), QStringLiteral("screen-recording"),
         []() { return custom_outlined_icons::RecordScreen(); }},
        {QStringLiteral("nav.text-recognition-translation"),
         QStringLiteral("text-recognition-translation"),
         []() { return custom_outlined_icons::TextRecognition(); }},
        {QStringLiteral("nav.shortcuts-mouse"), QStringLiteral("shortcuts-mouse"),
         []() { return custom_outlined_icons::Keyboard(); }},
        {QStringLiteral("nav.mouse-operations"), QStringLiteral("mouse-operations"),
         []() { return custom_outlined_icons::WheelMouse(); }},
        {QStringLiteral("nav.desktop-tools"), QStringLiteral("desktop-tools"),
         []() { return outlined_icons::Control(); }},
        {QStringLiteral("nav.files-history"), QStringLiteral("files-history"),
         []() { return outlined_icons::History(); }},
        {QStringLiteral("nav.connections-services"), QStringLiteral("connections-services"),
         []() { return outlined_icons::Setting(); }}};

#ifdef Q_OS_MACOS
    settingsGroup.pages.push_back({QStringLiteral("nav.app-permissions"),
                                   QStringLiteral("app-permissions"),
                                   []() { return outlined_icons::Lock(); }});
#endif
    SettingsNavigationPageDefinition about;
    about.id = QStringLiteral("nav.about");
    about.pageId = QStringLiteral("about");
    about.iconFactory = []() { return outlined_icons::InfoCircle(); };

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    SettingsNavigationPageDefinition translation;
    translation.id = QStringLiteral("nav.translation");
    translation.pageId = QStringLiteral("translation");
    translation.iconFactory = []() { return outlined_icons::Translation(); };

#endif
    SettingsNavigationPageDefinition pinned;
    pinned.id = QStringLiteral("nav.pin-to-screen-management");
    pinned.pageId = QString::fromLatin1(PINNED_PAGE_ID);
    pinned.iconFactory = []() { return custom_outlined_icons::PinToScreenManagement(); };
    return {globalShortcuts, globalMouse, history, pinned,
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            translation,
#endif
            settingsGroup,   about};
}

QString locationText(const SettingsLocation& location) {
    return QStringLiteral("%1/%2/%3").arg(location.pageId, location.sectionId, location.itemId);
}

void addUnique(QStringList* errors, QSet<QString>* values, const QString& value,
               const QString& kind) {
    if (value.trimmed().isEmpty()) {
        errors->push_back(QStringLiteral("%1 must not be empty").arg(kind));
    } else if (values->contains(value)) {
        errors->push_back(QStringLiteral("duplicate %1: %2").arg(kind, value));
    } else {
        values->insert(value);
    }
}

void validateIndexKeyComponent(QStringList* errors, const QString& value, const QString& kind) {
    if (value.contains(QChar(0x1f))) {
        errors->push_back(QStringLiteral("%1 contains the reserved settings index delimiter: %2")
                              .arg(kind, value));
    }
}

} // namespace

bool SettingsLocation::isEmpty() const {
    return pageId.trimmed().isEmpty();
}

SettingsCatalog::SettingsCatalog(QVector<SettingsPageDefinition> pages,
                                 QVector<SettingsNavigationNode> navigation,
                                 SettingsLocation defaultLocation)
    : m_pages(std::move(pages)), m_navigation(std::move(navigation)),
      m_defaultLocation(std::move(defaultLocation)) {
    if constexpr (!app::edition::qrRecognition || !app::edition::tableRecognition ||
                  !app::edition::imageConversion || !app::edition::latexRecognition ||
                  !app::edition::textTranslation || !app::edition::apiConfiguration ||
                  !app::edition::extendedFeatures) {
        const auto pageAvailable = [](const QString& id) {
            return (!app::edition::isMini || id != QStringLiteral("account")) &&
                   (app::edition::textTranslation || id != QStringLiteral("translation")) &&
                   (app::edition::apiConfiguration || id != QStringLiteral("api-configuration")) &&
                   (app::edition::extendedFeatures || id != QStringLiteral("extended-features"));
        };
        m_pages.removeIf([&pageAvailable](const SettingsPageDefinition& page) {
            return !pageAvailable(page.id);
        });
        for (auto& page : m_pages) {
            for (auto& section : page.sections) {
                section.items.removeIf([](const SettingsItemDefinition& item) {
                    return !item.configurationKey.isEmpty() &&
                           !app::editionConfigurationKeyAvailable(item.configurationKey);
                });
            }
            page.sections.removeIf(
                [](const SettingsSectionDefinition& section) { return section.items.isEmpty(); });
        }
        for (auto& node : m_navigation) {
            if (auto* group = std::get_if<SettingsNavigationGroupDefinition>(&node)) {
                group->pages.removeIf(
                    [&pageAvailable](const SettingsNavigationPageDefinition& page) {
                        return !pageAvailable(page.pageId);
                    });
            }
        }
        m_navigation.removeIf([&pageAvailable](const SettingsNavigationNode& node) {
            const auto* page = std::get_if<SettingsNavigationPageDefinition>(&node);
            return page != nullptr && !pageAvailable(page->pageId);
        });
    }

    // Compile the authoring tree once.  Consumers can now resolve routes and
    // fields in constant-time without repeatedly walking every page.
    for (int pageIndex = 0; pageIndex < m_pages.size(); ++pageIndex) {
        const SettingsPageDefinition& pageDefinition = m_pages.at(pageIndex);
        if (!m_pageIndexById.contains(pageDefinition.id)) {
            m_pageIndexById.insert(pageDefinition.id, pageIndex);
        }
        if (!m_pageIndexByRoute.contains(pageDefinition.route)) {
            m_pageIndexByRoute.insert(pageDefinition.route, pageIndex);
        }
        for (int sectionIndex = 0; sectionIndex < pageDefinition.sections.size(); ++sectionIndex) {
            const SettingsSectionDefinition& sectionDefinition =
                pageDefinition.sections.at(sectionIndex);
            const QString sectionKey =
                pageDefinition.id + QLatin1Char('\x1f') + sectionDefinition.id;
            if (!m_sectionIndexByLocation.contains(sectionKey)) {
                m_sectionIndexByLocation.insert(sectionKey, sectionIndex);
            }
            for (int itemIndex = 0; itemIndex < sectionDefinition.items.size(); ++itemIndex) {
                const SettingsItemDefinition& itemDefinition =
                    sectionDefinition.items.at(itemIndex);
                const QString itemKey = sectionKey + QLatin1Char('\x1f') + itemDefinition.id;
                if (!m_itemIndexByLocation.contains(itemKey)) {
                    m_itemIndexByLocation.insert(itemKey, itemIndex);
                }
                if (const auto* shortcut =
                        std::get_if<SettingsShortcutActionDefinition>(&itemDefinition.payload)) {
                    const int action = static_cast<int>(shortcut->shortcutAction);
                    if (!m_shortcutItemByAction.contains(action)) {
                        m_shortcutItemByAction.insert(action, itemKey);
                    }
                }
            }
        }
    }
}

const QVector<SettingsPageDefinition>& SettingsCatalog::pages() const {
    return m_pages;
}

const QVector<SettingsNavigationNode>& SettingsCatalog::navigation() const {
    return m_navigation;
}

const SettingsLocation& SettingsCatalog::defaultLocation() const {
    return m_defaultLocation;
}

const SettingsPageDefinition* SettingsCatalog::page(const QString& pageId) const {
    const auto found = m_pageIndexById.constFind(pageId);
    return found == m_pageIndexById.cend() ? nullptr : &m_pages.at(found.value());
}

const SettingsPageDefinition* SettingsCatalog::pageForRoute(const QString& route) const {
    const auto found = m_pageIndexByRoute.constFind(route);
    return found == m_pageIndexByRoute.cend() ? nullptr : &m_pages.at(found.value());
}

const SettingsSectionDefinition* SettingsCatalog::section(const QString& pageId,
                                                          const QString& sectionId) const {
    const SettingsPageDefinition* foundPage = page(pageId);
    if (foundPage == nullptr) {
        return nullptr;
    }
    const QString key = pageId + QLatin1Char('\x1f') + sectionId;
    const auto found = m_sectionIndexByLocation.constFind(key);
    return found == m_sectionIndexByLocation.cend() ? nullptr
                                                    : &foundPage->sections.at(found.value());
}

const SettingsItemDefinition* SettingsCatalog::item(const SettingsLocation& location) const {
    const SettingsSectionDefinition* foundSection = section(location.pageId, location.sectionId);
    if (foundSection == nullptr || location.itemId.isEmpty()) {
        return nullptr;
    }
    const QString key = location.pageId + QLatin1Char('\x1f') + location.sectionId +
                        QLatin1Char('\x1f') + location.itemId;
    const auto found = m_itemIndexByLocation.constFind(key);
    return found == m_itemIndexByLocation.cend() ? nullptr : &foundSection->items.at(found.value());
}

std::optional<SettingsCommand>
SettingsCatalog::commandForShortcut(GlobalShortcutAction action) const {
    const SettingsItemDefinition* itemDefinition = itemForShortcut(action);
    if (itemDefinition != nullptr) {
        return std::get<SettingsShortcutActionDefinition>(itemDefinition->payload).command;
    }
    return std::nullopt;
}

const SettingsItemDefinition* SettingsCatalog::itemForShortcut(GlobalShortcutAction action) const {
    const auto found = m_shortcutItemByAction.constFind(static_cast<int>(action));
    if (found == m_shortcutItemByAction.cend()) {
        return nullptr;
    }
    const QStringList parts = found.value().split(QChar('\x1f'));
    if (parts.size() != 3) {
        return nullptr;
    }
    return item({parts.at(0), parts.at(1), parts.at(2)});
}

QString SettingsCatalog::shortcutActionTitle(GlobalShortcutAction action,
                                             int screenshotDelaySeconds) const {
    const SettingsItemDefinition* itemDefinition = itemForShortcut(action);
    if (itemDefinition == nullptr) {
        return {};
    }
    const auto* shortcut = std::get_if<SettingsShortcutActionDefinition>(&itemDefinition->payload);
    Q_ASSERT(shortcut != nullptr);
    QString title = shortcut->trayLabel.isValid() ? shortcut->trayLabel.translated()
                                                  : itemDefinition->title.translated();
    if (shortcut->adjustment == SettingsShortcutAdjustment::ScreenshotDelaySeconds) {
        title = title.arg(std::clamp(screenshotDelaySeconds, 1, 10));
    }
    return title;
}

QVector<SettingsTrayMenuGroupDefinition> SettingsCatalog::trayMenuGroups() const {
    QVector<SettingsTrayMenuGroupDefinition> groups;
    const SettingsPageDefinition* globalShortcutsPage =
        page(QString::fromLatin1(GLOBAL_SHORTCUTS_PAGE_ID));
    if (globalShortcutsPage != nullptr) {
        groups.reserve(globalShortcutsPage->sections.size() + 1);
        for (const SettingsSectionDefinition& sectionDefinition : globalShortcutsPage->sections) {
            SettingsTrayMenuGroupDefinition group;
            group.id = sectionDefinition.id;
            for (const SettingsItemDefinition& itemDefinition : sectionDefinition.items) {
                const auto* shortcut =
                    std::get_if<SettingsShortcutActionDefinition>(&itemDefinition.payload);
                if (shortcut == nullptr || !shortcut->showInTrayMenu) {
                    continue;
                }
                group.options.push_back(
                    {itemDefinition.id,
                     shortcut->trayLabel.isValid() ? shortcut->trayLabel : itemDefinition.title,
                     SettingsTrayMenuOptionKind::QuickAction, shortcut->shortcutAction,
                     shortcut->iconFactory, shortcut->trayCheckable});
            }
            if (!group.options.isEmpty()) {
                groups.push_back(std::move(group));
            }
        }
    }

    SettingsTrayMenuGroupDefinition systemGroup;
    systemGroup.id = QStringLiteral("system");
    systemGroup.options = {
        {QStringLiteral("tray.window-grouping"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Window grouping")),
         SettingsTrayMenuOptionKind::WindowGrouping, GlobalShortcutAction::Screenshot,
         []() { return custom_outlined_icons::Group(); }},
        {QStringLiteral("tray.show-main-window"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Show main interface")),
         SettingsTrayMenuOptionKind::ShowMainWindow, GlobalShortcutAction::Screenshot,
         []() { return custom_outlined_icons::Window(); }},
        {QStringLiteral("tray.restart-app"),
         settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Restart app")),
         SettingsTrayMenuOptionKind::RestartApp, GlobalShortcutAction::Screenshot,
         []() { return custom_outlined_icons::Restart(); }},
        {QStringLiteral("tray.exit"), settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Exit")),
         SettingsTrayMenuOptionKind::Exit, GlobalShortcutAction::Screenshot,
         []() { return custom_outlined_icons::Exit(); }},
    };
    groups.push_back(std::move(systemGroup));
    return groups;
}

QString TrayCommandManifest::shortcutActionTitle(GlobalShortcutAction action,
                                                 int screenshotDelaySeconds) const {
    for (const SettingsTrayMenuGroupDefinition& group : groups) {
        for (const SettingsTrayMenuOptionDefinition& option : group.options) {
            if (option.kind != SettingsTrayMenuOptionKind::QuickAction ||
                option.shortcutAction != action) {
                continue;
            }
            QString title = option.label.translated();
            if (shortcutAdjustments.value(static_cast<int>(action),
                                          SettingsShortcutAdjustment::None) ==
                SettingsShortcutAdjustment::ScreenshotDelaySeconds) {
                title = title.arg(std::clamp(screenshotDelaySeconds, 1, 10));
            }
            return title;
        }
    }
    return {};
}

// This projection is deliberately authored independently of builtInPages().
// Keeping only tray labels, commands, and icon factories avoids pulling the
// full settings hierarchy into the always-on application bootstrap.
TrayCommandManifest buildBuiltInTrayCommandManifest() {
    TrayCommandManifest manifest;
    const auto quick =
        [&manifest](const QString& id, const char* title, GlobalShortcutAction action,
                    std::function<adqt::icons::IconRef()> iconFactory,
                    SettingsShortcutAdjustment adjustment = SettingsShortcutAdjustment::None,
                    bool checkable = false) {
            SettingsTrayMenuOptionDefinition option{
                id,     {"SettingsCatalog", title}, SettingsTrayMenuOptionKind::QuickAction,
                action, std::move(iconFactory),     checkable};
            manifest.shortcutAdjustments.insert(static_cast<int>(action), adjustment);
            return option;
        };

    manifest.groups = {
        {QStringLiteral("screenshot"),
         {quick(QStringLiteral("quick.screenshot"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot"),
                GlobalShortcutAction::Screenshot,
                []() { return custom_twotone_icons::ScreenshotFeature(); }),
          quick(
              QStringLiteral("quick.screenshot-delay"),
              QT_TRANSLATE_NOOP("SettingsCatalog", "Run after %1 seconds"),
              GlobalShortcutAction::ScreenshotDelay,
              []() { return custom_outlined_icons::ScreenshotDelay(); },
              SettingsShortcutAdjustment::ScreenshotDelaySeconds),
          quick(QStringLiteral("quick.screenshot-fixed"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen"),
                GlobalShortcutAction::ScreenshotPinToScreen,
                []() { return custom_outlined_icons::PinToScreen(); }),
          quick(QStringLiteral("quick.screenshot-ocr"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Text recognition"),
                GlobalShortcutAction::ScreenshotOcr,
                []() { return custom_outlined_icons::TextRecognition(); }),
          quick(QStringLiteral("quick.screenshot-ocr-copy"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Copy after text recognition"),
                GlobalShortcutAction::ScreenshotOcrCopy,
                []() { return custom_outlined_icons::TextRecognition(); }),
          quick(QStringLiteral("quick.screenshot-translation"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Text translation"),
                GlobalShortcutAction::ScreenshotTranslation,
                []() { return outlined_icons::Translation(); }),
          quick(QStringLiteral("quick.screenshot-scrolling"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Scrolling screenshot"),
                GlobalShortcutAction::ScreenshotScrolling,
                []() { return custom_outlined_icons::ScrollingScreenshot(); }),
          quick(QStringLiteral("quick.screenshot-copy"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Copy to clipboard"),
                GlobalShortcutAction::ScreenshotCopy,
                []() { return custom_outlined_icons::ScreenshotCopy(); }),
          quick(QStringLiteral("quick.screenshot-save"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Save as file"),
                GlobalShortcutAction::ScreenshotSave,
                []() { return custom_outlined_icons::Save(); }),
          quick(QStringLiteral("quick.screenshot-quick-save"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Quick save"),
                GlobalShortcutAction::ScreenshotQuickSave,
                []() { return custom_outlined_icons::QuickSave(); }),
          quick(QStringLiteral("quick.screenshot-full-screen"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Current monitor"),
                GlobalShortcutAction::ScreenshotFullScreen,
                []() { return custom_outlined_icons::ScreenshotFullScreen(); }),
          quick(QStringLiteral("quick.screenshot-focused-window"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Focused window"),
                GlobalShortcutAction::ScreenshotFocusedWindow,
                []() { return custom_outlined_icons::ScreenshotFocusedWindow(); }),
          quick(QStringLiteral("quick.screenshot-repeat-last-capture"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Last screenshot selection"),
                GlobalShortcutAction::ScreenshotRepeatLastCapture,
                []() { return custom_outlined_icons::ScreenshotRepeatLastCapture(); }),
          quick(QStringLiteral("quick.open-capture-history"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot history"),
                GlobalShortcutAction::OpenCaptureHistory,
                []() { return outlined_icons::History(); })}},
        {QStringLiteral("pin-to-screen"),
         {quick(QStringLiteral("quick.pin-clipboard-content"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Pin clipboard content to screen"),
                GlobalShortcutAction::PinClipboardContent,
                []() { return custom_outlined_icons::PinClipboard(); }),
          quick(QStringLiteral("quick.pin-selected-files"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Pin selected files to screen"),
                GlobalShortcutAction::PinSelectedFiles,
                []() { return custom_outlined_icons::Select(); }),
          quick(QStringLiteral("quick.restore-last-closed-windows"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Restore last closed window"),
                GlobalShortcutAction::RestoreLastClosedWindows,
                []() { return outlined_icons::History(); }),
          quick(QStringLiteral("quick.hide-show-all-windows"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Hide/show all windows"),
                GlobalShortcutAction::HideShowAllWindows, []() { return outlined_icons::Eye(); }),
          quick(QStringLiteral("quick.open-pin-to-screen-management"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Pin to screen management"),
                GlobalShortcutAction::OpenPinToScreenManagement,
                []() { return custom_outlined_icons::PinToScreenManagement(); })}},
        {QStringLiteral("screen-recording"),
         {quick(QStringLiteral("quick.screen-record"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording"),
                GlobalShortcutAction::ScreenRecord,
                []() { return custom_outlined_icons::RecordScreen(); }),
          quick(QStringLiteral("quick.screen-record-copy"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Record/copy video"),
                GlobalShortcutAction::ScreenRecordCopy,
                []() { return custom_outlined_icons::ScreenshotCopy(); }),
          quick(QStringLiteral("quick.open-screen-recording-folder"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Screen recording folder"),
                GlobalShortcutAction::OpenScreenRecordingFolder,
                []() { return custom_outlined_icons::RecordingFolder(); })}},
        {QStringLiteral("other"),
         {quick(QStringLiteral("quick.radial-menu"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Wheel menu"),
                GlobalShortcutAction::RadialMenu,
                [] { return custom_outlined_icons::WheelMenu(); }),
          quick(QStringLiteral("quick.global-canvas"),
                QT_TRANSLATE_NOOP("SettingsCatalog",
                                  "Full-screen canvas (enable/disable click-through)"),
                GlobalShortcutAction::GlobalCanvas,
                []() { return custom_outlined_icons::FullScreenCanvas(); }),
          quick(QStringLiteral("quick.stitch-selected-images"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Image stitching"),
                GlobalShortcutAction::StitchSelectedImages,
                []() { return custom_outlined_icons::ImageStitching(); }),
          quick(QStringLiteral("quick.split-selected-images"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Image splitting"),
                GlobalShortcutAction::SplitSelectedImages,
                []() { return custom_outlined_icons::ImageSplitting(); }),
          quick(QStringLiteral("quick.edit-selected-images"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Image editing"),
                GlobalShortcutAction::EditSelectedImages,
                []() { return custom_outlined_icons::ImageEditing(); }),
          quick(QStringLiteral("quick.compress-selected-images"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Image compression"),
                GlobalShortcutAction::CompressSelectedImages,
                []() { return custom_outlined_icons::ImageCompression(); }),
          quick(QStringLiteral("quick.translate-selected-text"),
                QT_TRANSLATE_NOOP("SettingsCatalog", "Translate selected text"),
                GlobalShortcutAction::TranslateSelectedText,
                []() { return outlined_icons::Translation(); }),
#ifdef Q_OS_WIN
          quick(QStringLiteral("quick.toggle-window-under-cursor-always-on-top"),
                QT_TRANSLATE_NOOP("SettingsCatalog",
                                  "Toggle always on top for the window under the cursor"),
                GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop,
                []() { return custom_outlined_icons::WindowUnderCursorAlwaysOnTop(); }),
#endif
          quick(
              QStringLiteral("quick.toggle-global-hotkeys"),
              QT_TRANSLATE_NOOP("SettingsCatalog", "Disable global shortcuts"),
              GlobalShortcutAction::ToggleGlobalShortcuts,
              []() { return custom_outlined_icons::Disabled(); }, SettingsShortcutAdjustment::None,
              true),
          quick(
              QStringLiteral("quick.toggle-global-mouse"),
              QT_TRANSLATE_NOOP("SettingsCatalog", "Disable global mouse"),
              GlobalShortcutAction::ToggleGlobalMouse,
              []() { return custom_outlined_icons::Mouse(); }, SettingsShortcutAdjustment::None,
              true),
          quick(
              QStringLiteral("quick.toggle-disable-on-focused-fullscreen-window"),
              QT_TRANSLATE_NOOP("SettingsCatalog",
                                "Automatic disabling based on the focused window"),
              GlobalShortcutAction::ToggleFocusedWindowRules,
              []() { return custom_outlined_icons::ScreenshotFullScreen(); },
              SettingsShortcutAdjustment::None, true)}},
        {QStringLiteral("system"),
         {{QStringLiteral("tray.window-grouping"),
           {"SettingsCatalog", QT_TRANSLATE_NOOP("SettingsCatalog", "Window grouping")},
           SettingsTrayMenuOptionKind::WindowGrouping,
           GlobalShortcutAction::Screenshot,
           []() { return custom_outlined_icons::Group(); }},
          {QStringLiteral("tray.show-main-window"),
           {"SettingsCatalog", QT_TRANSLATE_NOOP("SettingsCatalog", "Show main interface")},
           SettingsTrayMenuOptionKind::ShowMainWindow,
           GlobalShortcutAction::Screenshot,
           []() { return custom_outlined_icons::Window(); }},
          {QStringLiteral("tray.restart-app"),
           {"SettingsCatalog", QT_TRANSLATE_NOOP("SettingsCatalog", "Restart app")},
           SettingsTrayMenuOptionKind::RestartApp,
           GlobalShortcutAction::Screenshot,
           []() { return custom_outlined_icons::Restart(); }},
          {QStringLiteral("tray.exit"),
           {"SettingsCatalog", QT_TRANSLATE_NOOP("SettingsCatalog", "Exit")},
           SettingsTrayMenuOptionKind::Exit,
           GlobalShortcutAction::Screenshot,
           []() { return custom_outlined_icons::Exit(); }}}}};

    if constexpr (!app::edition::textTranslation) {
        for (auto& group : manifest.groups) {
            group.options.removeIf([](const SettingsTrayMenuOptionDefinition& option) {
                return option.shortcutAction == GlobalShortcutAction::ScreenshotTranslation ||
                       option.shortcutAction == GlobalShortcutAction::TranslateSelectedText;
            });
        }
        manifest.shortcutAdjustments.remove(
            static_cast<int>(GlobalShortcutAction::ScreenshotTranslation));
        manifest.shortcutAdjustments.remove(
            static_cast<int>(GlobalShortcutAction::TranslateSelectedText));
    }
    return manifest;
}

const TrayCommandManifest& builtInTrayCommandManifest() {
    static const TrayCommandManifest manifest = buildBuiltInTrayCommandManifest();
    return manifest;
}

QString ShortcutToolPresentation::title(int screenshotDelaySeconds) const {
    QString result = label.translated();
    if (adjustment == SettingsShortcutAdjustment::ScreenshotDelaySeconds)
        result = result.arg(std::clamp(screenshotDelaySeconds, 1, 10));
    return result;
}

const ShortcutToolPresentation* builtInShortcutTool(GlobalShortcutAction action) {
    // Materialize only the shortcut items. Auxiliary tools can be used before the
    // settings window and do not need its page hierarchy or search index.
    static const auto tools = [] {
        std::array<ShortcutToolPresentation, globalActionTraitsCatalog.size()> result;
        for (const auto& section : catalogPageGlobalHotkeysSections) {
            for (const auto& factory : section.items) {
                auto item =
                    factory.factory ? factory.factory() : catalogInlineItem(*factory.parameters);
                auto* shortcut = std::get_if<SettingsShortcutActionDefinition>(&item.payload);
                if (shortcut && globalActionSupportedInBuild(shortcut->shortcutAction)) {
                    result[static_cast<std::size_t>(shortcut->shortcutAction)] = {
                        item.title, std::move(shortcut->iconFactory), shortcut->adjustment};
                }
            }
        }
        return result;
    }();
    const auto index = static_cast<std::size_t>(action);
    return index < tools.size() && tools[index].iconFactory ? &tools[index] : nullptr;
}

SettingsLocation SettingsCatalog::resolveLocation(const SettingsLocation& requested) const {
    const SettingsPageDefinition* foundPage = page(requested.pageId);
    if (foundPage == nullptr) {
        return m_defaultLocation;
    }
    SettingsLocation resolved{foundPage->id, {}, {}};
    const SettingsSectionDefinition* foundSection = section(foundPage->id, requested.sectionId);
    if (foundSection == nullptr) {
        if (foundPage->sections.isEmpty()) {
            return foundPage->kind != SettingsPageKind::GeneratedSettings ? resolved
                                                                          : m_defaultLocation;
        }
        foundSection = &foundPage->sections.constFirst();
    }
    resolved.sectionId = foundSection->id;
    if (!requested.itemId.isEmpty()) {
        const SettingsLocation itemLocation{resolved.pageId, resolved.sectionId, requested.itemId};
        if (item(itemLocation) != nullptr) {
            resolved.itemId = requested.itemId;
        }
    }
    return resolved;
}

QVector<SettingsSectionSummary> SettingsCatalog::sectionSummaries(const QString& pageId) const {
    QVector<SettingsSectionSummary> result;
    const SettingsPageDefinition* foundPage = page(pageId);
    if (foundPage == nullptr) {
        return result;
    }
    result.reserve(foundPage->sections.size());
    for (const SettingsSectionDefinition& sectionDefinition : foundPage->sections) {
        result.push_back({sectionDefinition.id, sectionDefinition.title.translated()});
    }
    return result;
}

QStringList SettingsCatalog::validationErrors() const {
    QStringList errors;
    QSet<QString> pageIds;
    QSet<QString> routes;
    QSet<QString> sectionLocations;
    QSet<QString> itemIds;
    QSet<QString> navigationIds;
    QSet<QString> searchIds;
    QSet<QString> objectNames;
    QSet<GlobalShortcutAction> shortcutActions;

    for (const SettingsPageDefinition& pageDefinition : m_pages) {
        addUnique(&errors, &pageIds, pageDefinition.id, QStringLiteral("page id"));
        validateIndexKeyComponent(&errors, pageDefinition.id, QStringLiteral("page id"));
        addUnique(&errors, &routes, pageDefinition.route, QStringLiteral("route"));
        if (!pageDefinition.route.startsWith(u'/')) {
            errors.push_back(
                QStringLiteral("page route must be absolute: %1").arg(pageDefinition.route));
        }
        if (pageDefinition.sections.isEmpty() &&
            pageDefinition.kind == SettingsPageKind::GeneratedSettings) {
            errors.push_back(QStringLiteral("page has no sections: %1").arg(pageDefinition.id));
        }
        addUnique(&errors, &searchIds, QStringLiteral("page:%1").arg(pageDefinition.id),
                  QStringLiteral("generated search id"));
        addUnique(&errors, &objectNames,
                  generatedObjectName(QStringLiteral("settings-page"), pageDefinition.id),
                  QStringLiteral("generated object name"));
        if (!pageDefinition.title.isValid() || !pageDefinition.description.isValid()) {
            errors.push_back(QStringLiteral("page text is incomplete: %1").arg(pageDefinition.id));
        }
        for (const SettingsRelatedLink& link : pageDefinition.relatedLinks) {
            const auto* targetPage = page(link.location.pageId);
            if (!link.title.isValid() || targetPage == nullptr ||
                (!link.location.sectionId.isEmpty() &&
                 section(link.location.pageId, link.location.sectionId) == nullptr) ||
                (!link.location.itemId.isEmpty() && item(link.location) == nullptr)) {
                errors.push_back(
                    QStringLiteral("invalid related settings link: %1").arg(pageDefinition.id));
            }
        }
        for (const SettingsSectionDefinition& sectionDefinition : pageDefinition.sections) {
            addUnique(&errors, &sectionLocations,
                      QStringLiteral("%1/%2").arg(pageDefinition.id, sectionDefinition.id),
                      QStringLiteral("section location"));
            validateIndexKeyComponent(&errors, sectionDefinition.id, QStringLiteral("section id"));
            addUnique(&errors, &searchIds,
                      QStringLiteral("section:%1/%2").arg(pageDefinition.id, sectionDefinition.id),
                      QStringLiteral("generated search id"));
            addUnique(&errors, &objectNames,
                      generatedObjectName(
                          QStringLiteral("settings-section"),
                          QStringLiteral("%1-%2").arg(pageDefinition.id, sectionDefinition.id)),
                      QStringLiteral("generated object name"));
            if (!sectionDefinition.title.isValid() ||
                !sectionDefinition.searchDescription.isValid()) {
                errors.push_back(QStringLiteral("section text is incomplete: %1/%2")
                                     .arg(pageDefinition.id, sectionDefinition.id));
            }
            if (sectionDefinition.items.isEmpty()) {
                errors.push_back(QStringLiteral("section has no items: %1/%2")
                                     .arg(pageDefinition.id, sectionDefinition.id));
            }
            for (const SettingsItemDefinition& itemDefinition : sectionDefinition.items) {
                addUnique(&errors, &itemIds, itemDefinition.id, QStringLiteral("item id"));
                validateIndexKeyComponent(&errors, itemDefinition.id, QStringLiteral("item id"));
                addUnique(&errors, &searchIds, QStringLiteral("item:%1").arg(itemDefinition.id),
                          QStringLiteral("generated search id"));
                addUnique(&errors, &objectNames,
                          generatedObjectName(QStringLiteral("settings-item"), itemDefinition.id),
                          QStringLiteral("generated object name"));
                if (!itemDefinition.title.isValid() || !itemDefinition.description.isValid()) {
                    errors.push_back(
                        QStringLiteral("item text is incomplete: %1").arg(itemDefinition.id));
                }
                for (const TranslatableText& alias : itemDefinition.aliases) {
                    if (!alias.isValid()) {
                        errors.push_back(QStringLiteral("item alias text is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                const auto* schemaEntry =
                    itemDefinition.configurationKey.isEmpty()
                        ? nullptr
                        : storage::ConfigurationSchema::entry(itemDefinition.configurationKey);
                if (!itemDefinition.configurationKey.isEmpty() && schemaEntry == nullptr) {
                    errors.push_back(QStringLiteral("unknown configuration key for %1: %2")
                                         .arg(itemDefinition.id, itemDefinition.configurationKey));
                }
                if (const auto* select =
                        std::get_if<SettingsSelectDefinition>(&itemDefinition.payload);
                    select != nullptr) {
                    QString expectedKey;
                    SettingsSelectSource expectedSource = SettingsSelectSource::Fixed;
                    switch (select->binding) {
                    case SettingsSelectBinding::FullscreenWindowFilter:
                        expectedKey = QStringLiteral("global_shortcuts/fullscreen_window_filter");
                        break;
                    case SettingsSelectBinding::Theme:
                        expectedKey = QStringLiteral("interface/theme_mode");
                        break;
                    case SettingsSelectBinding::SkinDisplayMode:
                        expectedKey = QStringLiteral("interface/skin_display_mode");
                        break;
                    case SettingsSelectBinding::SkinPosition:
                        expectedKey = QStringLiteral("interface/skin_position");
                        break;
                    case SettingsSelectBinding::ToolbarSkinPosition:
                        expectedKey = QStringLiteral("interface/toolbar_skin_position");
                        break;
                    case SettingsSelectBinding::TrayMenuSkinPosition:
                        expectedKey = QStringLiteral("interface/tray_menu_skin_position");
                        break;
                    case SettingsSelectBinding::PinTextFont:
                        expectedKey = QStringLiteral("pin_to_screen/text_font_family");
                        expectedSource = SettingsSelectSource::FontFamilies;
                        break;
                    case SettingsSelectBinding::AppFont:
                        expectedKey = QStringLiteral("interface/app_font");
                        expectedSource = SettingsSelectSource::FontFamilies;
                        break;
                    case SettingsSelectBinding::Language:
                        expectedKey = QStringLiteral("interface/language");
                        expectedSource = SettingsSelectSource::LanguageCatalog;
                        break;
                    case SettingsSelectBinding::ApplicationQoS:
                        expectedKey = QStringLiteral("system/application_qos");
                        break;
                    case SettingsSelectBinding::ApplicationPriority:
                        expectedKey = QStringLiteral("system/application_priority");
                        break;
                    case SettingsSelectBinding::PowerQoS:
                        expectedKey = QStringLiteral("system/power_qos");
                        break;
                    case SettingsSelectBinding::MemoryOptimizationPolicy:
                        expectedKey = QStringLiteral("system/memory_optimization_policy");
                        break;
                    case SettingsSelectBinding::ContextMenuMode:
                        expectedKey = QStringLiteral("system/context_menu_mode");
                        break;
                    case SettingsSelectBinding::Proxy:
                        expectedKey = QStringLiteral("network/proxy");
                        break;
                    case SettingsSelectBinding::UpdateMode:
                        expectedKey = QStringLiteral("updates/mode");
                        break;
                    case SettingsSelectBinding::OcrModelType:
                        expectedKey = QStringLiteral("text_recognition/model_type");
                        break;
                    case SettingsSelectBinding::OcrTextDetectionProcessing:
                        expectedKey = QStringLiteral("text_recognition/text_detection_processing");
                        break;
                    case SettingsSelectBinding::ScreenshotApiMode:
                        expectedKey = QStringLiteral("screenshot/api_mode");
                        break;
                    case SettingsSelectBinding::ScreenRecordingApiMode:
                        expectedKey = QStringLiteral("screen_recording/api_mode");
                        break;
                    case SettingsSelectBinding::SmartSelection:
                        expectedKey = QStringLiteral("screenshot_selection/smart_selection");
                        break;
                    case SettingsSelectBinding::WindowElementApi:
                        expectedKey = QStringLiteral("screenshot/window_element_api");
                        break;
                    case SettingsSelectBinding::ScreenshotToolbarSize:
                        expectedKey = QStringLiteral("screenshot_ui/toolbar_size");
                        break;
                    case SettingsSelectBinding::ToolbarTooltipDelay:
                        expectedKey = QStringLiteral("screenshot_ui/toolbar_tooltip_delay");
                        break;
                    case SettingsSelectBinding::SelectionTransitionAnimation:
                        expectedKey =
                            QStringLiteral("screenshot_ui/selection_transition_animation");
                        break;
                    case SettingsSelectBinding::DrawingCursorMode:
                        expectedKey = storage::drawing_cursor::configurationKey();
                        break;
                    case SettingsSelectBinding::ColorPickerDisplayMode:
                        expectedKey = QStringLiteral("screenshot_ui/color_picker_display_mode");
                        break;
                    case SettingsSelectBinding::OcrFillStyle:
                        expectedKey = QStringLiteral("text_recognition/fill_style");
                        break;
                    case SettingsSelectBinding::OcrDefaultFormatting:
                        expectedKey = QStringLiteral("text_recognition/default_formatting");
                        break;
                    case SettingsSelectBinding::OcrDefaultPunctuation:
                        expectedKey = QStringLiteral("text_recognition/default_punctuation");
                        break;
                    case SettingsSelectBinding::ScreenshotOcrAction:
                        expectedKey =
                            QStringLiteral("screenshot/auto_execute_after_text_recognition");
                        break;
                    case SettingsSelectBinding::ScreenshotDoubleClickAction:
                        expectedKey = QStringLiteral("screenshot/double_click_action");
                        break;
                    case SettingsSelectBinding::ScreenshotMiddleClickAction:
                        expectedKey = QStringLiteral("screenshot/middle_mouse_button_action");
                        break;
                    case SettingsSelectBinding::PinMiddleClickAction:
                        expectedKey = QStringLiteral("pin_to_screen/middle_mouse_button_action");
                        break;
                    case SettingsSelectBinding::PinDoubleClickAction:
                        expectedKey = QStringLiteral("pin_to_screen/double_click_action");
                        break;
                    case SettingsSelectBinding::PinDuplicateContentAction:
                        expectedKey = QStringLiteral("pin_to_screen/duplicate_content_action");
                        break;
                    case SettingsSelectBinding::PinImageScalingEffect:
                        expectedKey = QStringLiteral("pin_to_screen/image_scaling_effect");
                        break;
                    case SettingsSelectBinding::FloatingToolbarDropBehavior:
                        expectedKey = QStringLiteral("floating_toolbar/drop_behavior");
                        break;
                    case SettingsSelectBinding::RadialMenuButtonSize:
                        expectedKey = storage::radialMenuButtonSizeKey();
                        break;
                    case SettingsSelectBinding::PinMouseWheelZoomMode:
                        expectedKey = QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode");
                        break;
                    case SettingsSelectBinding::ScreenRecordingMicrophoneDevice:
                        expectedKey = QStringLiteral("screen_recording/microphone_device_id");
                        expectedSource = SettingsSelectSource::LocalDevices;
                        break;
                    case SettingsSelectBinding::ScreenRecordingMicrophoneNoiseReduction:
                        expectedKey = QStringLiteral("screen_recording/microphone_noise_reduction");
                        break;
                    case SettingsSelectBinding::ScreenRecordingAudioQuality:
                        expectedKey = QStringLiteral("screen_recording/audio_quality");
                        break;
                    case SettingsSelectBinding::ScreenRecordingClarity:
                        expectedKey = QStringLiteral("screen_recording/clarity");
                        break;
                    case SettingsSelectBinding::ScreenRecordingFrameRate:
                        expectedKey = QStringLiteral("screen_recording/frame_rate");
                        break;
                    case SettingsSelectBinding::AnimatedImageClarity:
                        expectedKey = QStringLiteral("screen_recording/animated_image_clarity");
                        break;
                    case SettingsSelectBinding::AnimatedImageFrameRate:
                        expectedKey = QStringLiteral("screen_recording/animated_image_frame_rate");
                        break;
                    case SettingsSelectBinding::ScreenRecordingEncoder:
                        expectedKey = QStringLiteral("screen_recording/encoder");
                        break;
                    case SettingsSelectBinding::ScreenRecordingExportEncodingPreset:
                        expectedKey = QStringLiteral("screen_recording/export_encoding_preset");
                        break;
                    case SettingsSelectBinding::ScreenRecordingEncodingPreset:
                        expectedKey = QStringLiteral("screen_recording/encoding_preset");
                        break;
                    case SettingsSelectBinding::ScreenshotPdfPageSize:
                        expectedKey = QStringLiteral("screenshot/pdf_page_size");
                        break;
                    case SettingsSelectBinding::ScreenshotPdfOrientation:
                        expectedKey = QStringLiteral("screenshot/pdf_orientation");
                        break;
                    case SettingsSelectBinding::ScreenshotImageFormat:
                        expectedKey = QStringLiteral("screenshot/image_format");
                        break;
                    case SettingsSelectBinding::ScreenshotCompressionLevel:
                        expectedKey = QStringLiteral("screenshot/compression_level");
                        break;
                    case SettingsSelectBinding::HistoryRetentionMode:
                        expectedKey = QStringLiteral("capture_history/retention_mode");
                        break;
                    case SettingsSelectBinding::HistoryCompressionLevel:
                        expectedKey = QStringLiteral("capture_history/compression_level");
                        break;
                    case SettingsSelectBinding::PinnedHistoryCompressionLevel:
                        expectedKey = QStringLiteral("pinned_history/compression_level");
                        break;
                    case SettingsSelectBinding::ScreenshotSaveAsFileDialog:
                        expectedKey = QStringLiteral("screenshot/save_as_file_dialog");
                        break;
                    case SettingsSelectBinding::TrayLeftClickAction:
                        expectedKey = QStringLiteral("tray/left_click_action");
                        break;
                    case SettingsSelectBinding::TrayMiddleClickAction:
                        expectedKey = QStringLiteral("tray/middle_click_action");
                        break;
                    case SettingsSelectBinding::TranslationLayoutProcessing:
                        expectedKey = QStringLiteral("screenshot_translation/layout_processing");
                        break;
                    case SettingsSelectBinding::TranslationSourceLanguage:
                        expectedKey = QStringLiteral("screenshot_translation/source_language");
                        break;
                    case SettingsSelectBinding::TranslationPrimaryTargetLanguage:
                        expectedKey = QStringLiteral("screenshot_translation/target_language");
                        break;
                    case SettingsSelectBinding::TranslationSecondaryTargetLanguage:
                        expectedKey =
                            QStringLiteral("screenshot_translation/secondary_target_language");
                        break;
                    case SettingsSelectBinding::TranslationService:
                        expectedKey = QStringLiteral("screenshot_translation/model");
                        expectedSource = SettingsSelectSource::TranslationServices;
                        break;
                    case SettingsSelectBinding::ScreenshotHiDpiImageScaling:
                        expectedKey = QStringLiteral("screenshot/hidpi_image_scaling");
                        break;
                    case SettingsSelectBinding::ScreenshotSelectionResizeMode:
                        expectedKey = QStringLiteral("screenshot/selection_resize_mode");
                        break;
                    }
                    if (schemaEntry == nullptr ||
                        (schemaEntry->valueKind != storage::ConfigurationValueKind::String &&
                         schemaEntry->valueKind != storage::ConfigurationValueKind::Integer) ||
                        (select->options.isEmpty() &&
                         select->source != SettingsSelectSource::TranslationServices)) {
                        errors.push_back(
                            QStringLiteral("select item is incomplete: %1").arg(itemDefinition.id));
                    }
                    if (itemDefinition.configurationKey != expectedKey ||
                        select->source != expectedSource ||
                        (select->control == SettingsSelectDefinition::Control::Segmented &&
                         select->source != SettingsSelectSource::Fixed)) {
                        errors.push_back(QStringLiteral("select binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                    QSet<QString> configuredValues;
                    for (const SettingsOptionDefinition& option : select->options) {
                        configuredValues.insert(option.value.toString());
                        if (!option.label.isValid()) {
                            errors.push_back(QStringLiteral("select option text is incomplete: %1")
                                                 .arg(itemDefinition.id));
                        }
                        if (schemaEntry != nullptr && !storage::ConfigurationSchema::normalize(
                                                           itemDefinition.configurationKey,
                                                           QJsonValue::fromVariant(option.value))
                                                           .valid) {
                            errors.push_back(QStringLiteral("select option is invalid: %1")
                                                 .arg(itemDefinition.id));
                        }
                    }
                    QSet<QString> allowed;
                    if (schemaEntry != nullptr) {
                        for (const QString& allowedValue : schemaEntry->allowedStringValues) {
                            allowed.insert(allowedValue);
                        }
                    }
                    if (!allowed.isEmpty() && configuredValues != allowed) {
                        errors.push_back(QStringLiteral("select options do not match schema: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* switchDefinition =
                        std::get_if<SettingsSwitchDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (switchDefinition->binding) {
                    case SettingsSwitchBinding::PinnedHistoryEnabled:
                        expectedKey = QStringLiteral("pinned_history/enabled");
                        break;
                    case SettingsSwitchBinding::HistoryKeepPermanently:
                        expectedKey = QStringLiteral("capture_history/keep_permanently");
                        break;
                    case SettingsSwitchBinding::PinnedHistoryKeepPermanently:
                        expectedKey = QStringLiteral("pinned_history/keep_permanently");
                        break;
                    case SettingsSwitchBinding::OcrResidentProcess:
                        expectedKey = QStringLiteral("text_recognition/resident_process");
                        break;
                    case SettingsSwitchBinding::OcrHardwareAcceleration:
                        expectedKey = QStringLiteral("text_recognition/hardware_acceleration");
                        break;
                    case SettingsSwitchBinding::OcrModelHotStart:
                        expectedKey = QStringLiteral("text_recognition/model_hot_start");
                        break;
                    case SettingsSwitchBinding::ScreenshotAreaTypeHint:
                        expectedKey = QStringLiteral("screenshot_ui/area_type_hint_enabled");
                        break;
                    case SettingsSwitchBinding::ShowGuidesByDefault:
                        expectedKey = QStringLiteral("screenshot_ui/show_guides_by_default");
                        break;
                    case SettingsSwitchBinding::AdaptiveGuideColors:
                        expectedKey = QStringLiteral("screenshot_ui/adaptive_guide_colors");
                        break;
                    case SettingsSwitchBinding::ShowEditSelectionToolbar:
                        expectedKey = QStringLiteral("screenshot_ui/show_edit_selection_toolbar");
                        break;
                    case SettingsSwitchBinding::FloatingToolbarEnabled:
                        expectedKey = QStringLiteral("floating_toolbar/enabled");
                        break;
                    case SettingsSwitchBinding::TrayEnabled:
                        expectedKey = QStringLiteral("tray/enabled");
                        break;
                    case SettingsSwitchBinding::TrayUseSystemIconColor:
                        expectedKey = QStringLiteral("tray/use_system_icon_color");
                        break;
                    case SettingsSwitchBinding::ScreenshotQuickSelectionModification:
                        expectedKey = QStringLiteral("screenshot/quick_selection_modification");
                        break;
                    case SettingsSwitchBinding::ScreenshotPreciseScrollingCrop:
                        expectedKey = QStringLiteral("screenshot/precise_scrolling_crop");
                        break;
                    case SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot:
                        expectedKey =
                            QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot");
                        break;
                    case SettingsSwitchBinding::SilentExecutionMinimalMode:
                        expectedKey = QStringLiteral("silent_execution/minimal_mode");
                        break;
                    case SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport:
                        expectedKey = QStringLiteral("screenshot/play_shutter_sound_on_export");
                        break;
                    case SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut:
                        expectedKey =
                            QStringLiteral("screenshot/confirm_before_exiting_via_shortcut");
                        break;
                    case SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode:
                        expectedKey = QStringLiteral("screenshot/auto_recognize_qr_code");
                        break;
                    case SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors:
                        expectedKey = QStringLiteral("screenshot/restore_original_screen_colors");
                        break;
                    case SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard:
                        expectedKey = QStringLiteral("screenshot/copy_image_file_to_clipboard");
                        break;
                    case SettingsSwitchBinding::
                        ScreenshotKeepAnnotationsEditableAfterPinningToScreen:
                        expectedKey = QStringLiteral(
                            "screenshot/keep_annotations_editable_after_pinning_to_screen");
                        break;
                    case SettingsSwitchBinding::ScreenshotShowSaveResult:
                        expectedKey = QStringLiteral("screenshot/show_save_result");
                        break;
                    case SettingsSwitchBinding::SaveRecognitionResultAsImage:
                        expectedKey =
                            QStringLiteral("text_recognition/save_recognition_result_as_image");
                        break;
                    case SettingsSwitchBinding::ShowOriginalImagePreview:
                        expectedKey =
                            QStringLiteral("text_recognition/show_original_image_preview");
                        break;
                    case SettingsSwitchBinding::ShowTextHighlighting:
                        expectedKey = QStringLiteral("text_recognition/show_text_highlighting");
                        break;
                    case SettingsSwitchBinding::PinAutomaticTextRecognition:
                        expectedKey = QStringLiteral("pin_to_screen/automatic_text_recognition");
                        break;
                    case SettingsSwitchBinding::PinQuickTextSelection:
                        expectedKey =
                            QStringLiteral("pin_to_screen/text_selection_on_recognition_results");
                        break;
                    case SettingsSwitchBinding::PinRectangularTextSelectionWhenDisplayed:
                        expectedKey = QStringLiteral(
                            "pin_to_screen/rectangular_text_selection_when_displayed");
                        break;
                    case SettingsSwitchBinding::PinQuickAnnotationForSelectedText:
                        expectedKey =
                            QStringLiteral("pin_to_screen/quick_annotation_for_selected_text");
                        break;
                    case SettingsSwitchBinding::PinAutoResizeWindow:
                        expectedKey = QStringLiteral("pin_to_screen/auto_resize_window");
                        break;
                    case SettingsSwitchBinding::PinShowWindowButtons:
                        expectedKey = QStringLiteral("pin_to_screen/show_window_buttons");
                        break;
                    case SettingsSwitchBinding::PinShakeWindowToHideOthers:
                        expectedKey = QStringLiteral("pin_to_screen/shake_window_to_hide_others");
                        break;
                    case SettingsSwitchBinding::PinShowBorderByDefault:
                        expectedKey = QStringLiteral("pin_to_screen/show_border_by_default");
                        break;
                    case SettingsSwitchBinding::PinShowShadowByDefault:
                        expectedKey = QStringLiteral("pin_to_screen/show_shadow_by_default");
                        break;
                    case SettingsSwitchBinding::PinExitAnnotationModeBeforeClosing:
                        expectedKey =
                            QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing");
                        break;
                    case SettingsSwitchBinding::PinConfirmBeforeClosingWindow:
                        expectedKey = QStringLiteral("pin_to_screen/confirm_before_closing_window");
                        break;
                    case SettingsSwitchBinding::PinConfirmBeforeDestroyingWindow:
                        expectedKey =
                            QStringLiteral("pin_to_screen/confirm_before_destroying_window");
                        break;
                    case SettingsSwitchBinding::StandaloneTranslationWindow:
                        expectedKey =
                            QStringLiteral("extended_features/standalone_translation_window");
                        break;
                    case SettingsSwitchBinding::TranslationPageEnabled:
                        expectedKey = QStringLiteral("extended_features/translation_page_enabled");
                        break;
                    case SettingsSwitchBinding::JumpToTranslationPage:
                        expectedKey = QStringLiteral("extended_features/jump_to_translation_page");
                        break;
                    case SettingsSwitchBinding::OriginalImageTranslation:
                        expectedKey =
                            QStringLiteral("screenshot_translation/original_image_translation");
                        break;
                    case SettingsSwitchBinding::CopyTranslationResultsAsImage:
                        expectedKey = QStringLiteral(
                            "screenshot_translation/copy_translation_results_as_image");
                        break;
                    case SettingsSwitchBinding::SeparateRecordingAudioTracks:
                        expectedKey = QStringLiteral("screen_recording/separate_audio_tracks");
                        break;
                    case SettingsSwitchBinding::LoopAnimatedImages:
                        expectedKey = QStringLiteral("screen_recording/loop_animated_images");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingCaptureToolbar:
                        expectedKey =
                            QStringLiteral("screen_recording/capture_toolbar_in_recording");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingAutoHideToolbar:
                        expectedKey = QStringLiteral("screen_recording/auto_hide_toolbar");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingShowStatusPrompts:
                        expectedKey = QStringLiteral("screen_recording/show_status_prompts");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds:
                        expectedKey =
                            QStringLiteral("screen_recording/auto_exit_after_recording_ends");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes:
                        expectedKey =
                            QStringLiteral("screen_recording/notify_after_export_completes");
                        break;
                    case SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose:
                        expectedKey =
                            QStringLiteral("screen_recording/delete_files_on_recording_close");
                        break;
                    case SettingsSwitchBinding::FocusedWindowRulesEnabled:
                        expectedKey =
                            QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window");
                        break;
                    case SettingsSwitchBinding::ContextMenuMerge:
                        expectedKey = QStringLiteral("system/context_menu_merge");
                        break;
                    case SettingsSwitchBinding::McpEnabled:
                        expectedKey = QStringLiteral("mcp/enabled");
                        break;
                    case SettingsSwitchBinding::LaunchAsAdministrator:
                        expectedKey = QStringLiteral("system/launch_as_administrator");
                        break;
                    case SettingsSwitchBinding::AutoStartAtBoot:
                        expectedKey = QStringLiteral("system/auto_start_at_boot");
                        break;
                    case SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements:
                        expectedKey =
                            QStringLiteral("drawing/automatically_select_newly_created_elements");
                        break;
                    case SettingsSwitchBinding::DrawingDeleteTextAfterCursor:
                        expectedKey = QStringLiteral("drawing/delete_text_after_cursor");
                        break;
                    case SettingsSwitchBinding::DrawingRememberLastUsedTool:
                        expectedKey = QStringLiteral("drawing/remember_last_used_tool");
                        break;
                    case SettingsSwitchBinding::DrawingSyncToolColors:
                        expectedKey = QStringLiteral("drawing/sync_tool_colors");
                        break;
                    case SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton:
                        expectedKey =
                            QStringLiteral("drawing/always_show_first_toolbar_group_button");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::Boolean) {
                        errors.push_back(QStringLiteral("switch binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* multi =
                        std::get_if<SettingsMultiSelectDefinition>(&itemDefinition.payload)) {
                    QString scopedKey;
                    QString expectedKey;
                    switch (multi->binding) {
                    case SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools:
                        expectedKey = QStringLiteral("drawing/automatic_selection_excluded_tools");
                        break;
                    case SettingsMultiSelectBinding::DrawingQuickSelectionDisabledTools:
                        expectedKey = QStringLiteral("drawing/quick_selection_disabled_tools");
                        break;
                    case SettingsMultiSelectBinding::TrayMenuOptions:
                        expectedKey = QStringLiteral("tray/menu_options");
                        break;
                    default:
                        if (const auto trigger = exportTriggerForBinding(multi->binding)) {
                            expectedKey = storage::exportTaskRow(*trigger).key.toString();
                            scopedKey = storage::exportTaskScopedKey(*trigger);
                        }
                        break;
                    case SettingsMultiSelectBinding::SilentExecutionScenarios:
                        expectedKey = QStringLiteral("silent_execution/applies_to");
                        break;
                    case SettingsMultiSelectBinding::SilentExecutionExcludedActions:
                        expectedKey = QStringLiteral("silent_execution/excluded_actions");
                        break;
                    case SettingsMultiSelectBinding::ScreenshotShowCursor:
                        expectedKey = QStringLiteral("screenshot/capture_cursor");
                        break;
                    case SettingsMultiSelectBinding::ScreenshotShutterSoundNotification:
                        expectedKey = QStringLiteral("screenshot/shutter_sound_notification");
                        break;
                    case SettingsMultiSelectBinding::ContextMenuOptions:
                        expectedKey = QStringLiteral("system/context_menu_options");
                        break;
                    case SettingsMultiSelectBinding::WindowDisableScope:
                        expectedKey = QStringLiteral("global_shortcuts/fullscreen_disable_scope");
                        break;
                    case SettingsMultiSelectBinding::PinIgnoredExportImageProcessing:
                        expectedKey =
                            QStringLiteral("pin_to_screen/ignore_image_processing_on_export");
                        break;
                    }
                    QSet<QString> configuredValues;
                    for (const SettingsOptionDefinition& option : multi->options) {
                        configuredValues.insert(option.value.toString());
                        if (!option.label.isValid()) {
                            errors.push_back(
                                QStringLiteral("multi-select option text is incomplete: %1")
                                    .arg(itemDefinition.id));
                        }
                    }
                    QSet<QString> allowed;
                    if (schemaEntry != nullptr) {
                        allowed = QSet<QString>(schemaEntry->allowedStringValues.cbegin(),
                                                schemaEntry->allowedStringValues.cend());
                    }
                    if (const auto* scopedEntry = storage::ConfigurationSchema::entry(scopedKey)) {
                        for (const auto& id : scopedEntry->allowedStringValues)
                            allowed.insert(id);
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::StringList ||
                        multi->options.isEmpty() || configuredValues != allowed) {
                        errors.push_back(QStringLiteral("multi-select binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* integer =
                        std::get_if<SettingsIntegerDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (integer->binding) {
                    case SettingsIntegerBinding::PinTextMaximumWidth:
                        expectedKey = QStringLiteral("pin_to_screen/text_maximum_width");
                        break;
                    case SettingsIntegerBinding::PinTextFontSize:
                        expectedKey = QStringLiteral("pin_to_screen/text_font_size");
                        break;
                    case SettingsIntegerBinding::HistoryRetentionDays:
                        expectedKey = QStringLiteral("capture_history/retention_days");
                        break;
                    case SettingsIntegerBinding::PinnedHistoryRetentionDays:
                        expectedKey = QStringLiteral("pinned_history/retention_days");
                        break;
                    case SettingsIntegerBinding::HistoryMaxEntries:
                        expectedKey = QStringLiteral("capture_history/max_entries");
                        break;
                    case SettingsIntegerBinding::PinnedHistoryMaxEntries:
                        expectedKey = QStringLiteral("pinned_history/max_entries");
                        break;
                    case SettingsIntegerBinding::HistoryMaxDiskMiB:
                        expectedKey = QStringLiteral("capture_history/max_disk_mib");
                        break;
                    case SettingsIntegerBinding::PinnedHistoryMaxDiskMiB:
                        expectedKey = QStringLiteral("pinned_history/max_disk_mib");
                        break;
                    case SettingsIntegerBinding::ScreenshotDelaySeconds:
                        expectedKey = QStringLiteral("screenshot/delay_seconds");
                        break;
                    case SettingsIntegerBinding::TranslationLanguageDetectionConfidenceThreshold:
                        expectedKey = QStringLiteral(
                            "screenshot_translation/language_detection_confidence_threshold");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::Integer ||
                        !schemaEntry->integerRange.has_value()) {
                        errors.push_back(QStringLiteral("integer binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* shortcut =
                        std::get_if<SettingsShortcutActionDefinition>(&itemDefinition.payload)) {
                    const QString expectedKey =
                        globalShortcutConfigurationKey(shortcut->shortcutAction);
                    if (schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::ShortcutList ||
                        schemaEntry->maximumListItems != 2 || !shortcut->iconFactory ||
                        itemDefinition.configurationKey != expectedKey) {
                        errors.push_back(QStringLiteral("shortcut item is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                    if (shortcutActions.contains(shortcut->shortcutAction)) {
                        errors.push_back(
                            QStringLiteral("duplicate shortcut action: %1").arg(itemDefinition.id));
                    } else {
                        shortcutActions.insert(shortcut->shortcutAction);
                    }
                    if (shortcut->command.kind == SettingsCommandKind::Navigate) {
                        if (shortcut->command.location.isEmpty() ||
                            resolveLocation(shortcut->command.location) !=
                                shortcut->command.location) {
                            errors.push_back(QStringLiteral("shortcut navigation is invalid: %1")
                                                 .arg(itemDefinition.id));
                        }
                    } else if (shortcut->command.location != SettingsLocation{}) {
                        errors.push_back(
                            QStringLiteral("shortcut command location is unexpected: %1")
                                .arg(itemDefinition.id));
                    }
                    const SettingsCommandKind expectedCommand =
                        shortcut->shortcutAction == GlobalShortcutAction::Screenshot
                            ? SettingsCommandKind::CaptureScreenshot
                        : shortcut->shortcutAction == GlobalShortcutAction::OpenSettings
                            ? SettingsCommandKind::Navigate
                            : SettingsCommandKind::ExecuteQuickAction;
                    if (shortcut->command.kind != expectedCommand) {
                        errors.push_back(QStringLiteral("shortcut command is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                    if (shortcut->command.kind == SettingsCommandKind::ExecuteQuickAction &&
                        shortcut->command.shortcutAction != shortcut->shortcutAction) {
                        errors.push_back(QStringLiteral("quick action command is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                    const bool isDelayAction =
                        shortcut->shortcutAction == GlobalShortcutAction::ScreenshotDelay;
                    if (shortcut->adjustment ==
                        SettingsShortcutAdjustment::ScreenshotDelaySeconds) {
                        const auto* delaySchema = storage::ConfigurationSchema::entry(
                            QStringLiteral("screenshot/delay_seconds"));
                        if (!isDelayAction || delaySchema == nullptr ||
                            delaySchema->valueKind != storage::ConfigurationValueKind::Integer ||
                            !delaySchema->integerRange.has_value() ||
                            delaySchema->integerRange->minimum != 1 ||
                            delaySchema->integerRange->maximum != 10) {
                            errors.push_back(
                                QStringLiteral("shortcut adjustment is incompatible: %1")
                                    .arg(itemDefinition.id));
                        }
                    } else if (isDelayAction) {
                        errors.push_back(QStringLiteral("delay shortcut adjustment is missing: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* local =
                        std::get_if<SettingsLocalShortcutDefinition>(&itemDefinition.payload)) {
                    validateIndexKeyComponent(&errors, local->shortcutId,
                                              QStringLiteral("local shortcut id"));
                    const QString expectedKey =
                        shortcuts::localShortcutKey(local->category, local->shortcutId);
                    if (local->shortcutId.isEmpty() || !local->iconFactory ||
                        shortcuts::localShortcutCategory(expectedKey) != local->category ||
                        itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::ShortcutList ||
                        local->maximumShortcutCount < 1 ||
                        schemaEntry->maximumListItems != local->maximumShortcutCount) {
                        errors.push_back(QStringLiteral("local shortcut item is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* globalMouse =
                        std::get_if<SettingsGlobalMouseActionDefinition>(&itemDefinition.payload)) {
                    const QString expectedKey = globalMouseConfigurationKey(globalMouse->action);
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::Structured) {
                        errors.push_back(QStringLiteral("global mouse item is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* slider =
                        std::get_if<SettingsSliderDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (slider->binding) {
                    case SettingsSliderBinding::AppFontSize:
                        expectedKey = QStringLiteral("interface/app_font_size");
                        break;
                    case SettingsSliderBinding::ShortcutHintOpacity:
                        expectedKey = QStringLiteral("screenshot_ui/shortcut_hint_opacity");
                        break;
                    case SettingsSliderBinding::FloatingToolbarOpacity:
                        expectedKey = QStringLiteral("floating_toolbar/opacity");
                        break;
                    case SettingsSliderBinding::ScreenshotImageQuality:
                        expectedKey = QStringLiteral("screenshot/image_quality");
                        break;
                    case SettingsSliderBinding::ScreenRecordingVideoQuality:
                        expectedKey = QStringLiteral("screen_recording/video_quality");
                        break;
                    case SettingsSliderBinding::SkinOpacity:
                        expectedKey = QStringLiteral("interface/skin_opacity");
                        break;
                    case SettingsSliderBinding::SkinBlurLevel:
                        expectedKey = QStringLiteral("interface/skin_blur_level");
                        break;
                    case SettingsSliderBinding::SkinMaskOpacity:
                        expectedKey = QStringLiteral("interface/skin_mask_opacity");
                        break;
                    case SettingsSliderBinding::PinBorderWidth:
                        expectedKey = QStringLiteral("pin_to_screen/border_width");
                        break;
                    case SettingsSliderBinding::PinMouseWheelOpacityStep:
                        expectedKey = QStringLiteral("pin_to_screen/mouse_wheel_opacity_step");
                        break;
                    case SettingsSliderBinding::PinMouseWheelZoomStep:
                        expectedKey = QStringLiteral("pin_to_screen/mouse_wheel_zoom_step");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::Integer ||
                        !schemaEntry->integerRange.has_value() ||
                        (slider->binding != SettingsSliderBinding::SkinBlurLevel &&
                         !slider->suffix.isValid())) {
                        errors.push_back(QStringLiteral("slider binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* color =
                        std::get_if<SettingsColorDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (color->binding) {
                    case SettingsColorBinding::PinTextColor:
                        expectedKey = QStringLiteral("pin_to_screen/text_color");
                        break;
                    case SettingsColorBinding::PinTextBackgroundColor:
                        expectedKey = QStringLiteral("pin_to_screen/text_background_color");
                        break;
                    case SettingsColorBinding::ThemePrimaryColor:
                        expectedKey = QStringLiteral("interface/theme_primary_color");
                        break;
                    case SettingsColorBinding::SelectionBorderColor:
                        expectedKey = QStringLiteral("screenshot_ui/selection_border_color");
                        break;
                    case SettingsColorBinding::SelectionMaskColor:
                        expectedKey = QStringLiteral("screenshot_ui/selection_mask_color");
                        break;
                    case SettingsColorBinding::CursorGuideLineColor:
                        expectedKey = QStringLiteral("screenshot_ui/cursor_guide_line_color");
                        break;
                    case SettingsColorBinding::SelectionCenterGuideLineColor:
                        expectedKey =
                            QStringLiteral("screenshot_ui/selection_center_guide_line_color");
                        break;
                    case SettingsColorBinding::SelectionGridGuideLineColor:
                        expectedKey =
                            QStringLiteral("screenshot_ui/selection_grid_guide_line_color");
                        break;
                    case SettingsColorBinding::MonitorCenterGuideLineColor:
                        expectedKey =
                            QStringLiteral("screenshot_ui/monitor_center_guide_line_color");
                        break;
                    case SettingsColorBinding::ColorPickerCenterGuideLineColor:
                        expectedKey =
                            QStringLiteral("screenshot_ui/color_picker_center_guide_line_color");
                        break;
                    case SettingsColorBinding::PinBorderColor:
                        expectedKey = QStringLiteral("pin_to_screen/border_color");
                        break;
                    case SettingsColorBinding::PinBorderActiveColor:
                        expectedKey = QStringLiteral("pin_to_screen/border_active_color");
                        break;
                    case SettingsColorBinding::PinLockedBorderColor:
                        expectedKey = QStringLiteral("pin_to_screen/locked_border_color");
                        break;
                    case SettingsColorBinding::PinShadowColor:
                        expectedKey = QStringLiteral("pin_to_screen/shadow_color");
                        break;
                    case SettingsColorBinding::PinShadowActiveColor:
                        expectedKey = QStringLiteral("pin_to_screen/shadow_active_color");
                        break;
                    case SettingsColorBinding::PinLockedShadowColor:
                        expectedKey = QStringLiteral("pin_to_screen/locked_shadow_color");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::String ||
                        color->alphaChannelEnabled !=
                            (color->binding != SettingsColorBinding::ThemePrimaryColor)) {
                        errors.push_back(QStringLiteral("color binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* palette =
                        std::get_if<SettingsColorPaletteDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (palette->binding) {
                    case SettingsColorPaletteBinding::StrokeColors:
                        expectedKey = QStringLiteral("screenshot/stroke_color_presets");
                        break;
                    case SettingsColorPaletteBinding::FillColors:
                        expectedKey = QStringLiteral("screenshot/fill_color_presets");
                        break;
                    case SettingsColorPaletteBinding::HighlightColors:
                        expectedKey = QStringLiteral("screenshot/highlight_color_presets");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::StringList ||
                        palette->colorCount <= 0 || !palette->buttonLabel.isValid() ||
                        (schemaEntry != nullptr &&
                         schemaEntry->defaultValue.toArray().size() != palette->colorCount)) {
                        errors.push_back(QStringLiteral("color palette binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* presets =
                        std::get_if<SettingsNumericPresetsDefinition>(&itemDefinition.payload)) {
                    const auto spec = storage::drawing_presets::definition(presets->binding);
                    if (itemDefinition.configurationKey != spec.key || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::Structured ||
                        !presets->buttonLabel.isValid() ||
                        schemaEntry->defaultValue !=
                            storage::drawing_presets::toJson(spec.defaults)) {
                        errors.push_back(
                            QStringLiteral("numeric preset binding is incompatible: %1")
                                .arg(itemDefinition.id));
                    }
                }
                if (const auto* radio =
                        std::get_if<SettingsRadioDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (radio->binding) {
                    case SettingsRadioBinding::TrayIcon:
                        expectedKey = QStringLiteral("tray/icon");
                        break;
                    case SettingsRadioBinding::TrayDarkIcon:
                        expectedKey = QStringLiteral("tray/dark_icon");
                        break;
                    }
                    QSet<QString> configuredValues;
                    for (const SettingsRadioOptionDefinition& option : radio->options) {
                        configuredValues.insert(option.value.toString());
                        if (!option.label.isValid() || option.iconResource.isEmpty()) {
                            errors.push_back(QStringLiteral("radio option is incomplete: %1")
                                                 .arg(itemDefinition.id));
                        }
                    }
                    QSet<QString> allowed;
                    if (schemaEntry != nullptr) {
                        for (const QString& value : schemaEntry->allowedStringValues) {
                            allowed.insert(value);
                        }
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::String ||
                        radio->options.isEmpty() || configuredValues != allowed) {
                        errors.push_back(QStringLiteral("radio binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* filePath =
                        std::get_if<SettingsFilePathDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (filePath->binding) {
                    case SettingsFilePathBinding::TrayCustomIcon:
                        expectedKey = QStringLiteral("tray/custom_icon");
                        break;
                    case SettingsFilePathBinding::TrayDarkCustomIcon:
                        expectedKey = QStringLiteral("tray/dark_custom_icon");
                        break;
                    case SettingsFilePathBinding::SkinPath:
                        expectedKey = QStringLiteral("interface/skin_path");
                        break;
                    case SettingsFilePathBinding::ToolbarSkinPath:
                        expectedKey = QStringLiteral("interface/toolbar_skin_path");
                        break;
                    case SettingsFilePathBinding::TrayMenuSkinPath:
                        expectedKey = QStringLiteral("interface/tray_menu_skin_path");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::String ||
                        !filePath->buttonText.isValid() || !filePath->dialogTitle.isValid() ||
                        !filePath->fileFilter.isValid()) {
                        errors.push_back(QStringLiteral("file path binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* directoryPath =
                        std::get_if<SettingsDirectoryPathDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (directoryPath->binding) {
                    case SettingsDirectoryPathBinding::ScreenshotImageDirectory:
                        expectedKey = QStringLiteral("screenshot/image_save_directory");
                        break;
                    case SettingsDirectoryPathBinding::ScreenRecordingVideoDirectory:
                        expectedKey = QStringLiteral("screen_recording/video_save_directory");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::String ||
                        !directoryPath->buttonText.isValid() ||
                        !directoryPath->dialogTitle.isValid()) {
                        errors.push_back(
                            QStringLiteral("directory path binding is incompatible: %1")
                                .arg(itemDefinition.id));
                    }
                }
                if (const auto* text =
                        std::get_if<SettingsTextDefinition>(&itemDefinition.payload)) {
                    QString expectedKey;
                    switch (text->binding) {
                    case SettingsTextBinding::HttpProxy:
                        expectedKey = QStringLiteral("network/http_proxy");
                        break;
                    case SettingsTextBinding::ServerUrl:
                        expectedKey = QStringLiteral("api_configuration/server_url");
                        break;
                    case SettingsTextBinding::ScreenshotManualFilenameFormat:
                        expectedKey = QStringLiteral("screenshot/manual_save_filename_format");
                        break;
                    case SettingsTextBinding::ScreenshotAutoFilenameFormat:
                        expectedKey = QStringLiteral("screenshot/auto_save_filename_format");
                        break;
                    case SettingsTextBinding::ScreenRecordingVideoFilenameFormat:
                        expectedKey = QStringLiteral("screen_recording/video_filename_format");
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || schemaEntry == nullptr ||
                        schemaEntry->valueKind != storage::ConfigurationValueKind::String) {
                        errors.push_back(QStringLiteral("text binding is incompatible: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* action =
                        std::get_if<SettingsActionDefinition>(&itemDefinition.payload)) {
                    if (!itemDefinition.configurationKey.isEmpty() ||
                        !action->buttonText.isValid() || !action->iconFactory) {
                        errors.push_back(
                            QStringLiteral("action item is incomplete: %1").arg(itemDefinition.id));
                    }
                    if (action->confirmation.has_value() &&
                        (!action->confirmation->title.isValid() ||
                         !action->confirmation->message.isValid() ||
                         !action->confirmation->acceptText.isValid() ||
                         !action->confirmation->rejectText.isValid())) {
                        errors.push_back(QStringLiteral("action confirmation is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                    if (action->fileOpen.has_value() && (!action->fileOpen->dialogTitle.isValid() ||
                                                         !action->fileOpen->fileFilter.isValid())) {
                        errors.push_back(QStringLiteral("action file open is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                    if (action->successMessage.has_value() && !action->successMessage->isValid()) {
                        errors.push_back(QStringLiteral("action success message is incomplete: %1")
                                             .arg(itemDefinition.id));
                    }
                }
                if (const auto* custom =
                        std::get_if<SettingsCustomDefinition>(&itemDefinition.payload)) {
                    bool rendererSupported = false;
                    QString expectedKey;
                    storage::ConfigurationValueKind expectedKind =
                        storage::ConfigurationValueKind::Structured;
                    switch (custom->renderer) {
                    case SettingsCustomRenderer::SpecificApps:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("global_shortcuts/specific_apps");
                        break;
                    case SettingsCustomRenderer::CloudUploadConfigurations:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("cloud_upload/configuration");
                        break;
                    case SettingsCustomRenderer::TextTranslationConfigurations:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("api_configuration/text_translation");
                        break;
                    case SettingsCustomRenderer::CustomAiModels:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("api_configuration/custom_models");
                        break;
                    case SettingsCustomRenderer::PermissionScreenRecording:
                    case SettingsCustomRenderer::PermissionAccessibility:
                    case SettingsCustomRenderer::PermissionInputMonitoring:
                    case SettingsCustomRenderer::PermissionMicrophone:
                    case SettingsCustomRenderer::McpStatus:
                    case SettingsCustomRenderer::CloudSettingsSync:
                    case SettingsCustomRenderer::StorageStatus:
                        rendererSupported = true;
                        break;
                    case SettingsCustomRenderer::DrawingToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("screenshot_toolbar/layout");
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::FloatingToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("floating_toolbar/layout");
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::RadialMenuEditor:
                        rendererSupported = true;
                        expectedKey = storage::radialMenuLayoutKey();
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::ImageEditingToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("image_editing/action_tools_layout");
                        break;
                    case SettingsCustomRenderer::PinnedToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("pin_to_screen/action_tools_layout");
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::ScreenshotToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("screenshot_toolbar/action_tools_layout");
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::RecordingToolbarEditor:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("screen_recording/action_tools_layout");
                        expectedKind = storage::ConfigurationValueKind::Structured;
                        break;
                    case SettingsCustomRenderer::TrayMenuOptions:
                        rendererSupported = true;
                        expectedKey = QStringLiteral("tray/menu_options");
                        expectedKind = storage::ConfigurationValueKind::StringList;
                        break;
                    }
                    if (itemDefinition.configurationKey != expectedKey || !rendererSupported ||
                        (!expectedKey.isEmpty() &&
                         (schemaEntry == nullptr || schemaEntry->valueKind != expectedKind))) {
                        errors.push_back(
                            QStringLiteral("custom item is incomplete: %1").arg(itemDefinition.id));
                    }
                }
            }
        }
    }

    QSet<QString> navigatedPages;
    const auto validateNavigationPage = [&](const SettingsNavigationPageDefinition& navPage) {
        addUnique(&errors, &navigationIds, navPage.id, QStringLiteral("navigation id"));
        if (page(navPage.pageId) == nullptr) {
            errors.push_back(
                QStringLiteral("navigation references unknown page: %1").arg(navPage.pageId));
        } else if (navigatedPages.contains(navPage.pageId)) {
            errors.push_back(QStringLiteral("page appears more than once in navigation: %1")
                                 .arg(navPage.pageId));
        } else {
            navigatedPages.insert(navPage.pageId);
        }
        if (!navPage.iconFactory) {
            errors.push_back(
                QStringLiteral("navigation icon factory is missing: %1").arg(navPage.id));
        }
    };
    for (const SettingsNavigationNode& node : m_navigation) {
        if (const auto* navPage = std::get_if<SettingsNavigationPageDefinition>(&node)) {
            validateNavigationPage(*navPage);
        } else if (const auto* group = std::get_if<SettingsNavigationGroupDefinition>(&node)) {
            addUnique(&errors, &navigationIds, group->id, QStringLiteral("navigation id"));
            if (!group->title.isValid() || !group->iconFactory || group->pages.isEmpty()) {
                errors.push_back(
                    QStringLiteral("navigation group is incomplete: %1").arg(group->id));
            }
            for (const SettingsNavigationPageDefinition& groupedPage : group->pages) {
                validateNavigationPage(groupedPage);
            }
        }
    }
    for (const SettingsPageDefinition& pageDefinition : m_pages) {
        if (!navigatedPages.contains(pageDefinition.id)) {
            errors.push_back(
                QStringLiteral("page is absent from navigation: %1").arg(pageDefinition.id));
        }
    }

    const SettingsPageDefinition* defaultPage = page(m_defaultLocation.pageId);
    const SettingsSectionDefinition* defaultSection =
        section(m_defaultLocation.pageId, m_defaultLocation.sectionId);
    const bool defaultItemValid =
        m_defaultLocation.itemId.isEmpty() || item(m_defaultLocation) != nullptr;
    if (m_defaultLocation.isEmpty() || defaultPage == nullptr || defaultSection == nullptr ||
        !defaultItemValid) {
        errors.push_back(
            QStringLiteral("invalid default location: %1").arg(locationText(m_defaultLocation)));
    }
    return errors;
}

SettingsCatalog buildBuiltInSettingsCatalog() {
    auto pages = builtInPages();
    const bool storeManaged = app::distribution::isStoreManaged();
    const bool canExcludeWindows = platform::supportsWindowCaptureExclusion();
    if (storeManaged || !canExcludeWindows) {
        for (auto& page : pages) {
            for (auto& section : page.sections)
                section.items.removeIf([=](const SettingsItemDefinition& item) {
                    if (!canExcludeWindows) {
                        const auto* toggle = std::get_if<SettingsSwitchDefinition>(&item.payload);
                        if (toggle &&
                            (toggle->binding ==
                                 SettingsSwitchBinding::ScreenRecordingCaptureToolbar ||
                             toggle->binding ==
                                 SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot))
                            return true;
                    }
                    return storeManaged && (item.id == u"system.launch-as-administrator" ||
                                            item.id == u"system.restart-as-administrator" ||
                                            item.configurationKey == u"updates/mode");
                });
            // The recording API selector is Windows-only. Without the toolbar
            // switch the recording content section can have no fields left.
            page.sections.removeIf(
                [](const SettingsSectionDefinition& section) { return section.items.isEmpty(); });
        }
    }
    const QHash<QString, QVector<TranslatableText>> aliases{
        {QStringLiteral("screenshot.capture-cursor"),
         {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse pointer"))}},
        {QStringLiteral("system.auto-start-at-boot"),
         {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Autostart")),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Launch at login"))}},
        {QStringLiteral("screenshot-output.image-save-directory"),
         {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Save location")),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Screenshot folder"))}},
        {QStringLiteral("screen-recording-output.video-save-directory"),
         {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Save location")),
          settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "Recording folder"))}},
        {QStringLiteral("screen-recording.animated-image-frame-rate"),
         {settingsText(QT_TRANSLATE_NOOP("SettingsCatalog", "GIF frame rate"))}},
    };
    for (auto& page : pages) {
        for (auto& section : page.sections) {
            for (auto& item : section.items) {
                item.aliases += aliases.value(item.id);
            }
        }
    }
    return {std::move(pages),
            builtInNavigation(),
            {QString::fromLatin1(GLOBAL_SHORTCUTS_PAGE_ID), QStringLiteral("screenshot"),
             QStringLiteral("quick.screenshot")}};
}

QString generatedObjectName(const QString& prefix, const QString& stableId) {
    QString result = stableId.toLower();
    result.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("-"));
    result.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
    return QStringLiteral("%1-%2").arg(prefix, result);
}

} // namespace snow_shot::presentation::settings
