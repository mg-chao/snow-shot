#include "snow_shot/presentation/globalmousetypes.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/storage/exporttasks.h"

#include "antd_icons.h"

#include <QCoreApplication>
#include <QEvent>
#include <QHash>
#include <QSet>

#include <cstdlib>
#include <iostream>

namespace settings = snow_shot::presentation::settings;
namespace storage = snow_shot::storage;
namespace presentation = snow_shot::presentation;

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void flushEvents() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
}

settings::TranslatableText text(const char* source) {
    return {"SettingsRuntimeSessionTests", source};
}

enum class WriteMode {
    Immediate,
    Reject,
    MutateThenReject,
    Pending,
};

QString globalMouseFieldId(settings::SettingsGlobalMouseAction action) {
    switch (action) {
    case settings::SettingsGlobalMouseAction::Screenshot:
        return QStringLiteral("global-mouse.screenshot");
    case settings::SettingsGlobalMouseAction::ScreenshotCopy:
        return QStringLiteral("global-mouse.screenshot-copy");
    case settings::SettingsGlobalMouseAction::ScreenshotPinToScreen:
        return QStringLiteral("global-mouse.screenshot-fixed");
    case settings::SettingsGlobalMouseAction::ScreenshotOcr:
        return QStringLiteral("global-mouse.screenshot-ocr");
    case settings::SettingsGlobalMouseAction::ScreenshotOcrCopy:
        return QStringLiteral("global-mouse.screenshot-ocr-copy");
    case settings::SettingsGlobalMouseAction::ScreenshotTranslation:
        return QStringLiteral("global-mouse.screenshot-translation");
    case settings::SettingsGlobalMouseAction::ScreenshotSave:
        return QStringLiteral("global-mouse.screenshot-save");
    case settings::SettingsGlobalMouseAction::ScreenshotQuickSave:
        return QStringLiteral("global-mouse.screenshot-quick-save");
    case settings::SettingsGlobalMouseAction::RadialMenu:
        return QStringLiteral("global-mouse.radial-menu");
    case settings::SettingsGlobalMouseAction::ScreenRecording:
        return QStringLiteral("global-mouse.screen-recording");
    }
    return {};
}

class FakeSettingsBackend final : public settings::SettingsBackend {
  public:
    FakeSettingsBackend() {
        m_status.writeAvailable = true;
        m_status.effectiveMode = storage::StorageMode::ApplicationData;
        m_status.effectiveDirectory = QStringLiteral("C:/settings-runtime-tests");
        m_status.historyUsage.entryCount = 1;
        m_status.historyUsage.totalBytes = 128;
    }

    snow_shot::CustomAiModels m_customAiModels;
    snow_shot::CustomAiModels customAiModels() const override {
        return m_customAiModels;
    }
    bool applyCustomAiModels(const snow_shot::CustomAiModels& models) override {
        bool valid = false;
        snow_shot::customAiModelsFromJson(snow_shot::customAiModelsToJson(models), &valid);
        return valid && applyField(QStringLiteral("api.custom-models"), QVariant::fromValue(models),
                                   [this](const QVariant& next) {
                                       m_customAiModels = next.value<snow_shot::CustomAiModels>();
                                   });
    }

    QVariant selectValue(settings::SettingsSelectBinding binding) const override {
        if (binding == settings::SettingsSelectBinding::Theme) {
            return m_theme;
        }
        return {};
    }

    mutable int fontOptionRequests = 0;
    QVector<settings::SettingsRuntimeOption> microphoneOptions;

    QVector<settings::SettingsRuntimeOption>
    dynamicSelectOptions(settings::SettingsSelectBinding binding) const override {
        if (binding == settings::SettingsSelectBinding::ScreenRecordingMicrophoneDevice)
            return microphoneOptions;
        if (binding == settings::SettingsSelectBinding::AppFont) {
            ++fontOptionRequests;
            return {{QStringLiteral("Test Font"), QStringLiteral("Test Font")}};
        }
        if (binding == settings::SettingsSelectBinding::Language) {
            return {{QStringLiteral("en_US"), QStringLiteral("English")}};
        }
        return {};
    }

    bool applySelectValue(settings::SettingsSelectBinding binding, const QVariant& value) override {
        if (binding != settings::SettingsSelectBinding::Theme) {
            return false;
        }
        return applyField(QStringLiteral("theme"), value,
                          [this](const QVariant& next) { m_theme = next.toString(); });
    }

    bool switchValue(settings::SettingsSwitchBinding binding) const override {
        if (binding == settings::SettingsSwitchBinding::TranslationPageEnabled) {
            return m_translationPageEnabled;
        }
        if (binding == settings::SettingsSwitchBinding::HistoryKeepPermanently ||
            binding == settings::SettingsSwitchBinding::PinnedHistoryKeepPermanently) {
            return m_keepPermanently;
        }
        if (binding == settings::SettingsSwitchBinding::TrayEnabled) {
            return m_trayEnabled;
        }
        return false;
    }

    bool switchEnabled(settings::SettingsSwitchBinding) const override {
        return true;
    }

    bool applySwitchValue(settings::SettingsSwitchBinding binding, bool value) override {
        if (binding == settings::SettingsSwitchBinding::TranslationPageEnabled) {
            return applyField(
                QStringLiteral("extended-features.translation-page"), value,
                [this](const QVariant& next) { m_translationPageEnabled = next.toBool(); });
        }
        if (binding == settings::SettingsSwitchBinding::HistoryKeepPermanently ||
            binding == settings::SettingsSwitchBinding::PinnedHistoryKeepPermanently) {
            m_keepPermanently = value;
            emit synchronized();
            return true;
        }
        if (binding != settings::SettingsSwitchBinding::TrayEnabled) {
            return false;
        }
        return applyField(QStringLiteral("tray-enabled"), value,
                          [this](const QVariant& next) { m_trayEnabled = next.toBool(); });
    }

    QVariantList multiSelectValue(settings::SettingsMultiSelectBinding binding) const override {
        if (binding == settings::SettingsMultiSelectBinding::TrayMenuOptions) {
            return m_trayOptions;
        }
        if (binding ==
            settings::exportTaskBinding(snow_shot::storage::ExportTrigger::ScreenshotCopy)) {
            return m_exportTasks;
        }
        return {};
    }

    bool applyMultiSelectValue(settings::SettingsMultiSelectBinding binding,
                               const QVariantList& value) override {
        if (binding ==
            settings::exportTaskBinding(snow_shot::storage::ExportTrigger::ScreenshotCopy)) {
            return applyField(QStringLiteral("export_tasks.screenshot_copy"), value,
                              [this](const QVariant& next) { m_exportTasks = next.toList(); });
        }
        if (binding != settings::SettingsMultiSelectBinding::TrayMenuOptions) {
            return false;
        }
        return applyField(QStringLiteral("tray-options"), value,
                          [this](const QVariant& next) { m_trayOptions = next.toList(); });
    }

    int integerValue(settings::SettingsIntegerBinding binding) const override {
        if (binding == settings::SettingsIntegerBinding::ScreenshotDelaySeconds) {
            return m_delay;
        }
        return 0;
    }

    bool applyIntegerValue(settings::SettingsIntegerBinding binding, int value) override {
        if (binding != settings::SettingsIntegerBinding::ScreenshotDelaySeconds) {
            return false;
        }
        return applyField(QStringLiteral("delay"), value,
                          [this](const QVariant& next) { m_delay = next.toInt(); });
    }

    int sliderValue(settings::SettingsSliderBinding) const override {
        return 0;
    }
    bool applySliderValue(settings::SettingsSliderBinding, int) override {
        return false;
    }

    QColor colorValue(settings::SettingsColorBinding) const override {
        return {};
    }
    bool applyColorValue(settings::SettingsColorBinding, const QColor&) override {
        return false;
    }

    QVariant radioValue(settings::SettingsRadioBinding) const override {
        return {};
    }
    bool applyRadioValue(settings::SettingsRadioBinding, const QVariant&) override {
        return false;
    }

    QString filePathValue(settings::SettingsFilePathBinding binding) const override {
        switch (binding) {
        case settings::SettingsFilePathBinding::SkinPath:
            return m_skinPath;
        case settings::SettingsFilePathBinding::ToolbarSkinPath:
            return m_toolbarSkinPath;
        case settings::SettingsFilePathBinding::TrayMenuSkinPath:
            return m_traySkinPath;
        case settings::SettingsFilePathBinding::TrayCustomIcon:
            return m_trayIconPath;
        case settings::SettingsFilePathBinding::TrayDarkCustomIcon:
            return m_trayDarkIconPath;
        }
        return {};
    }
    bool applyFilePathValue(settings::SettingsFilePathBinding binding,
                            const QString& value) override {
        QString fieldId;
        switch (binding) {
        case settings::SettingsFilePathBinding::SkinPath:
            fieldId = QStringLiteral("interface.skin.path");
            break;
        case settings::SettingsFilePathBinding::ToolbarSkinPath:
            fieldId = QStringLiteral("interface.skin.toolbar-path");
            break;
        case settings::SettingsFilePathBinding::TrayMenuSkinPath:
            fieldId = QStringLiteral("interface.skin.tray-menu-path");
            break;
        case settings::SettingsFilePathBinding::TrayCustomIcon:
            fieldId = QStringLiteral("interface.tray.custom-icon");
            break;
        case settings::SettingsFilePathBinding::TrayDarkCustomIcon:
            fieldId = QStringLiteral("interface.tray.dark-custom-icon");
            break;
        }
        return applyField(fieldId, value, [this, binding](const QVariant& next) {
            switch (binding) {
            case settings::SettingsFilePathBinding::SkinPath:
                m_skinPath = next.toString();
                break;
            case settings::SettingsFilePathBinding::ToolbarSkinPath:
                m_toolbarSkinPath = next.toString();
                break;
            case settings::SettingsFilePathBinding::TrayMenuSkinPath:
                m_traySkinPath = next.toString();
                break;
            case settings::SettingsFilePathBinding::TrayCustomIcon:
                m_trayIconPath = next.toString();
                break;
            case settings::SettingsFilePathBinding::TrayDarkCustomIcon:
                m_trayDarkIconPath = next.toString();
                break;
            }
        });
    }
    QString filePathStatus(settings::SettingsFilePathBinding binding) const override {
        return binding == settings::SettingsFilePathBinding::SkinPath
                   ? skinStatus
                   : surfaceSkinStatuses.value(static_cast<int>(binding));
    }
    bool filePathStatusError(settings::SettingsFilePathBinding binding) const override {
        return binding == settings::SettingsFilePathBinding::SkinPath
                   ? skinStatusError
                   : surfaceSkinStatusErrors.contains(static_cast<int>(binding));
    }
    void reloadFilePathValue(settings::SettingsFilePathBinding binding) override {
        if (binding == settings::SettingsFilePathBinding::SkinPath)
            ++skinReloadCount;
        else if (binding != settings::SettingsFilePathBinding::TrayCustomIcon &&
                 binding != settings::SettingsFilePathBinding::TrayDarkCustomIcon)
            ++surfaceSkinReloadCounts[static_cast<int>(binding)];
    }

    QString skinStatus;
    bool skinStatusError = false;
    int skinReloadCount = 0;
    QHash<int, QString> surfaceSkinStatuses;
    QSet<int> surfaceSkinStatusErrors;
    QHash<int, int> surfaceSkinReloadCounts;

    QString directoryPathValue(settings::SettingsDirectoryPathBinding) const override {
        return {};
    }
    bool applyDirectoryPathValue(settings::SettingsDirectoryPathBinding, const QString&) override {
        return false;
    }

    QString textValue(settings::SettingsTextBinding) const override {
        return {};
    }
    bool applyTextValue(settings::SettingsTextBinding, const QString&) override {
        return false;
    }

    storage::ScreenshotToolbarLayout
    toolbarLayout(storage::ScreenshotToolbarLayoutKind kind) const override {
        if (kind == storage::ScreenshotToolbarLayoutKind::PinnedActionTools)
            return m_pinnedToolbar;
        if (kind == storage::ScreenshotToolbarLayoutKind::RecordingActionTools)
            return m_recordingToolbar;
        return kind == storage::ScreenshotToolbarLayoutKind::DrawingTools ? m_drawingToolbar
                                                                          : m_actionToolbar;
    }

    bool applyToolbarLayout(storage::ScreenshotToolbarLayoutKind kind,
                            const storage::ScreenshotToolbarLayout& layout) override {
        const QString fieldId = toolbarFieldId(kind);
        return applyField(fieldId, QVariant::fromValue(layout), [this, kind](const QVariant& next) {
            toolbarLayoutStorage(kind) = next.value<storage::ScreenshotToolbarLayout>();
        });
    }

    presentation::GlobalShortcutRegistrationState
    shortcutState(presentation::GlobalShortcutAction action) const override {
        presentation::GlobalShortcutRegistrationState result;
        result.action = action;
        return result;
    }

    presentation::GlobalShortcutValidationResult
    validateShortcut(presentation::GlobalShortcutAction,
                     const snow_shot::shortcuts::ShortcutBinding& shortcut) const override {
        return {shortcut.portableText, true, presentation::GlobalShortcutFailureReason::None,
                shortcut};
    }

    bool applyShortcuts(presentation::GlobalShortcutAction,
                        const snow_shot::shortcuts::ShortcutBindingList&) override {
        return false;
    }

    snow_shot::shortcuts::ShortcutBindingList localShortcuts(settings::SettingsLocalShortcutScope,
                                                             const QString&) const override {
        return {};
    }

    presentation::GlobalShortcutValidationResult
    validateLocalShortcut(settings::SettingsLocalShortcutScope, const QString&,
                          const snow_shot::shortcuts::ShortcutBinding& shortcut) const override {
        return {shortcut.portableText, true, presentation::GlobalShortcutFailureReason::None,
                shortcut};
    }

    bool applyLocalShortcuts(settings::SettingsLocalShortcutScope, const QString&,
                             const snow_shot::shortcuts::ShortcutBindingList&) override {
        return false;
    }

    settings::SettingsGlobalMouseCombination
    globalMouseCombination(settings::SettingsGlobalMouseAction action) const override {
        return m_globalMouseCombinations.value(static_cast<int>(action));
    }

    bool applyGlobalMouseCombination(
        settings::SettingsGlobalMouseAction action,
        const settings::SettingsGlobalMouseCombination& combination) override {
        return applyField(globalMouseFieldId(action), QVariant::fromValue(combination),
                          [this, action](const QVariant& next) {
                              m_globalMouseCombinations.insert(
                                  static_cast<int>(action),
                                  next.value<settings::SettingsGlobalMouseCombination>());
                          });
    }

    settings::SettingsActionState actionState(settings::SettingsActionBinding) const override {
        return {true, false};
    }

    bool triggerAction(settings::SettingsActionBinding binding, const QString& filePath = {},
                       bool = false) override {
        if (binding == settings::SettingsActionBinding::ImportConfiguration) {
            m_importConfigurationPaths.push_back(filePath);
            return m_importConfigurationAccepted;
        }
        return true;
    }

    storage::StorageStatus storageStatus() const override {
        return m_status;
    }

    void refreshStorageStatus() override {
        ++m_refreshCount;
    }

    int refreshCount() const {
        return m_refreshCount;
    }

    const QStringList& importConfigurationPaths() const {
        return m_importConfigurationPaths;
    }

    void setImportConfigurationAccepted(bool accepted) {
        m_importConfigurationAccepted = accepted;
    }

    void setAppUsage(const storage::AppStorageUsage& usage) {
        m_status.appUsage = usage;
        emit synchronized();
    }

    QString resetBlockedReason;

    settings::SettingsResetResult
    resetSectionWithResults(settings::SettingsSectionReset reset) override {
        if (!resetBlockedReason.isEmpty())
            return settings::SettingsResetResult::blocked(resetBlockedReason);
        if (!m_resetAccepted) {
            m_status.lastConfigurationError = QStringLiteral("reset rejected");
            emit synchronized();
            return false;
        }
        if (m_resetHistoryPending) {
            m_status.historyPolicyUpdating = true;
        }
        const auto& registry = settings::builtInSettingsRegistry();
        for (const int index : registry.fieldsForReset(reset)) {
            const auto& field = registry.fields().at(index);
            if (const auto* mouse = std::get_if<settings::SettingsGlobalMouseActionDefinition>(
                    &field.definition->payload))
                m_globalMouseCombinations.remove(static_cast<int>(mouse->action));
        }
        settings::SettingsResetResult result(true);
        result.fields = m_resetFieldResults;
        return result;
    }

    QString fieldError(const QString& fieldId) const override {
        return m_fieldErrors.value(fieldId);
    }

    bool fieldPending(const QString& fieldId) const override {
        const auto found = m_pending.constFind(fieldId);
        return (found != m_pending.cend() && !found->isEmpty()) ||
               (m_status.historyPolicyUpdating && fieldId == QStringLiteral("theme"));
    }

    void setMode(const QString& fieldId, WriteMode mode) {
        m_modes.insert(fieldId, mode);
    }

    void setResetAccepted(bool accepted) {
        m_resetAccepted = accepted;
    }

    void setResetFieldResult(const QString& fieldId, settings::SettingsFieldResetResult result) {
        m_resetFieldResults.insert(fieldId, std::move(result));
    }

    void setResetHistoryPending(bool pending) {
        m_resetHistoryPending = pending;
    }

    void completeHistoryReset() {
        m_status.historyPolicyUpdating = false;
        emit synchronized();
    }

    int applyCount(const QString& fieldId) const {
        return m_applyCounts.value(fieldId);
    }

    void setConfigurationError(const QString& error) {
        m_status.lastConfigurationError = error;
        emit synchronized();
    }

    void notify() {
        emit synchronized();
    }

    void setExternal(const QString& fieldId, const QVariant& value) {
        setFieldValue(fieldId, value);
        emit synchronized();
    }

    void complete(const QString& fieldId, int index = 0, bool accepted = true) {
        auto found = m_pending.find(fieldId);
        if (found == m_pending.end() || index < 0 || index >= found->size()) {
            return;
        }
        const QVariant value = found->takeAt(index);
        if (accepted) {
            setFieldValue(fieldId, value);
            m_fieldErrors.remove(fieldId);
        } else {
            m_fieldErrors.insert(fieldId, QStringLiteral("async rejection"));
        }
        if (found->isEmpty()) {
            m_pending.erase(found);
        }
        emit synchronized();
    }

    QString theme() const {
        return m_theme;
    }
    bool trayEnabled() const {
        return m_trayEnabled;
    }
    int delay() const {
        return m_delay;
    }

  private:
    template <typename Setter>
    bool applyField(const QString& fieldId, const QVariant& value, Setter setter) {
        ++m_applyCounts[fieldId];
        const WriteMode mode = m_modes.value(fieldId, WriteMode::Immediate);
        if (mode == WriteMode::Reject) {
            m_fieldErrors.insert(fieldId, QStringLiteral("rejected"));
            emit synchronized();
            return false;
        }
        if (mode == WriteMode::MutateThenReject) {
            setter(value);
            m_fieldErrors.insert(fieldId, QStringLiteral("persistence failed"));
            emit synchronized();
            return false;
        }
        if (mode == WriteMode::Pending) {
            m_pending[fieldId].push_back(value);
            return true;
        }
        setter(value);
        m_fieldErrors.remove(fieldId);
        emit synchronized();
        return true;
    }

    void setFieldValue(const QString& fieldId, const QVariant& value) {
        if (fieldId == QStringLiteral("theme")) {
            m_theme = value.toString();
        } else if (fieldId == QStringLiteral("tray-enabled")) {
            m_trayEnabled = value.toBool();
        } else if (fieldId == QStringLiteral("delay")) {
            m_delay = value.toInt();
        } else if (fieldId == QStringLiteral("tray-options")) {
            m_trayOptions = value.toList();
        } else if (fieldId == QStringLiteral("export_tasks.screenshot_copy")) {
            m_exportTasks = value.toList();
        } else if (fieldId == QStringLiteral("toolbar")) {
            m_drawingToolbar = value.value<storage::ScreenshotToolbarLayout>();
        } else if (fieldId == QStringLiteral("pinned-toolbar")) {
            m_pinnedToolbar = value.value<storage::ScreenshotToolbarLayout>();
        } else if (fieldId == QStringLiteral("action-toolbar")) {
            m_actionToolbar = value.value<storage::ScreenshotToolbarLayout>();
        } else if (fieldId == QStringLiteral("recording-toolbar")) {
            m_recordingToolbar = value.value<storage::ScreenshotToolbarLayout>();
        } else if (fieldId.startsWith(QStringLiteral("global-mouse."))) {
            for (const auto action : {
                     settings::SettingsGlobalMouseAction::Screenshot,
                     settings::SettingsGlobalMouseAction::ScreenshotCopy,
                     settings::SettingsGlobalMouseAction::ScreenshotPinToScreen,
                     settings::SettingsGlobalMouseAction::ScreenshotOcr,
                     settings::SettingsGlobalMouseAction::ScreenshotTranslation,
                     settings::SettingsGlobalMouseAction::ScreenshotQuickSave,
                     settings::SettingsGlobalMouseAction::ScreenshotSave,
                 }) {
                if (globalMouseFieldId(action) == fieldId) {
                    m_globalMouseCombinations.insert(
                        static_cast<int>(action),
                        value.value<settings::SettingsGlobalMouseCombination>());
                    break;
                }
            }
        }
    }

    static QString toolbarFieldId(storage::ScreenshotToolbarLayoutKind kind) {
        if (kind == storage::ScreenshotToolbarLayoutKind::PinnedActionTools)
            return QStringLiteral("pinned-toolbar");
        if (kind == storage::ScreenshotToolbarLayoutKind::RecordingActionTools)
            return QStringLiteral("recording-toolbar");
        return kind == storage::ScreenshotToolbarLayoutKind::DrawingTools
                   ? QStringLiteral("toolbar")
                   : QStringLiteral("action-toolbar");
    }

    storage::ScreenshotToolbarLayout&
    toolbarLayoutStorage(storage::ScreenshotToolbarLayoutKind kind) {
        if (kind == storage::ScreenshotToolbarLayoutKind::PinnedActionTools)
            return m_pinnedToolbar;
        if (kind == storage::ScreenshotToolbarLayoutKind::RecordingActionTools)
            return m_recordingToolbar;
        return kind == storage::ScreenshotToolbarLayoutKind::DrawingTools ? m_drawingToolbar
                                                                          : m_actionToolbar;
    }

    QString m_theme = QStringLiteral("system");
    QString m_skinPath;
    QString m_toolbarSkinPath;
    QString m_traySkinPath;
    QString m_trayIconPath;
    QString m_trayDarkIconPath;
    bool m_trayEnabled = true;
    bool m_keepPermanently = false;
    bool m_translationPageEnabled = false;
    int m_delay = 3;
    QVariantList m_trayOptions{QStringLiteral("quick.screenshot")};
    QVariantList m_exportTasks;
    storage::ScreenshotToolbarLayout m_drawingToolbar{{{QStringLiteral("select")}},
                                                      {QStringLiteral("eraser")}};
    storage::ScreenshotToolbarLayout m_pinnedToolbar;
    storage::ScreenshotToolbarLayout m_recordingToolbar{
        {{QStringLiteral("start-stop")}, {QStringLiteral("copy")}}, {QStringLiteral("duration")}};
    storage::ScreenshotToolbarLayout m_actionToolbar{
        {{QStringLiteral("table-recognition")}, {QStringLiteral("save-as-file")}},
        {QStringLiteral("barcode-recognition")}};
    QHash<int, settings::SettingsGlobalMouseCombination> m_globalMouseCombinations;
    storage::StorageStatus m_status;
    QHash<QString, WriteMode> m_modes;
    QHash<QString, int> m_applyCounts;
    QHash<QString, QString> m_fieldErrors;
    QHash<QString, QVector<QVariant>> m_pending;
    bool m_resetAccepted = true;
    QHash<QString, settings::SettingsFieldResetResult> m_resetFieldResults;
    bool m_resetHistoryPending = false;
    int m_refreshCount = 0;
    QStringList m_importConfigurationPaths;
    bool m_importConfigurationAccepted = true;
};

settings::SettingsRegistry
testRegistry(settings::SettingsSectionReset reset = settings::SettingsSectionReset::None) {
    settings::SettingsSelectDefinition theme;
    theme.binding = settings::SettingsSelectBinding::Theme;
    theme.options = {{QStringLiteral("system"), text("Follow system")},
                     {QStringLiteral("light"), text("Light")},
                     {QStringLiteral("dark"), text("Dark")}};

    settings::SettingsSwitchDefinition trayEnabled;
    trayEnabled.binding = settings::SettingsSwitchBinding::TrayEnabled;

    settings::SettingsIntegerDefinition delay;
    delay.binding = settings::SettingsIntegerBinding::ScreenshotDelaySeconds;
    delay.suffix = text("s");

    settings::SettingsCustomDefinition trayOptions;
    trayOptions.renderer = settings::SettingsCustomRenderer::TrayMenuOptions;

    settings::SettingsCustomDefinition toolbar;
    toolbar.renderer = settings::SettingsCustomRenderer::DrawingToolbarEditor;

    settings::SettingsCustomDefinition actionToolbar;
    actionToolbar.renderer = settings::SettingsCustomRenderer::ScreenshotToolbarEditor;

    settings::SettingsCustomDefinition storageStatus;
    storageStatus.renderer = settings::SettingsCustomRenderer::StorageStatus;

    settings::SettingsSectionDefinition section{
        QStringLiteral("general"),
        text("General"),
        text("General settings"),
        reset,
        {{QStringLiteral("theme"),
          text("Theme"),
          text("Theme"),
          {},
          QStringLiteral("interface/theme_mode"),
          theme},
         {QStringLiteral("tray-enabled"),
          text("Tray enabled"),
          text("Tray enabled"),
          {},
          QStringLiteral("tray/enabled"),
          trayEnabled},
         {QStringLiteral("delay"),
          text("Delay"),
          text("Delay"),
          {},
          QStringLiteral("screenshot/delay_seconds"),
          delay},
         {QStringLiteral("tray-options"),
          text("Tray options"),
          text("Tray options"),
          {},
          QStringLiteral("tray/menu_options"),
          trayOptions},
         {QStringLiteral("toolbar"),
          text("Toolbar"),
          text("Toolbar"),
          {},
          QStringLiteral("screenshot_toolbar/layout"),
          toolbar},
         {QStringLiteral("pinned-toolbar"),
          text("Pinned toolbar"),
          text("Pinned toolbar"),
          {},
          QStringLiteral("pin_to_screen/action_tools_layout"),
          settings::SettingsCustomDefinition{
              settings::SettingsCustomRenderer::PinnedToolbarEditor}},
         {QStringLiteral("action-toolbar"),
          text("Action toolbar"),
          text("Action toolbar"),
          {},
          QStringLiteral("screenshot_toolbar/action_tools_layout"),
          actionToolbar},
         {QStringLiteral("recording-toolbar"),
          text("Recording toolbar"),
          text("Recording toolbar"),
          {},
          QStringLiteral("screen_recording/action_tools_layout"),
          settings::SettingsCustomDefinition{
              settings::SettingsCustomRenderer::RecordingToolbarEditor}},
         {QStringLiteral("storage-status"),
          text("Storage status"),
          text("Storage status"),
          {},
          {},
          storageStatus}}};

    settings::SettingsPageDefinition page{QStringLiteral("test-page"),
                                          QStringLiteral("/test"),
                                          text("Test"),
                                          text("Test settings"),
                                          {section}};
    settings::SettingsNavigationPageDefinition navigation{
        QStringLiteral("nav.test"), page.id,
        []() { return adqt::icons::antd::outlined::Appstore(); }};
    settings::SettingsCatalog catalog({page}, {navigation}, {page.id, section.id, {}});
    return settings::SettingsRegistry::fromCatalog(catalog, QStringLiteral("test-provider"));
}

settings::SettingsRegistry registryWithoutStandaloneDelay() {
    settings::SettingsSelectDefinition theme;
    theme.binding = settings::SettingsSelectBinding::Theme;
    settings::SettingsSectionDefinition section{QStringLiteral("general"),
                                                text("General"),
                                                text("General settings"),
                                                settings::SettingsSectionReset::None,
                                                {{QStringLiteral("theme"),
                                                  text("Theme"),
                                                  text("Theme"),
                                                  {},
                                                  QStringLiteral("interface/theme_mode"),
                                                  theme}}};
    settings::SettingsPageDefinition page{QStringLiteral("test-page"),
                                          QStringLiteral("/test"),
                                          text("Test"),
                                          text("Test settings"),
                                          {section}};
    settings::SettingsNavigationPageDefinition navigation{
        QStringLiteral("nav.test"), page.id,
        []() { return adqt::icons::antd::outlined::Appstore(); }};
    return settings::SettingsRegistry::fromCatalog(
        settings::SettingsCatalog({page}, {navigation}, {page.id, section.id, {}}),
        QStringLiteral("test-provider"));
}

void fontOptionsLoadOnlyWhenRequested() {
    const auto registry = settings::buildBuiltInSettingsRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    session.refreshAll();
    require(backend.fontOptionRequests == 0 &&
                session.dynamicSelectOptions(settings::SettingsSelectBinding::AppFont).isEmpty(),
            "session construction and refresh must not enumerate fonts");
    session.requestFontOptions();
    require(backend.fontOptionRequests == 1 &&
                session.dynamicSelectOptions(settings::SettingsSelectBinding::AppFont).size() == 1,
            "explicit font request loads options");
    session.requestFontOptions();
    session.refreshAll();
    require(backend.fontOptionRequests == 1,
            "font options are reused across requests and refreshes");
}

void microphoneOptionsRefreshOnlyTheirOwnField() {
    const auto registry = settings::buildBuiltInSettingsRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    session.refreshAll();
    const auto binding = settings::SettingsSelectBinding::ScreenRecordingMicrophoneDevice;
    const QString fieldId = QStringLiteral("screen-recording.microphone-device");
    int notifications = 0;
    QObject::connect(&session, &settings::SettingsRuntimeSession::optionsChanged,
                     [&](const QString& id, const settings::SettingsOptions& snapshot) {
                         ++notifications;
                         require(id == fieldId && snapshot.values.size() == 2 &&
                                     snapshot.values.first().value == QStringLiteral("") &&
                                     snapshot.values.last().value == QStringLiteral(" usb "),
                                 "the targeted refresh includes the default and exact native ID");
                     });
    backend.microphoneOptions = {{QStringLiteral(" usb "), QStringLiteral("USB microphone")}};
    emit backend.selectOptionsChanged(binding);
    emit backend.selectOptionsChanged(binding);
    require(notifications == 1 && backend.fontOptionRequests == 0,
            "identical device lists cause no redundant notifications or font enumeration");
    const auto defaultLabel = session.options(fieldId).values.first().label;
    backend.microphoneOptions = {{QStringLiteral("a"), QStringLiteral("USB")},
                                 {QStringLiteral("b"), QStringLiteral("USB")},
                                 {QStringLiteral("c"), QStringLiteral("USB (1)")},
                                 {QStringLiteral("d"), defaultLabel}};
    const auto choices = session.options(fieldId).values;
    require(
        choices.at(0).label == defaultLabel && choices.at(1).label == QStringLiteral("USB (2)") &&
            choices.at(2).label == QStringLiteral("USB (3)") &&
            choices.at(3).label == QStringLiteral("USB (1)") && choices.at(4).label != defaultLabel,
        "device labels remain unique alongside numbered and translated default names");
}

void exportTasksUseMultiSelectRuntimeState() {
    const auto registry = settings::buildBuiltInSettingsRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    const QString fieldId = QStringLiteral("export_tasks.screenshot_copy");
    constexpr auto binding =
        settings::exportTaskBinding(snow_shot::storage::ExportTrigger::ScreenshotCopy);
    QStringList expectedIds;
    for (const auto& option : storage::exportTaskOptions(storage::ExportTrigger::ScreenshotCopy))
        expectedIds.append(option.id.toString());
    QStringList actualIds;
    for (const auto& option : session.options(fieldId).values)
        actualIds.append(option.value.toString());
    require(session.multiSelectValue(binding).isEmpty() &&
                session.state(fieldId).acceptedValue.toList().isEmpty() && !expectedIds.isEmpty() &&
                actualIds == expectedIds,
            "automatic image saving must start empty with all execution options available");

    for (const auto& option : session.options(fieldId).values) {
        const QVariantList selection{option.value};
        require(session.applyMultiSelectValue(binding, selection) &&
                    session.multiSelectValue(binding) == selection &&
                    backend.multiSelectValue(binding) == selection && !session.state(fieldId).dirty,
                "each automatic image saving action must be independently selectable");
    }
    const QVariantList mixed{QStringLiteral("auto_save"), QStringLiteral("upload_to_cloud"),
                             QStringLiteral("pin_to_screen")};
    require(session.applyMultiSelectValue(binding, mixed) &&
                session.state(fieldId).acceptedValue.toList() == mixed,
            "multiple execution scenarios must share one persisted multi-select value");

    backend.setMode(fieldId, WriteMode::Pending);
    const QVariantList pending{QStringLiteral("auto_save")};
    require(session.applyMultiSelectValue(binding, pending) &&
                session.multiSelectValue(binding) == pending &&
                session.state(fieldId).acceptedValue.toList() == mixed &&
                session.state(fieldId).busy,
            "pending selection must expose its draft without replacing the accepted actions");
    backend.complete(fieldId);
    flushEvents();
    require(session.state(fieldId).acceptedValue.toList() == pending &&
                !session.state(fieldId).dirty,
            "multi-select completion must accept the saved actions");

    backend.setMode(fieldId, WriteMode::Immediate);
    require(session.applyMultiSelectValue(binding, {}) &&
                session.multiSelectValue(binding).isEmpty() &&
                backend.multiSelectValue(binding).isEmpty() && !session.hasDirtyFields(),
            "clearing all execution scenarios must persist the disabled selection");
}

void notificationBurstsAreCoalesced() {
    const auto registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    int refreshes = 0;
    QObject::connect(&session, &settings::SettingsRuntimeSession::refreshed, &session,
                     [&] { ++refreshes; });
    for (int i = 0; i < 25; ++i) {
        backend.notify();
    }
    require(refreshes == 0, "backend notifications must not refresh reentrantly");
    flushEvents();
    require(refreshes == 1, "a notification burst should perform one complete refresh");
    backend.notify();
    flushEvents();
    require(refreshes == 2, "later changes must schedule another refresh");
    bool notifiedDuringRefresh = false;
    QObject::connect(&session, &settings::SettingsRuntimeSession::refreshed, &session, [&] {
        if (!notifiedDuringRefresh) {
            notifiedDuringRefresh = true;
            backend.notify();
        }
    });
    backend.notify();
    flushEvents();
    flushEvents();
    require(refreshes == 4, "a notification during refresh must not be lost");
}

void initialStateAndNoOp() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);

    const settings::SettingsFieldState initial = session.state(QStringLiteral("theme"));
    require(initial.acceptedValue == QStringLiteral("system") &&
                initial.draftValue == QStringLiteral("system") && !initial.dirty && !initial.busy &&
                initial.phase == settings::SettingsWritePhase::Clean && initial.revision == 0,
            "initial runtime state must be clean and revision zero");
    const quint64 revision = initial.revision;
    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("system")),
            "a no-op draft must be accepted");
    require(backend.applyCount(QStringLiteral("theme")) == 0 &&
                session.state(QStringLiteral("theme")).revision == revision,
            "a no-op draft must not write or increment its revision");
    require(!session.submitDraft(QStringLiteral("missing"), QStringLiteral("value")),
            "unknown fields must be rejected");
    require(!session.submitDraft(QStringLiteral("storage-status"), QStringLiteral("value")),
            "read-only fields must be rejected");
    const settings::SettingsFieldState unknown = session.state(QStringLiteral("missing"));
    require(!unknown.enabled && !unknown.visible && unknown.acceptedValue.isNull() &&
                unknown.draftValue.isNull(),
            "unknown fields must be disabled and invisible");
}

void storageUsagePropagation() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);

    session.refreshStorageStatus();
    require(backend.refreshCount() == 1,
            "a storage status refresh must be forwarded to the backend");

    session.refreshStorageStatusIfStale();
    require(backend.refreshCount() == 2,
            "a staleness-aware refresh must fall back to the backend refresh by default");

    int statusChanges = 0;
    storage::StorageStatus latest;
    QObject::connect(&session, &settings::SettingsRuntimeSession::storageStateChanged, &session,
                     [&statusChanges, &latest](const storage::StorageStatus& status) {
                         ++statusChanges;
                         latest = status;
                     });

    storage::AppStorageUsage usage;
    usage.thumbnailCacheBytes = 2048;
    usage.recordingTempBytes = 4096;
    backend.setAppUsage(usage);
    flushEvents();
    require(statusChanges >= 1, "an app usage change must emit storageStateChanged");
    require(latest.appUsage.thumbnailCacheBytes == 2048 &&
                latest.appUsage.recordingTempBytes == 4096 && latest.appUsage.totalBytes() == 6144,
            "the emitted status must carry the updated app usage");

    backend.notify();
    flushEvents();
    require(statusChanges == 1, "an unchanged app usage must not re-emit storageStateChanged");
}

void synchronousWriteAndFieldSignals() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    QHash<QString, int> signalCounts;
    QObject::connect(&session, &settings::SettingsRuntimeSession::fieldChanged, &session,
                     [&signalCounts](const QString& fieldId, const settings::SettingsFieldState&) {
                         ++signalCounts[fieldId];
                     });

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "synchronous write must be accepted");
    const settings::SettingsFieldState state = session.state(QStringLiteral("theme"));
    require(state.acceptedValue == QStringLiteral("dark") &&
                state.draftValue == QStringLiteral("dark") && !state.dirty && !state.busy &&
                state.phase == settings::SettingsWritePhase::Clean &&
                signalCounts.value("theme") > 0,
            "synchronous write must settle the field and emit its field signal");
    require(signalCounts.value(QStringLiteral("tray-enabled")) == 0 &&
                signalCounts.value(QStringLiteral("delay")) == 0,
            "a field write must not refresh unrelated field subscribers");
    require(session.selectValue(settings::SettingsSelectBinding::Theme) == QStringLiteral("dark"),
            "compatibility reads must expose the accepted draft");
}

void rejectedWriteRetainsDraftAndCanRetry() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::Reject);
    settings::SettingsRuntimeSession session(registry, backend);

    require(!session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "a rejected backend write must report failure");
    settings::SettingsFieldState rejected = session.state(QStringLiteral("theme"));
    require(rejected.acceptedValue == QStringLiteral("system") &&
                rejected.draftValue == QStringLiteral("dark") && rejected.dirty && !rejected.busy &&
                rejected.phase == settings::SettingsWritePhase::Rejected &&
                rejected.error == QStringLiteral("rejected"),
            "rejected writes must retain the attempted draft and error");

    backend.setMode(QStringLiteral("theme"), WriteMode::Immediate);
    require(session.retry(QStringLiteral("theme")), "a rejected draft must be retryable");
    const settings::SettingsFieldState retried = session.state(QStringLiteral("theme"));
    require(retried.acceptedValue == QStringLiteral("dark") && !retried.dirty &&
                retried.phase == settings::SettingsWritePhase::Clean && retried.error.isEmpty() &&
                backend.applyCount(QStringLiteral("theme")) == 2,
            "a successful retry must commit and clear the rejected state");
}

void mutatedRejectedWriteDoesNotSelfHeal() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::MutateThenReject);
    settings::SettingsRuntimeSession session(registry, backend);

    require(!session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "a write that mutates the backend before failing must report failure");
    const settings::SettingsFieldState failed = session.state(QStringLiteral("theme"));
    require(failed.acceptedValue == QStringLiteral("system") &&
                failed.draftValue == QStringLiteral("dark") && failed.dirty && !failed.busy &&
                failed.phase == settings::SettingsWritePhase::Rejected &&
                failed.error == QStringLiteral("persistence failed"),
            "a mutated rejected write must retain its retryable error and draft");

    backend.setMode(QStringLiteral("theme"), WriteMode::Immediate);
    backend.notify();
    flushEvents();
    const settings::SettingsFieldState afterNotification = session.state(QStringLiteral("theme"));
    require(afterNotification.phase == settings::SettingsWritePhase::Rejected &&
                afterNotification.dirty && afterNotification.draftValue == QStringLiteral("dark"),
            "a synchronization matching a rejected target must not self-heal the failure");

    require(session.retry(QStringLiteral("theme")),
            "a mutated rejected write must remain retryable");
    const settings::SettingsFieldState retried = session.state(QStringLiteral("theme"));
    require(retried.phase == settings::SettingsWritePhase::Clean && !retried.dirty &&
                retried.acceptedValue == QStringLiteral("dark") &&
                backend.applyCount(QStringLiteral("theme")) == 2,
            "a successful retry must settle a previously mutated rejected write");
}

void pendingWriteDiscardAndCompletionShield() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("tray-enabled"), WriteMode::Pending);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("tray-enabled"), false),
            "pending write must be accepted for asynchronous processing");
    const settings::SettingsFieldState pending = session.state(QStringLiteral("tray-enabled"));
    require(pending.acceptedValue == true && pending.draftValue == false && pending.dirty &&
                pending.busy && pending.phase == settings::SettingsWritePhase::Pending &&
                session.hasPendingWrites(),
            "pending writes must expose baseline, draft, and busy state");

    const quint64 pendingRevision = pending.revision;
    require(session.discard(QStringLiteral("tray-enabled")), "pending drafts must be discardable");
    const settings::SettingsFieldState discarded = session.state(QStringLiteral("tray-enabled"));
    require(discarded.acceptedValue == true && discarded.draftValue == true && !discarded.dirty &&
                !discarded.busy && discarded.revision > pendingRevision,
            "discard must restore the accepted baseline and advance the revision");

    backend.complete(QStringLiteral("tray-enabled"));
    flushEvents();
    const settings::SettingsFieldState afterCompletion =
        session.state(QStringLiteral("tray-enabled"));
    require(afterCompletion.acceptedValue == true && afterCompletion.draftValue == true &&
                !afterCompletion.dirty && !afterCompletion.busy,
            "a late completion must not resurrect a discarded draft");

    backend.notify();
    backend.notify();
    flushEvents();
    require(session.state(QStringLiteral("tray-enabled")) == afterCompletion,
            "repeated notifications for a discarded completion must be no-ops");

    backend.setExternal(QStringLiteral("tray-enabled"), true);
    flushEvents();
    backend.setExternal(QStringLiteral("tray-enabled"), false);
    flushEvents();
    require(session.state(QStringLiteral("tray-enabled")).acceptedValue == false,
            "a later external transition back to a discarded target must be observable");
}

void newerRevisionWinsOverStaleCompletion() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "first asynchronous write must be accepted");
    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("light")),
            "a newer draft must supersede the first asynchronous write");
    require(backend.applyCount(QStringLiteral("theme")) == 2 &&
                session.state(QStringLiteral("theme")).draftValue == QStringLiteral("light"),
            "superseding a pending write must retain the newest draft");

    backend.complete(QStringLiteral("theme"), 0);
    flushEvents();
    settings::SettingsFieldState afterStale = session.state(QStringLiteral("theme"));
    require(afterStale.draftValue == QStringLiteral("light") && afterStale.dirty &&
                afterStale.busy && afterStale.phase == settings::SettingsWritePhase::Pending,
            "a stale completion must not settle a newer revision");

    backend.notify();
    backend.notify();
    flushEvents();
    require(session.state(QStringLiteral("theme")) == afterStale,
            "repeated stale-completion notifications must not alter the newer revision");

    backend.complete(QStringLiteral("theme"), 0);
    flushEvents();
    const settings::SettingsFieldState settled = session.state(QStringLiteral("theme"));
    require(settled.acceptedValue == QStringLiteral("light") &&
                settled.draftValue == QStringLiteral("light") && !settled.dirty && !settled.busy &&
                settled.phase == settings::SettingsWritePhase::Clean,
            "the newest completion must settle the current revision");
}

void conflictAndScopedErrorSnapshots() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setConfigurationError(QStringLiteral("previous operation failed"));
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "a stale global error must not reject a new write");
    require(session.state(QStringLiteral("theme")).phase == settings::SettingsWritePhase::Clean,
            "a stale global error must not turn a successful write into a failure");

    backend.setMode(QStringLiteral("delay"), WriteMode::Pending);
    require(session.submitDraft(QStringLiteral("delay"), 7),
            "the delayed field must enter pending state");
    backend.setConfigurationError(QStringLiteral("new configuration failure"));
    flushEvents();
    const settings::SettingsFieldState failed = session.state(QStringLiteral("delay"));
    require(failed.dirty && !failed.busy && failed.phase == settings::SettingsWritePhase::Failed &&
                failed.error == QStringLiteral("new configuration failure") &&
                failed.draftValue == 7,
            "a new scoped backend error must fail only the affected pending write and retain its "
            "draft");

    require(session.discard(QStringLiteral("delay")),
            "a failed asynchronous write must be discardable");
    require(session.state(QStringLiteral("delay")).draftValue == 3 &&
                !session.state(QStringLiteral("delay")).dirty,
            "discard after failure must restore the accepted baseline");
    backend.complete(QStringLiteral("delay"));
    flushEvents();
    require(session.state(QStringLiteral("delay")).acceptedValue == 3,
            "a completion that arrives after a failed draft was discarded must stay quarantined");
}

void asynchronousFailureCanRetryAndExternalUpdatesConflict() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "the asynchronous write must start");
    backend.complete(QStringLiteral("theme"), 0, false);
    flushEvents();
    settings::SettingsFieldState failed = session.state(QStringLiteral("theme"));
    require(failed.phase == settings::SettingsWritePhase::Failed && failed.dirty && !failed.busy &&
                failed.draftValue == QStringLiteral("dark") &&
                failed.error == QStringLiteral("async rejection"),
            "an asynchronous rejection must retain a retryable draft");

    require(session.retry(QStringLiteral("theme")),
            "an asynchronously failed write must be retryable");
    backend.complete(QStringLiteral("theme"));
    flushEvents();
    require(session.state(QStringLiteral("theme")).phase == settings::SettingsWritePhase::Clean &&
                session.state(QStringLiteral("theme")).acceptedValue == QStringLiteral("dark"),
            "a successful asynchronous retry must settle cleanly");

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("light")),
            "a second pending write must start");
    backend.setExternal(QStringLiteral("theme"), QStringLiteral("system"));
    flushEvents();
    settings::SettingsFieldState conflicted = session.state(QStringLiteral("theme"));
    require(conflicted.busy && conflicted.dirty && conflicted.conflicted &&
                conflicted.acceptedValue == QStringLiteral("system") &&
                conflicted.draftValue == QStringLiteral("light"),
            "an external update during a pending write must expose a conflict without losing the "
            "draft");
    backend.complete(QStringLiteral("theme"));
    flushEvents();
    require(!session.state(QStringLiteral("theme")).conflicted &&
                session.state(QStringLiteral("theme")).acceptedValue == QStringLiteral("light"),
            "the requested completion must resolve its temporary external conflict");
}

void submittingAcceptedBaselineSupersedesPendingWrite() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "the first write must be pending");
    const quint64 pendingRevision = session.state(QStringLiteral("theme")).revision;
    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("system")),
            "submitting the accepted baseline must cancel the local pending draft");
    const settings::SettingsFieldState restored = session.state(QStringLiteral("theme"));
    require(
        !restored.dirty && !restored.busy &&
            restored.phase == settings::SettingsWritePhase::Clean &&
            restored.revision > pendingRevision && backend.applyCount(QStringLiteral("theme")) == 1,
        "restoring the accepted baseline must advance the revision without another backend write");

    backend.complete(QStringLiteral("theme"));
    flushEvents();
    backend.notify();
    flushEvents();
    require(session.state(QStringLiteral("theme")).acceptedValue == QStringLiteral("system"),
            "the superseded completion must not overwrite the restored baseline");
}

void deterministicDirtyOrderAndCustomValues() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);

    backend.setMode(QStringLiteral("delay"), WriteMode::Pending);
    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    require(session.submitDraft(QStringLiteral("delay"), 8), "integer draft must be accepted");
    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "select draft must be accepted");
    require(session.dirtyFieldIds() ==
                QStringList{QStringLiteral("theme"), QStringLiteral("delay")},
            "dirty fields must follow catalog order even when submitted in reverse order");
    backend.complete(QStringLiteral("theme"));
    backend.complete(QStringLiteral("delay"));
    flushEvents();
    require(session.dirtyFieldIds().isEmpty(), "completed writes must leave no dirty fields");

    backend.setMode(QStringLiteral("tray-options"), WriteMode::Pending);
    const QVariantList options{QStringLiteral("quick.screenshot"), QStringLiteral("tray.exit")};
    require(session.applyMultiSelectValue(settings::SettingsMultiSelectBinding::TrayMenuOptions,
                                          options),
            "custom tray values must use the indexed custom descriptor");
    require(session.multiSelectValue(settings::SettingsMultiSelectBinding::TrayMenuOptions) ==
                options,
            "custom tray compatibility reads must expose the draft");
    require(session.dirtyFieldIds() == QStringList{QStringLiteral("tray-options")},
            "dirty fields must be reported in catalog order");
    backend.complete(QStringLiteral("tray-options"));
    flushEvents();
    require(!session.hasDirtyFields(), "custom tray completion must clear its dirty state");

    storage::ScreenshotToolbarLayout layout;
    layout.positions = {{QStringLiteral("brush")}};
    layout.hidden = {QStringLiteral("text")};
    require(session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools, layout),
            "custom toolbar values must be writable");
    require(session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) == layout,
            "custom toolbar compatibility reads must expose the accepted value");

    storage::ScreenshotToolbarLayout actionLayout;
    actionLayout.positions = {{QStringLiteral("save-as-file")}, {QStringLiteral("record-screen")}};
    actionLayout.hidden = {QStringLiteral("barcode-recognition")};
    require(session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools,
                                       actionLayout) &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    actionLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) == layout,
            "drawing and screenshot toolbar compatibility bindings must be independent");
    const storage::ScreenshotToolbarLayout pinnedLayout{
        {{QStringLiteral("text-translation"), QStringLiteral("table-recognition")}},
        {QStringLiteral("barcode-recognition")}};
    require(session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::PinnedActionTools,
                                       pinnedLayout) &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::PinnedActionTools) ==
                    pinnedLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    actionLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) ==
                    layout &&
                session.state(QStringLiteral("pinned-toolbar")).phase ==
                    settings::SettingsWritePhase::Clean,
            "pinned toolbar values must use their own runtime descriptor and accepted state");
}

void toolbarLayoutsMaintainIndependentWriteState() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);

    const storage::ScreenshotToolbarLayout drawingLayout{
        {{QStringLiteral("text")}, {QStringLiteral("shape")}},
        {QStringLiteral("eraser")},
    };
    const storage::ScreenshotToolbarLayout actionLayout{
        {{QStringLiteral("save-as-file"), QStringLiteral("record-screen")}},
        {QStringLiteral("barcode-recognition")},
    };

    backend.setMode(QStringLiteral("toolbar"), WriteMode::Pending);
    require(session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools,
                                       drawingLayout),
            "drawing toolbar draft must enter pending state");
    require(
        session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools, actionLayout),
        "action toolbar write must remain available while drawing is pending");
    require(session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) ==
                    drawingLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    actionLayout &&
                session.state(QStringLiteral("toolbar")).busy &&
                !session.state(QStringLiteral("action-toolbar")).busy,
            "pending state and drafts must not cross toolbar layout kinds");

    backend.complete(QStringLiteral("toolbar"));
    flushEvents();
    require(!session.state(QStringLiteral("toolbar")).dirty &&
                !session.state(QStringLiteral("action-toolbar")).dirty,
            "completing one toolbar write must preserve the other accepted state");

    const storage::ScreenshotToolbarLayout rejectedActionLayout{
        {{QStringLiteral("table-recognition")}}, {QStringLiteral("save-as-file")}};
    backend.setMode(QStringLiteral("action-toolbar"), WriteMode::Reject);
    require(!session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools,
                                        rejectedActionLayout) &&
                session.state(QStringLiteral("action-toolbar")).phase ==
                    settings::SettingsWritePhase::Rejected &&
                session.state(QStringLiteral("toolbar")).phase ==
                    settings::SettingsWritePhase::Clean,
            "an action toolbar rejection must not contaminate drawing toolbar state");

    backend.setMode(QStringLiteral("action-toolbar"), WriteMode::Immediate);
    require(session.retry(QStringLiteral("action-toolbar")) &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    rejectedActionLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) ==
                    drawingLayout,
            "retrying an action toolbar write must not rewrite the drawing layout");

    const storage::ScreenshotToolbarLayout recordingLayout{
        {{QStringLiteral("microphone"), QStringLiteral("start-stop")}, {QStringLiteral("copy")}},
        {QStringLiteral("duration")}};
    const auto previousRecording =
        backend.toolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools);
    backend.setMode(QStringLiteral("recording-toolbar"), WriteMode::Pending);
    require(session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools,
                                       recordingLayout) &&
                session.state(QStringLiteral("recording-toolbar")).busy &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools) ==
                    recordingLayout &&
                backend.toolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools) ==
                    previousRecording &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    rejectedActionLayout,
            "recording toolbar drafts must use their own descriptor and pending state");
    backend.complete(QStringLiteral("recording-toolbar"));
    flushEvents();
    require(session.state(QStringLiteral("recording-toolbar")).phase ==
                    settings::SettingsWritePhase::Clean &&
                session.state(QStringLiteral("recording-toolbar"))
                        .acceptedValue.value<storage::ScreenshotToolbarLayout>() == recordingLayout,
            "recording toolbar completion must reconcile the structured accepted value");

    const storage::ScreenshotToolbarLayout rejectedRecording{
        {{QStringLiteral("copy"), QStringLiteral("pause-resume")}}, {QStringLiteral("microphone")}};
    backend.setMode(QStringLiteral("recording-toolbar"), WriteMode::Reject);
    require(!session.applyToolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools,
                                        rejectedRecording) &&
                session.state(QStringLiteral("recording-toolbar")).phase ==
                    settings::SettingsWritePhase::Rejected &&
                session.state(QStringLiteral("action-toolbar")).phase ==
                    settings::SettingsWritePhase::Clean,
            "recording layout rejection must not affect the screenshot action toolbar");
    backend.setMode(QStringLiteral("recording-toolbar"), WriteMode::Immediate);
    require(session.retry(QStringLiteral("recording-toolbar")) &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::RecordingActionTools) ==
                    rejectedRecording &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::DrawingTools) ==
                    drawingLayout &&
                session.toolbarLayout(storage::ScreenshotToolbarLayoutKind::ActionTools) ==
                    rejectedActionLayout,
            "recording layout retry must preserve the drawing and screenshot action layouts");
}

void acceptedResetClearsDraftAndQuarantinesLateCompletion() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "reset fixture must start with a pending draft");
    require(session.reset(settings::SettingsSectionReset::None),
            "an accepted reset must be reported to the caller");
    const settings::SettingsFieldState resetState = session.state(QStringLiteral("theme"));
    require(!resetState.dirty && !resetState.busy &&
                resetState.phase == settings::SettingsWritePhase::Clean &&
                resetState.acceptedValue == QStringLiteral("system"),
            "an accepted reset must clear pending draft state to the backend value");

    backend.complete(QStringLiteral("theme"));
    flushEvents();
    const settings::SettingsFieldState afterCompletion = session.state(QStringLiteral("theme"));
    require(afterCompletion.acceptedValue == QStringLiteral("system") &&
                afterCompletion.draftValue == QStringLiteral("system") && !afterCompletion.dirty &&
                !afterCompletion.busy,
            "a late completion from before reset must remain quarantined");
}

void asynchronousResetTracksPendingStateAndLateUserEdits() {
    const settings::SettingsRegistry registry =
        testRegistry(settings::SettingsSectionReset::HistoryPolicy);
    FakeSettingsBackend backend;
    backend.setResetHistoryPending(true);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.reset(settings::SettingsSectionReset::HistoryPolicy),
            "an accepted asynchronous reset must be reported to the caller");
    const settings::SettingsFieldState pending = session.state(QStringLiteral("theme"));
    require(!pending.dirty && pending.busy &&
                pending.phase == settings::SettingsWritePhase::Pending,
            "an asynchronous reset must remain pending until its provider finishes");

    backend.setMode(QStringLiteral("theme"), WriteMode::Pending);
    require(session.submitDraft(QStringLiteral("theme"), QStringLiteral("dark")),
            "a user edit must supersede an asynchronous reset generation");
    const settings::SettingsFieldState edited = session.state(QStringLiteral("theme"));
    require(edited.dirty && edited.busy && edited.draftValue == QStringLiteral("dark"),
            "a user edit after reset must become the active field generation");

    backend.completeHistoryReset();
    flushEvents();
    const settings::SettingsFieldState afterResetCompletion =
        session.state(QStringLiteral("theme"));
    require(afterResetCompletion.dirty &&
                afterResetCompletion.draftValue == QStringLiteral("dark") &&
                afterResetCompletion.busy,
            "a late reset completion must not overwrite a newer user edit");
}

void discardingAsynchronousResetQuarantinesLateCompletion() {
    const settings::SettingsRegistry registry =
        testRegistry(settings::SettingsSectionReset::HistoryPolicy);
    FakeSettingsBackend backend;
    backend.setResetHistoryPending(true);
    settings::SettingsRuntimeSession session(registry, backend);

    require(session.reset(settings::SettingsSectionReset::HistoryPolicy),
            "the reset must start before it can be discarded");
    const quint64 pendingRevision = session.state(QStringLiteral("theme")).revision;
    require(session.discard(QStringLiteral("theme")),
            "an asynchronous reset must be discardable while pending");
    const settings::SettingsFieldState discarded = session.state(QStringLiteral("theme"));
    require(!discarded.dirty && !discarded.busy &&
                discarded.phase == settings::SettingsWritePhase::Clean &&
                discarded.revision > pendingRevision,
            "discarding a reset must retire its active generation");

    backend.completeHistoryReset();
    flushEvents();
    const settings::SettingsFieldState afterCompletion = session.state(QStringLiteral("theme"));
    require(afterCompletion.acceptedValue == discarded.acceptedValue &&
                afterCompletion.draftValue == discarded.draftValue &&
                afterCompletion.dirty == discarded.dirty && !afterCompletion.busy &&
                afterCompletion.phase == discarded.phase &&
                afterCompletion.revision == discarded.revision && afterCompletion.enabled,
            "a late completion must leave the discarded generation inert and restore enablement");
}

void rejectedResetRetainsStateAndErrorUntilDiscarded() {
    const settings::SettingsRegistry registry = testRegistry();
    FakeSettingsBackend backend;
    backend.setResetAccepted(false);
    settings::SettingsRuntimeSession session(registry, backend);

    require(!session.reset(settings::SettingsSectionReset::None),
            "a rejected reset must report failure");
    const settings::SettingsFieldState rejected = session.state(QStringLiteral("theme"));
    require(!rejected.dirty && !rejected.busy &&
                rejected.phase == settings::SettingsWritePhase::Rejected &&
                rejected.error == QStringLiteral("reset rejected"),
            "a rejected reset must retain a visible error without fabricating a draft");

    backend.notify();
    flushEvents();
    require(session.state(QStringLiteral("theme")).phase == settings::SettingsWritePhase::Rejected,
            "a repeated synchronization must not clear a rejected reset");
    require(session.discard(QStringLiteral("theme")), "a rejected reset state must be dismissible");
    require(session.state(QStringLiteral("theme")).phase == settings::SettingsWritePhase::Clean &&
                session.state(QStringLiteral("theme")).error.isEmpty(),
            "discard must clear a rejected reset state");
}

void partialResetSettlesOnlySuccessfulFields() {
    const auto registry = testRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    const QString theme = QStringLiteral("theme");
    const QString tray = QStringLiteral("tray-enabled");
    backend.setMode(theme, WriteMode::Reject);
    require(!session.submitDraft(theme, QStringLiteral("dark")), "prepare a rejected theme draft");
    backend.setMode(tray, WriteMode::Pending);
    require(session.submitDraft(tray, false), "prepare an older tray write");
    backend.setResetFieldResult(theme, {false, QStringLiteral("theme reset rejected")});
    require(!backend.resetSection(settings::SettingsSectionReset::None),
            "the aggregate reset result must preserve a field failure");
    require(!session.reset(settings::SettingsSectionReset::None),
            "a partial reset must report aggregate failure");
    const auto rejected = session.state(theme);
    const auto accepted = session.state(tray);
    require(rejected.phase == settings::SettingsWritePhase::Rejected && rejected.dirty &&
                rejected.acceptedValue == QStringLiteral("system") &&
                rejected.draftValue == QStringLiteral("dark") &&
                rejected.error == QStringLiteral("theme reset rejected"),
            "only the rejected field retains its draft and operation-specific reset error");
    require(accepted.phase == settings::SettingsWritePhase::Clean && !accepted.dirty &&
                !accepted.busy && accepted.acceptedValue.toBool() && accepted.error.isEmpty(),
            "successful fields settle even when another reset operation fails");
    backend.complete(tray);
    backend.notify();
    flushEvents();
    require(session.state(theme).error == rejected.error &&
                session.state(theme).phase == settings::SettingsWritePhase::Rejected &&
                session.state(tray).phase == settings::SettingsWritePhase::Clean &&
                session.state(tray).acceptedValue == accepted.acceptedValue,
            "later synchronization preserves the rejection and quarantines retired writes");
    backend.setResetFieldResult(theme, {true, {}});
    require(session.reset(settings::SettingsSectionReset::None) &&
                session.state(theme).phase == settings::SettingsWritePhase::Clean &&
                session.state(theme).error.isEmpty() && !session.state(theme).dirty,
            "a successful reset retry clears the previous field failure");
}

void auxiliaryIntegerValuesRemainReactiveWithoutSyntheticFields() {
    const settings::SettingsRegistry registry = registryWithoutStandaloneDelay();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    require(registry.fieldForInteger(settings::SettingsIntegerBinding::ScreenshotDelaySeconds) ==
                    nullptr &&
                session.integerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds) == 3,
            "auxiliary runtime values must not require synthetic catalog fields");

    int changedValue = 0;
    int changeCount = 0;
    QObject::connect(
        &session, &settings::SettingsRuntimeSession::auxiliaryIntegerChanged, &session,
        [&changedValue, &changeCount](settings::SettingsIntegerBinding binding, int value) {
            if (binding == settings::SettingsIntegerBinding::ScreenshotDelaySeconds) {
                changedValue = value;
                ++changeCount;
            }
        });
    require(
        session.applyIntegerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds, 5) &&
            session.integerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds) == 5 &&
            changedValue == 5 && changeCount == 1,
        "auxiliary integer writes must update session consumers immediately");

    backend.setExternal(QStringLiteral("delay"), 7);
    flushEvents();
    require(session.integerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds) == 7 &&
                changedValue == 7 && changeCount == 2,
            "backend synchronization must refresh auxiliary integer consumers exactly once");
}

void globalMouseCombinationsUseTypedStateAndRejectDuplicates() {
    using Action = settings::SettingsGlobalMouseAction;
    using Combination = settings::SettingsGlobalMouseCombination;
    const Action actions[]{
        Action::Screenshot,          Action::ScreenshotCopy,    Action::ScreenshotPinToScreen,
        Action::ScreenshotOcr,       Action::ScreenshotOcrCopy, Action::ScreenshotTranslation,
        Action::ScreenshotQuickSave, Action::ScreenshotSave,    Action::RadialMenu};
    const Combination combinations[]{
        {{snow_shot::presentation::globalMouseActivationKeys().at(0)}, QStringLiteral("left_drag")},
        {{snow_shot::presentation::globalMouseActivationKeys().at(1)},
         QStringLiteral("right_drag")},
        {{snow_shot::presentation::globalMouseActivationKeys().at(2)},
         QStringLiteral("wheel_drag")},
        {{QStringLiteral("shift")}, QStringLiteral("right_drag")},
        {{QStringLiteral("shift")}, QStringLiteral("side_button_1_drag")},
        {{snow_shot::presentation::globalMouseActivationKeys().at(0)},
         QStringLiteral("side_button_2_drag")},
        {{snow_shot::presentation::globalMouseActivationKeys().at(1),
          snow_shot::presentation::globalMouseActivationKeys().at(2)},
         QStringLiteral("left_drag")},
        {{QStringLiteral("shift")}, QStringLiteral("side_button_2_drag")},
        {{QStringLiteral("shift")}, QStringLiteral("wheel_drag")},
    };

    const settings::SettingsRegistry& registry = settings::builtInSettingsRegistry();
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(registry, backend);
    for (const Action action : actions) {
        require(session.globalMouseCombination(action).isUnset(),
                "global mouse defaults must load as Unset typed values");
    }

    require(session.applyGlobalMouseCombination(actions[0], combinations[0]) &&
                session.globalMouseCombination(actions[0]) == combinations[0] &&
                session.globalMouseCombinationAvailable(actions[0], combinations[0]),
            "a global mouse combination must round-trip and remain available to its own action");
    require(!session.globalMouseCombinationAvailable(actions[1], combinations[0]) &&
                !session.applyGlobalMouseCombination(actions[1], combinations[0]) &&
                backend.applyCount(globalMouseFieldId(actions[1])) == 0,
            "a duplicate global mouse combination must be rejected before persistence");
    require(session.globalMouseCombinationAvailable(actions[1], Combination{}),
            "Unset must always remain available to every global mouse action");
    const Combination multi{
        {QStringLiteral("shift"), snow_shot::presentation::globalMouseActivationKeys().at(1)},
        QStringLiteral("left_drag")};
    require(session.applyGlobalMouseCombination(actions[0], multi),
            "multiple activation keys must use typed settings state");
    require(!session.globalMouseCombinationAvailable(
                actions[1], {{snow_shot::presentation::globalMouseActivationKeys().at(1),
                              QStringLiteral("shift")},
                             QStringLiteral("left_drag")}),
            "selection order must not bypass duplicate-combination validation");
    require(!session.globalMouseCombinationAvailable(actions[1], {{}, QStringLiteral("left_drag")}),
            "a global binding must require at least one activation key");

    for (std::size_t index = 1; index < std::size(actions); ++index) {
        require(session.applyGlobalMouseCombination(actions[index], combinations[index]),
                "each global mouse action must accept an independent unique combination");
    }
    backend.setMode(globalMouseFieldId(actions[0]), WriteMode::Reject);
    const Combination rejected{{snow_shot::presentation::globalMouseActivationKeys().at(1)},
                               QStringLiteral("wheel_drag")};
    require(!session.applyGlobalMouseCombination(actions[0], rejected),
            "backend persistence failures must reject a global mouse write");
    const settings::SettingsFieldState rejectedState =
        session.state(globalMouseFieldId(actions[0]));
    require(rejectedState.dirty && !rejectedState.busy &&
                rejectedState.phase == settings::SettingsWritePhase::Rejected &&
                rejectedState.draftValue.value<Combination>() == rejected &&
                rejectedState.error == QStringLiteral("rejected"),
            "global mouse persistence failures must use normal field error state");
    require(session.reset(settings::SettingsSectionReset::GlobalMouseOther) &&
                session.globalMouseCombination(Action::RadialMenu).isUnset() &&
                session.state(globalMouseFieldId(actions[0])).phase ==
                    settings::SettingsWritePhase::Rejected &&
                session.globalMouseCombination(actions[0]) == rejected,
            "resetting Other must preserve a failed Screenshot draft");
    const auto* owner = session.globalMouseCombinationOwner(actions[1], multi);
    require(owner && owner->id == globalMouseFieldId(actions[0]) &&
                !session.clearBinding(owner->id) &&
                session.globalMouseCombination(actions[0]) == multi &&
                session.globalMouseCombinationOwner(actions[1], multi) == owner,
            "a rejected unregister keeps the assigned owner visible and the conflict active");

    const auto copyId = globalMouseFieldId(Action::ScreenshotCopy);
    backend.setMode(copyId, WriteMode::Pending);
    require(session.applyGlobalMouseCombination(Action::ScreenshotCopy, {}),
            "start clearing a gesture before a blocked reset");
    const auto pending = session.state(copyId);
    backend.resetBlockedReason = QStringLiteral("gesture already assigned");
    require(pending.busy && !session.reset(settings::SettingsSectionReset::GlobalMouseScreenshot) &&
                session.state(copyId) == pending,
            "an unattempted reset must leave the pending gesture write intact");
    backend.complete(copyId);
    flushEvents();
    require(session.state(copyId).phase == settings::SettingsWritePhase::Clean &&
                session.globalMouseCombination(Action::ScreenshotCopy).isUnset(),
            "the pending write must still settle after a blocked reset");
    backend.resetBlockedReason.clear();
    require(session.reset(settings::SettingsSectionReset::GlobalMouseScreenshot),
            "the Screenshot mouse reset must be accepted");
    for (const Action action : actions) {
        const settings::SettingsFieldState state = session.state(globalMouseFieldId(action));
        require(session.globalMouseCombination(action).isUnset() && !state.dirty && !state.busy &&
                    state.phase == settings::SettingsWritePhase::Clean,
                "resetting both sections must clear their bindings and retire failed drafts");
    }
}

} // namespace

void permanentHistoryDisablesOnlyLimitControls() {
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(settings::builtInSettingsRegistry(), backend);
    const QString toggle = QStringLiteral("history.keep-permanently");
    const QStringList limits{QStringLiteral("history.retention-days"),
                             QStringLiteral("history.max-entries"),
                             QStringLiteral("history.max-disk-mib")};
    require(!session.state(toggle).acceptedValue.toBool() && session.state(toggle).enabled,
            "permanent history toggle must default to off and be available");
    for (const auto& id : limits)
        require(session.state(id).enabled, "history limits must initially be enabled");
    require(session.submitDraft(toggle, true), "permanent history toggle write failed");
    flushEvents();
    for (const auto& id : limits) {
        require(!session.state(id).enabled, "permanent history must disable limit controls");
    }
    require(session.state(QStringLiteral("history.enabled")).enabled &&
                session.state(QStringLiteral("history.clear")).enabled &&
                session.state(QStringLiteral("history.compression-level")).enabled &&
                session.state(toggle).enabled,
            "permanent history must leave saving, compression, clearing, and its toggle available");
    require(session.submitDraft(toggle, false), "disabling permanent history failed");
    flushEvents();
    for (const auto& id : limits)
        require(session.state(id).enabled,
                "disabling permanent history must restore limit controls");
}

void permanentPinnedHistoryDisablesOnlyLimitControls() {
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(settings::builtInSettingsRegistry(), backend);
    const QString toggle = QStringLiteral("pinned-history.keep-permanently");
    const QStringList limits{QStringLiteral("pinned-history.retention-days"),
                             QStringLiteral("pinned-history.max-entries"),
                             QStringLiteral("pinned-history.max-disk-mib")};
    require(!session.state(toggle).acceptedValue.toBool() && session.state(toggle).enabled,
            "permanent history toggle must default to off and be available");
    for (const auto& id : limits)
        require(session.state(id).enabled, "history limits must initially be enabled");
    require(session.submitDraft(toggle, true), "permanent history toggle write failed");
    flushEvents();
    for (const auto& id : limits) {
        require(!session.state(id).enabled, "permanent history must disable limit controls");
    }
    require(session.state(QStringLiteral("pinned-history.enabled")).enabled &&
                session.state(QStringLiteral("pinned-history.clear")).enabled &&
                session.state(QStringLiteral("pinned-history.compression-level")).enabled &&
                session.state(toggle).enabled,
            "permanent history must leave saving, compression, clearing, and its toggle available");
    require(session.submitDraft(toggle, false), "disabling permanent history failed");
    flushEvents();
    for (const auto& id : limits)
        require(session.state(id).enabled,
                "disabling permanent history must restore limit controls");
}

void customModelsPreserveAcceptedStateOnRejectedWrites() {
    FakeSettingsBackend backend;
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    const QString field = QStringLiteral("api.custom-models");
    snow_shot::CustomAiModelConfiguration model{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                                QStringLiteral(" Model "),
                                                QStringLiteral(" http://localhost:1234/v1/ "),
                                                {},
                                                QStringLiteral(" local "),
                                                false};
    backend.setMode(field, WriteMode::Reject);
    require(!session.applyCustomAiModels({model}) && session.customAiModels().isEmpty(),
            "rejected model save preserves accepted list");
    require(session.state(field).dirty && !session.state(field).error.isEmpty(),
            "rejected model draft retains error and can retry");
    backend.setMode(field, WriteMode::Immediate);
    require(session.retry(field), "model draft retries through runtime session");
    model = snow_shot::normalizeCustomAiModel(model);
    require(session.customAiModels() == snow_shot::CustomAiModels{model} &&
                !session.state(field).dirty,
            "retry publishes normalized accepted models");
    backend.setMode(field, WriteMode::Reject);
    require(!session.applyCustomAiModels({}) && session.customAiModels().size() == 1,
            "failed deletion retains model");
    require(session.discard(field) && !session.state(field).dirty,
            "failed deletion draft can be discarded");
}

void categoryResetFailuresRetainAcceptedValues() {
    FakeSettingsBackend backend;
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    const QString modelsId = QStringLiteral("api.custom-models");
    const QString featureId = QStringLiteral("extended-features.translation-page");
    const snow_shot::CustomAiModels models{{QUuid::createUuid().toString(QUuid::WithoutBraces),
                                            QStringLiteral("Model"),
                                            QStringLiteral("http://localhost:1234/v1"),
                                            {},
                                            QStringLiteral("local"),
                                            false}};
    require(session.applyCustomAiModels(models) && session.submitDraft(featureId, true),
            "prepare nondefault category values");
    backend.setResetAccepted(false);
    for (const auto group : {settings::SettingsSectionReset::CustomAiModels,
                             settings::SettingsSectionReset::ExtendedTranslation}) {
        const auto id =
            group == settings::SettingsSectionReset::CustomAiModels ? modelsId : featureId;
        require(!session.reset(group), "failed category reset must report rejection");
        backend.notify();
        require(session.state(id).phase == settings::SettingsWritePhase::Rejected &&
                    !session.state(id).error.isEmpty() && session.customAiModels() == models &&
                    session.state(featureId).acceptedValue.toBool(),
                "failed reset retains persisted values and exposes a stable field error");
        require(session.discard(id), "reset failure can be dismissed through the shared session");
    }
}

void configurationImportsDelegateToBackend() {
    FakeSettingsBackend backend;
    settings::SettingsRuntimeSession session(testRegistry(), backend);

    require(session.triggerAction(settings::SettingsActionBinding::ImportConfiguration,
                                  QStringLiteral("C:/exports/configuration.zip")),
            "accepted configuration imports must report success");
    require(backend.importConfigurationPaths() ==
                QStringList{QStringLiteral("C:/exports/configuration.zip")},
            "the session must forward the archive path to the backend unchanged");

    backend.setImportConfigurationAccepted(false);
    require(!session.triggerAction(settings::SettingsActionBinding::ImportConfiguration,
                                   QStringLiteral("C:/missing.zip")),
            "rejected configuration imports must report failure to the caller");
    require(backend.importConfigurationPaths().size() == 2,
            "every configuration import attempt must reach the backend");
}

void skinPathReloadAndStatusAreIndependentOfPersistence() {
    FakeSettingsBackend backend;
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    constexpr auto skin = settings::SettingsFilePathBinding::SkinPath;
    int statusChanges = 0;
    QObject::connect(&session, &settings::SettingsRuntimeSession::filePathStatusChanged, &session,
                     [&statusChanges](settings::SettingsFilePathBinding binding) {
                         if (binding == skin)
                             ++statusChanges;
                     });
    session.refreshAll();
    require(statusChanges == 0, "unchanged file path status must not notify the settings UI");
    const QString fieldId = QStringLiteral("interface.skin.path");
    const QString path = QStringLiteral("/skins/background.webp");
    require(session.applyFilePathValue(skin, path) && backend.applyCount(fieldId) == 1 &&
                backend.skinReloadCount == 0 && session.filePathValue(skin) == path,
            "changing the skin path must commit once and use the configuration reload path");
    require(session.applyFilePathValue(skin, QStringLiteral("  ") + path + QStringLiteral("  ")) &&
                backend.skinReloadCount == 1 && backend.applyCount(fieldId) == 1,
            "re-entering the normalized skin path must reload without another persistence write");
    backend.skinStatus = QStringLiteral("Skin image is loading.");
    backend.notify();
    flushEvents();
    require(statusChanges == 1 && session.filePathStatus(skin) == backend.skinStatus &&
                !session.filePathStatusError(skin) && !session.state(fieldId).busy &&
                !session.hasPendingWrites(),
            "skin loading status must leave the editable setting and persistence state settled");
    session.refreshAll();
    session.refreshAll();
    require(statusChanges == 1,
            "generic refreshes must not repeat unchanged skin status notifications");
    backend.skinStatus = QStringLiteral("The skin image could not be loaded.");
    backend.skinStatusError = true;
    backend.notify();
    flushEvents();
    require(
        statusChanges == 2 && session.filePathStatusError(skin) &&
            session.filePathStatus(skin) == backend.skinStatus && !session.state(fieldId).dirty &&
            session.state(fieldId).error.isEmpty() && session.applyFilePathValue(skin, path) &&
            backend.skinReloadCount == 2,
        "skin loading errors must remain separate from committed configuration and allow reload");
    backend.skinStatusError = false;
    backend.notify();
    flushEvents();
    require(statusChanges == 3 && !session.filePathStatusError(skin),
            "an error-style change must notify even when the status text is unchanged");
    backend.skinStatus.clear();
    backend.notify();
    flushEvents();
    require(statusChanges == 4 && session.filePathStatus(skin).isEmpty(),
            "clearing the skin status must notify once to remove its description line");
    constexpr auto tray = settings::SettingsFilePathBinding::TrayCustomIcon;
    require(session.applyFilePathValue(tray, QStringLiteral("/icons/tray.png")) &&
                session.applyFilePathValue(tray, QStringLiteral("/icons/tray.png")) &&
                backend.applyCount(QStringLiteral("interface.tray.custom-icon")) == 1 &&
                backend.skinReloadCount == 2 && session.filePathStatus(tray).isEmpty() &&
                !session.filePathStatusError(tray),
            "other file path settings must retain no-op behavior without skin status or reload");
    constexpr auto darkTray = settings::SettingsFilePathBinding::TrayDarkCustomIcon;
    const QString darkPath = QStringLiteral("/icons/dark-tray.png");
    require(session.applyFilePathValue(darkTray, darkPath) &&
                session.applyFilePathValue(darkTray, darkPath) &&
                backend.applyCount(QStringLiteral("interface.tray.dark-custom-icon")) == 1 &&
                session.filePathValue(darkTray) == darkPath &&
                session.filePathValue(tray) == QStringLiteral("/icons/tray.png") &&
                backend.surfaceSkinReloadCounts.isEmpty() &&
                session.filePathStatus(darkTray).isEmpty() &&
                !session.filePathStatusError(darkTray),
            "dark tray paths must commit independently and retain icon no-op behavior");
}

void surfaceSkinPathsRemainIndependent() {
    FakeSettingsBackend backend;
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    const auto mainSkin = settings::SettingsFilePathBinding::SkinPath;
    const QString mainPath = QStringLiteral("/skins/main.png");
    require(session.applyFilePathValue(mainSkin, mainPath), "configure the main interface skin");
    for (const auto binding : {settings::SettingsFilePathBinding::ToolbarSkinPath,
                               settings::SettingsFilePathBinding::TrayMenuSkinPath}) {
        const int key = static_cast<int>(binding);
        const QString fieldId = registry.fieldForFilePath(binding)->id;
        const QString path = binding == settings::SettingsFilePathBinding::ToolbarSkinPath
                                 ? QStringLiteral("/skins/toolbar.png")
                                 : QStringLiteral("/skins/tray-menu.webp");
        require(session.applyFilePathValue(binding,
                                           QStringLiteral("  ") + path + QStringLiteral("  ")) &&
                    session.filePathValue(binding) == path && backend.applyCount(fieldId) == 1 &&
                    session.applyFilePathValue(binding, path) && backend.applyCount(fieldId) == 1 &&
                    backend.surfaceSkinReloadCounts.value(key) == 1 &&
                    backend.skinReloadCount == 0 && session.filePathValue(mainSkin) == mainPath,
                "each surface path must normalize, reload once and leave the main skin untouched");
        backend.surfaceSkinStatuses.insert(key, QStringLiteral("The image could not be opened."));
        backend.surfaceSkinStatusErrors.insert(key);
        backend.notify();
        flushEvents();
        require(
            session.filePathStatusError(binding) &&
                session.filePathStatus(binding) == backend.surfaceSkinStatuses.value(key) &&
                session.filePathStatus(mainSkin).isEmpty() &&
                !session.filePathStatusError(mainSkin) && !session.state(fieldId).dirty &&
                !session.hasPendingWrites(),
            "skin load status must belong to its surface without becoming a persistence failure");
        require(session.applyFilePathValue(binding, QString()) &&
                    session.filePathValue(binding).isEmpty() &&
                    session.filePathValue(mainSkin) == mainPath,
                "clearing one surface skin must preserve the other configured image");
        backend.surfaceSkinStatuses.remove(key);
        backend.surfaceSkinStatusErrors.remove(key);
        backend.notify();
        flushEvents();
    }
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--global-mouse-only"))) {
        globalMouseCombinationsUseTypedStateAndRejectDuplicates();
        return 0;
    }
    fontOptionsLoadOnlyWhenRequested();
    microphoneOptionsRefreshOnlyTheirOwnField();
    exportTasksUseMultiSelectRuntimeState();
    customModelsPreserveAcceptedStateOnRejectedWrites();
    notificationBurstsAreCoalesced();
    categoryResetFailuresRetainAcceptedValues();
    initialStateAndNoOp();
    permanentHistoryDisablesOnlyLimitControls();
    permanentPinnedHistoryDisablesOnlyLimitControls();
    storageUsagePropagation();
    synchronousWriteAndFieldSignals();
    rejectedWriteRetainsDraftAndCanRetry();
    mutatedRejectedWriteDoesNotSelfHeal();
    pendingWriteDiscardAndCompletionShield();
    newerRevisionWinsOverStaleCompletion();
    conflictAndScopedErrorSnapshots();
    asynchronousFailureCanRetryAndExternalUpdatesConflict();
    submittingAcceptedBaselineSupersedesPendingWrite();
    deterministicDirtyOrderAndCustomValues();
    toolbarLayoutsMaintainIndependentWriteState();
    acceptedResetClearsDraftAndQuarantinesLateCompletion();
    asynchronousResetTracksPendingStateAndLateUserEdits();
    discardingAsynchronousResetQuarantinesLateCompletion();
    rejectedResetRetainsStateAndErrorUntilDiscarded();
    partialResetSettlesOnlySuccessfulFields();
    auxiliaryIntegerValuesRemainReactiveWithoutSyntheticFields();
    globalMouseCombinationsUseTypedStateAndRejectDuplicates();
    configurationImportsDelegateToBackend();
    skinPathReloadAndStatusAreIndependentOfPersistence();
    surfaceSkinPathsRemainIndependent();
    return 0;
}
