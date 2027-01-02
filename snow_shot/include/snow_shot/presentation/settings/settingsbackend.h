#ifndef SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSBACKEND_H
#define SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSBACKEND_H

#include "snow_shot/clouduploadconfiguration.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/apppermissionservice.h"
#include "snow_shot/presentation/recordingmicrophones.h"
#include "snow_shot/presentation/settings/settingscatalog.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
#include "snow_shot/customaimodelconfiguration.h"
#include "snow_shot/texttranslationconfiguration.h"
#endif

#include "snow_shot/platform/macos/loginitemservice.h"
#include "snow_shot/platform/windows/administratorlaunch.h"
#include "snow_shot/platform/windows/shellcontextmenuregistration.h"
#include "snow_shot/storage/radialmenusettings.h"

#include <QObject>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QVariant>
#include <QVector>
#include <algorithm>
#include <future>
#include <functional>
#include <memory>

namespace snow_shot::translation {
class TranslationService;
}

namespace snow_shot::presentation {
class GlobalShortcutManager;
class GlobalMouseManager;
class MainWindowSkinController;
namespace settings {

struct SettingsRuntimeOption {
    QVariant value;
    QString label{};

    friend bool operator==(const SettingsRuntimeOption& first,
                           const SettingsRuntimeOption& second) {
        return first.value == second.value && first.label == second.label;
    }
    friend bool operator!=(const SettingsRuntimeOption& first,
                           const SettingsRuntimeOption& second) {
        return !(first == second);
    }
};

struct SettingsActionState {
    bool enabled = false;
    bool busy = false;
    QString label{};
    QString hint{};
    bool successAccent = false;
};

struct SettingsFieldResetResult {
    bool accepted = false;
    QString error{};
    // A valid value identifies async work admitted by this reset, not an older field write.
    QVariant pendingValue{};
};

struct SettingsResetResult {
    // Providers with an atomic reset can return a boolean. Compound resets override
    // individual fields so one failed operation does not reject unrelated fields.
    SettingsResetResult(bool accepted) : defaultAccepted(accepted) {}

    bool defaultAccepted = false;
    QHash<QString, SettingsFieldResetResult> fields{};
    // Bindings changed as a side effect, outside the requested section.
    QStringList displacedConfigurationKeys{};

    [[nodiscard]] SettingsFieldResetResult fieldResult(const QString& fieldId) const {
        return fields.value(fieldId, {defaultAccepted, {}});
    }
    [[nodiscard]] bool success() const {
        return defaultAccepted &&
               std::all_of(fields.cbegin(), fields.cend(),
                           [](const SettingsFieldResetResult& field) { return field.accepted; });
    }
};

class SettingsBackend : public QObject {
    Q_OBJECT

  public:
    explicit SettingsBackend(QObject* parent = nullptr) : QObject(parent) {}
    ~SettingsBackend() override = default;

    [[nodiscard]] virtual QVariant selectValue(SettingsSelectBinding binding) const = 0;
    [[nodiscard]] QVector<SettingsRuntimeOption> virtual dynamicSelectOptions(
        SettingsSelectBinding binding) const = 0;
    virtual void requestSelectOptions(SettingsSelectBinding) {}
    virtual bool selectOptionsLoading(SettingsSelectBinding) const {
        return false;
    }
    virtual QString selectOptionsError(SettingsSelectBinding) const {
        return {};
    }
    virtual bool selectEnabled(SettingsSelectBinding) const {
        return true;
    }
    [[nodiscard]] virtual bool applySelectValue(SettingsSelectBinding binding,
                                                const QVariant& value) = 0;

    [[nodiscard]] virtual bool switchValue(SettingsSwitchBinding binding) const = 0;
    [[nodiscard]] virtual bool switchEnabled(SettingsSwitchBinding binding) const {
        Q_UNUSED(binding);
        return true;
    }
    virtual QString switchHint(SettingsSwitchBinding) const {
        return {};
    }
    [[nodiscard]] virtual bool applySwitchValue(SettingsSwitchBinding binding, bool value) = 0;

    [[nodiscard]] virtual QVariantList
    multiSelectValue(SettingsMultiSelectBinding binding) const = 0;
    [[nodiscard]] virtual bool applyMultiSelectValue(SettingsMultiSelectBinding binding,
                                                     const QVariantList& value) = 0;

    [[nodiscard]] virtual int integerValue(SettingsIntegerBinding binding) const = 0;
    [[nodiscard]] virtual bool applyIntegerValue(SettingsIntegerBinding binding, int value) = 0;

    [[nodiscard]] virtual int sliderValue(SettingsSliderBinding binding) const = 0;
    [[nodiscard]] virtual bool applySliderValue(SettingsSliderBinding binding, int value) = 0;

    [[nodiscard]] virtual QColor colorValue(SettingsColorBinding binding) const = 0;
    [[nodiscard]] virtual bool applyColorValue(SettingsColorBinding binding,
                                               const QColor& value) = 0;
    [[nodiscard]] virtual QVector<QColor>
    colorPaletteValue(SettingsColorPaletteBinding binding) const {
        Q_UNUSED(binding);
        return {};
    }
    [[nodiscard]] virtual bool applyColorPaletteValue(SettingsColorPaletteBinding binding,
                                                      const QVector<QColor>& value) {
        Q_UNUSED(binding);
        Q_UNUSED(value);
        return false;
    }

    [[nodiscard]] virtual QVector<int> numericPresets(storage::drawing_presets::Group) const {
        return {};
    }
    [[nodiscard]] virtual bool applyNumericPresets(storage::drawing_presets::Group,
                                                   const QVector<int>&) {
        return false;
    }

    [[nodiscard]] virtual QVariant radioValue(SettingsRadioBinding binding) const = 0;
    [[nodiscard]] virtual bool applyRadioValue(SettingsRadioBinding binding,
                                               const QVariant& value) = 0;

    [[nodiscard]] virtual QString filePathValue(SettingsFilePathBinding binding) const = 0;
    [[nodiscard]] virtual bool applyFilePathValue(SettingsFilePathBinding binding,
                                                  const QString& value) = 0;
    [[nodiscard]] virtual QString filePathStatus(SettingsFilePathBinding) const {
        return {};
    }
    [[nodiscard]] virtual bool filePathStatusError(SettingsFilePathBinding) const {
        return false;
    }
    virtual void reloadFilePathValue(SettingsFilePathBinding) {}

    [[nodiscard]] virtual QString
    directoryPathValue(SettingsDirectoryPathBinding binding) const = 0;
    [[nodiscard]] virtual bool applyDirectoryPathValue(SettingsDirectoryPathBinding binding,
                                                       const QString& value) = 0;

    [[nodiscard]] virtual QString textValue(SettingsTextBinding binding) const = 0;
    [[nodiscard]] virtual bool applyTextValue(SettingsTextBinding binding,
                                              const QString& value) = 0;

    [[nodiscard]] virtual storage::ScreenshotToolbarLayout
    toolbarLayout(storage::ScreenshotToolbarLayoutKind kind) const = 0;
    [[nodiscard]] virtual bool
    applyToolbarLayout(storage::ScreenshotToolbarLayoutKind kind,
                       const storage::ScreenshotToolbarLayout& layout) = 0;

    [[nodiscard]] virtual storage::RadialMenuLayout radialMenuLayout() const {
        return storage::defaultRadialMenuLayout();
    }
    [[nodiscard]] virtual bool applyRadialMenuLayout(const storage::RadialMenuLayout&) {
        return false;
    }

    [[nodiscard]] virtual QStringList specificApps() const {
        return {};
    }
    [[nodiscard]] virtual bool applySpecificApps(const QStringList&) {
        return false;
    }

    [[nodiscard]] virtual CloudUploadSettings cloudUploadSettings() const {
        return {};
    }
    virtual bool applyCloudUploadSettings(const CloudUploadSettings&) {
        return false;
    }
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    [[nodiscard]] virtual CustomAiModels customAiModels() const {
        return {};
    }
    virtual bool applyCustomAiModels(const CustomAiModels&) {
        return false;
    }
    [[nodiscard]] virtual TextTranslationConfigurations textTranslationConfigurations() const {
        return {};
    }
    virtual bool applyTextTranslationConfigurations(const TextTranslationConfigurations&) {
        return false;
    }
#endif
    virtual bool
    importConfigurationSnapshot(const QMap<QString, QJsonValue>&, int,
                                std::shared_future<storage::StorageResult>* completion = nullptr,
                                const QSet<QString>* = nullptr) {
        if (completion)
            *completion = {};
        return false;
    }

    [[nodiscard]] virtual GlobalShortcutRegistrationState
    shortcutState(GlobalShortcutAction action) const = 0;
    [[nodiscard]] virtual GlobalShortcutValidationResult
    validateShortcut(GlobalShortcutAction action,
                     const shortcuts::ShortcutBinding& shortcut) const = 0;
    [[nodiscard]] virtual bool applyShortcuts(GlobalShortcutAction action,
                                              const shortcuts::ShortcutBindingList& shortcuts) = 0;
    [[nodiscard]] virtual shortcuts::ShortcutBindingList
    localShortcuts(shortcuts::LocalShortcutCategory scope, const QString& shortcutId) const = 0;
    [[nodiscard]] virtual GlobalShortcutValidationResult
    validateLocalShortcut(shortcuts::LocalShortcutCategory scope, const QString& shortcutId,
                          const shortcuts::ShortcutBinding& shortcut) const = 0;
    [[nodiscard]] virtual bool
    applyLocalShortcuts(shortcuts::LocalShortcutCategory scope, const QString& shortcutId,
                        const shortcuts::ShortcutBindingList& shortcuts) = 0;
    // A transfer must commit all releases and the target in one transaction.
    [[nodiscard]] virtual bool applyShortcutTransfer(const QString& targetKey,
                                                     const ShortcutEdit& edit) = 0;
    [[nodiscard]] virtual bool applyContextMenuShortcutBatch(const QMap<QString, QJsonValue>&) {
        return false;
    }
    [[nodiscard]] virtual quint64 suspendGlobalShortcuts() {
        return 0;
    }
    virtual void resumeGlobalShortcuts(quint64) {}

    [[nodiscard]] virtual SettingsGlobalMouseCombination
    globalMouseCombination(SettingsGlobalMouseAction action) const {
        Q_UNUSED(action);
        return {};
    }
    [[nodiscard]] virtual bool
    applyGlobalMouseCombination(SettingsGlobalMouseAction action,
                                const SettingsGlobalMouseCombination& combination) {
        Q_UNUSED(action);
        Q_UNUSED(combination);
        return false;
    }

    virtual mouse::Bindings mouseBindings() const {
        return mouse::Bindings{};
    }
    virtual bool applyMouseOperation(mouse::Action, mouse::Binding) {
        return false;
    }

    virtual AppPermissionService* appPermissions() const {
        return nullptr;
    }

    virtual GlobalMousePermissionState globalMousePermissionState() const {
        return {GlobalMousePermissionState::Status::Ready, true, true, true};
    }
    virtual void requestGlobalMousePermission() {}
    virtual void openGlobalMousePermissionSettings() {}
    virtual void refreshGlobalMousePermission() {}

    [[nodiscard]] virtual SettingsActionState actionState(SettingsActionBinding binding) const = 0;
    [[nodiscard]] virtual bool triggerAction(SettingsActionBinding binding,
                                             const QString& filePath = {},
                                             bool includeToolbarStyles = false) = 0;
    [[nodiscard]] virtual storage::StorageStatus storageStatus() const = 0;
    virtual void refreshPlatformSettings() {}
    virtual void refreshStorageStatus() {}
    virtual storage::StorageResult changeStorageDirectory(const QString&, bool) {
        return storage::StorageResult::failure(QStringLiteral("unsupported"));
    }
    // Show-event path; backends may throttle repeated refreshes.  Defaults to
    // the unthrottled refresh so simple backends only need that override.
    virtual void refreshStorageStatusIfStale() {
        refreshStorageStatus();
    }
    [[nodiscard]] bool resetSection(SettingsSectionReset reset) {
        return resetSectionWithResults(reset).success();
    }
    [[nodiscard]] virtual SettingsResetResult
    resetSectionWithResults(SettingsSectionReset reset) = 0;
    [[nodiscard]] virtual QString fieldError(const QString& fieldId) const {
        Q_UNUSED(fieldId);
        return {};
    }
    // Native transactions report their own persistence errors; a concurrent settings write
    // must not turn their successful completion into a failure.
    [[nodiscard]] virtual bool fieldUsesStorageErrors(const QString& fieldId) const {
        Q_UNUSED(fieldId);
        return true;
    }
    [[nodiscard]] virtual bool fieldPending(const QString& fieldId) const {
        Q_UNUSED(fieldId);
        return false;
    }

  signals:
    void directoryChangeProgress(const snow_shot::storage::StorageDirectoryProgress& progress);
    void directoryChangeFinished(const snow_shot::storage::StorageDirectoryChangeResult& result);
    void operationMessage(const QString& message, bool warning);
    void synchronized();
    void selectOptionsChanged(SettingsSelectBinding binding);
    void globalMousePermissionChanged();
    void actionFinished(snow_shot::presentation::settings::SettingsActionBinding action,
                        bool success, const QString& error);
    void
    shortcutStateChanged(snow_shot::presentation::GlobalShortcutAction action,
                         const snow_shot::presentation::GlobalShortcutRegistrationState& state);
};

class BuiltInSettingsBackend final : public SettingsBackend {
  public:
    void setMicrophoneProvider(RecordingMicrophoneProvider provider) {
        m_microphoneProvider = provider;
    }
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    void setTranslationService(translation::TranslationService* service);
#endif
    void requestSelectOptions(SettingsSelectBinding binding) override;
    bool selectOptionsLoading(SettingsSelectBinding binding) const override;
    QString selectOptionsError(SettingsSelectBinding binding) const override;
    bool selectEnabled(SettingsSelectBinding binding) const override;
    explicit BuiltInSettingsBackend(
        ::snow_shot::presentation::GlobalShortcutManager& shortcutManager,
        QObject* parent = nullptr, GlobalMouseManager* mouseManager = nullptr,
        AppPermissionService* permissions = nullptr,
        platform::macos::LoginItemService* loginItems = nullptr,
        platform::windows::ShellContextMenuRegistration* shellContextMenu = nullptr,
        std::function<platform::windows::AdministratorResult(bool, bool)> startupSettingsApply =
            {});
    AppPermissionService* appPermissions() const override {
        return m_permissions;
    }

    mouse::Bindings mouseBindings() const override;
    bool applyMouseOperation(mouse::Action action, mouse::Binding binding) override;
    GlobalMousePermissionState globalMousePermissionState() const override;
    void requestGlobalMousePermission() override;
    void openGlobalMousePermissionSettings() override;
    void refreshGlobalMousePermission() override;

    [[nodiscard]] QVariant selectValue(SettingsSelectBinding binding) const override;
    [[nodiscard]] QVector<SettingsRuntimeOption>
    dynamicSelectOptions(SettingsSelectBinding binding) const override;
    [[nodiscard]] bool applySelectValue(SettingsSelectBinding binding,
                                        const QVariant& value) override;
    [[nodiscard]] bool switchValue(SettingsSwitchBinding binding) const override;
    [[nodiscard]] bool switchEnabled(SettingsSwitchBinding binding) const override;
    QString switchHint(SettingsSwitchBinding binding) const override;
    bool fieldPending(const QString& fieldId) const override;
    [[nodiscard]] bool applySwitchValue(SettingsSwitchBinding binding, bool value) override;
    [[nodiscard]] QVariantList multiSelectValue(SettingsMultiSelectBinding binding) const override;
    [[nodiscard]] bool applyMultiSelectValue(SettingsMultiSelectBinding binding,
                                             const QVariantList& value) override;
    [[nodiscard]] int integerValue(SettingsIntegerBinding binding) const override;
    [[nodiscard]] bool applyIntegerValue(SettingsIntegerBinding binding, int value) override;
    [[nodiscard]] int sliderValue(SettingsSliderBinding binding) const override;
    [[nodiscard]] bool applySliderValue(SettingsSliderBinding binding, int value) override;
    [[nodiscard]] QColor colorValue(SettingsColorBinding binding) const override;
    [[nodiscard]] bool applyColorValue(SettingsColorBinding binding, const QColor& value) override;
    [[nodiscard]] QVector<QColor>
    colorPaletteValue(SettingsColorPaletteBinding binding) const override;
    [[nodiscard]] bool applyColorPaletteValue(SettingsColorPaletteBinding binding,
                                              const QVector<QColor>& value) override;
    [[nodiscard]] QVector<int> numericPresets(storage::drawing_presets::Group group) const override;
    [[nodiscard]] bool applyNumericPresets(storage::drawing_presets::Group group,
                                           const QVector<int>& values) override;
    [[nodiscard]] QVariant radioValue(SettingsRadioBinding binding) const override;
    [[nodiscard]] bool applyRadioValue(SettingsRadioBinding binding,
                                       const QVariant& value) override;
    [[nodiscard]] QString filePathValue(SettingsFilePathBinding binding) const override;
    [[nodiscard]] bool applyFilePathValue(SettingsFilePathBinding binding,
                                          const QString& value) override;
    [[nodiscard]] QString filePathStatus(SettingsFilePathBinding binding) const override;
    [[nodiscard]] bool filePathStatusError(SettingsFilePathBinding binding) const override;
    void reloadFilePathValue(SettingsFilePathBinding binding) override;
    [[nodiscard]] QString directoryPathValue(SettingsDirectoryPathBinding binding) const override;
    [[nodiscard]] bool applyDirectoryPathValue(SettingsDirectoryPathBinding binding,
                                               const QString& value) override;
    [[nodiscard]] QString textValue(SettingsTextBinding binding) const override;
    [[nodiscard]] bool applyTextValue(SettingsTextBinding binding, const QString& value) override;
    [[nodiscard]] storage::ScreenshotToolbarLayout
    toolbarLayout(storage::ScreenshotToolbarLayoutKind kind) const override;
    [[nodiscard]] bool applyToolbarLayout(storage::ScreenshotToolbarLayoutKind kind,
                                          const storage::ScreenshotToolbarLayout& layout) override;
    [[nodiscard]] storage::RadialMenuLayout radialMenuLayout() const override;
    [[nodiscard]] bool applyRadialMenuLayout(const storage::RadialMenuLayout& layout) override;
    [[nodiscard]] GlobalShortcutRegistrationState
    shortcutState(GlobalShortcutAction action) const override;
    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(GlobalShortcutAction action,
                     const shortcuts::ShortcutBinding& shortcut) const override;
    [[nodiscard]] bool applyShortcuts(GlobalShortcutAction action,
                                      const shortcuts::ShortcutBindingList& shortcuts) override;
    [[nodiscard]] shortcuts::ShortcutBindingList
    localShortcuts(shortcuts::LocalShortcutCategory scope,
                   const QString& shortcutId) const override;
    [[nodiscard]] GlobalShortcutValidationResult
    validateLocalShortcut(shortcuts::LocalShortcutCategory scope, const QString& shortcutId,
                          const shortcuts::ShortcutBinding& shortcut) const override;
    [[nodiscard]] bool
    applyLocalShortcuts(shortcuts::LocalShortcutCategory scope, const QString& shortcutId,
                        const shortcuts::ShortcutBindingList& shortcuts) override;
    [[nodiscard]] bool applyShortcutTransfer(const QString& targetKey,
                                             const ShortcutEdit& edit) override;
    [[nodiscard]] bool
    applyContextMenuShortcutBatch(const QMap<QString, QJsonValue>& changes) override;
    [[nodiscard]] quint64 suspendGlobalShortcuts() override;
    void resumeGlobalShortcuts(quint64 handle) override;
    [[nodiscard]] SettingsGlobalMouseCombination
    globalMouseCombination(SettingsGlobalMouseAction action) const override;
    [[nodiscard]] bool
    applyGlobalMouseCombination(SettingsGlobalMouseAction action,
                                const SettingsGlobalMouseCombination& combination) override;
    [[nodiscard]] SettingsActionState actionState(SettingsActionBinding binding) const override;
    [[nodiscard]] bool triggerAction(SettingsActionBinding binding, const QString& filePath = {},
                                     bool includeToolbarStyles = false) override;
    [[nodiscard]] QStringList specificApps() const override;
    [[nodiscard]] bool applySpecificApps(const QStringList& paths) override;
    [[nodiscard]] CloudUploadSettings cloudUploadSettings() const override;
    bool applyCloudUploadSettings(const CloudUploadSettings& values) override;
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    [[nodiscard]] CustomAiModels customAiModels() const override;
    bool applyCustomAiModels(const CustomAiModels& models) override;
    [[nodiscard]] TextTranslationConfigurations textTranslationConfigurations() const override;
    bool applyTextTranslationConfigurations(const TextTranslationConfigurations& values) override;
#endif

    bool
    importConfigurationSnapshot(const QMap<QString, QJsonValue>& values, int schemaVersion,
                                std::shared_future<storage::StorageResult>* completion = nullptr,
                                const QSet<QString>* explicitlyImported = nullptr) override;
    [[nodiscard]] storage::StorageStatus storageStatus() const override;
    void refreshPlatformSettings() override;
    QString fieldError(const QString& fieldId) const override;
    bool fieldUsesStorageErrors(const QString& fieldId) const override;
    void refreshStorageStatus() override;
    storage::StorageResult changeStorageDirectory(const QString& directory, bool migrate) override;
    void refreshStorageStatusIfStale() override;
    [[nodiscard]] SettingsResetResult resetSectionWithResults(SettingsSectionReset reset) override;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void observeAppearanceChanges();
    void connectSkinControllerIfNeeded();
    [[nodiscard]] bool applyContextMenuSettings(
        const QMap<QString, QJsonValue>& changes,
        storage::ConfigurationWriteOrigin origin = storage::ConfigurationWriteOrigin::Explicit,
        const QSet<QString>* imported = nullptr);
    [[nodiscard]] platform::windows::AdministratorResult
    applyStartupSettings(bool enabled, bool elevated, bool reportError = true,
                         bool restartOnElevation = false);

    ::snow_shot::presentation::GlobalShortcutManager& m_shortcutManager;
    AppPermissionService* m_permissions = nullptr;
    GlobalMouseManager* m_mouseManager = nullptr;
    platform::macos::LoginItemService* m_loginItems = nullptr;
    std::unique_ptr<platform::windows::ShellContextMenuRegistration> m_defaultShellContextMenu;
    [[maybe_unused]] platform::windows::ShellContextMenuRegistration* m_shellContextMenu = nullptr;
    std::function<platform::windows::AdministratorResult(bool, bool)> m_startupSettingsApply;
    QPointer<MainWindowSkinController> m_skinController;
    QMetaObject::Connection m_skinStatusConnection;
    bool m_exportLogsBusy = false;
    bool m_configurationBusy = false;
    RecordingMicrophoneProvider m_microphoneProvider = nullptr;
    QVector<SettingsRuntimeOption> m_microphoneOptions;
    enum class MicrophoneScan { Idle, Loading, Failed };
    MicrophoneScan m_microphoneScan = MicrophoneScan::Idle;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    QPointer<translation::TranslationService> m_translationService;
#endif
};

} // namespace settings
} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSBACKEND_H
