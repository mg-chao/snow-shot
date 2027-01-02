#ifndef SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSRUNTIMESESSION_H
#define SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSRUNTIMESESSION_H

#include "snow_shot/clouduploadconfiguration.h"
#include "snow_shot/presentation/settings/settingsregistry.h"
#include "snow_shot/presentation/shortcutremovalconflict.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/presentation/settings/settingsbackend.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QVariant>

#include <optional>
#include <type_traits>

namespace snow_shot::presentation::settings {

enum class SettingsWritePhase {
    Clean,
    Pending,
    Failed,
    Rejected,
};

struct SettingsFieldState {
    QVariant acceptedValue;
    QVariant draftValue;
    bool dirty = false;
    bool enabled = true;
    bool visible = true;
    bool busy = false;
    bool conflicted = false;
    SettingsWritePhase phase = SettingsWritePhase::Clean;
    QString error;
    quint64 revision = 0;

    friend bool operator==(const SettingsFieldState& first, const SettingsFieldState& second) {
        return first.acceptedValue == second.acceptedValue &&
               first.draftValue == second.draftValue && first.dirty == second.dirty &&
               first.enabled == second.enabled && first.visible == second.visible &&
               first.busy == second.busy && first.conflicted == second.conflicted &&
               first.phase == second.phase && first.error == second.error &&
               first.revision == second.revision;
    }
    friend bool operator!=(const SettingsFieldState& first, const SettingsFieldState& second) {
        return !(first == second);
    }
};

struct SettingsOptions {
    QVector<SettingsRuntimeOption> values;
    bool loading = false;
    QString error;
};

struct SettingsCommandState {
    bool enabled = false;
    bool busy = false;
    QString error;
};

struct CloudSettingsSyncState {
    bool signedIn = false;
    bool enabled = false;
    QDateTime lastSuccessfulSync;

    friend bool operator==(const CloudSettingsSyncState&, const CloudSettingsSyncState&) = default;
};

class SettingsRuntimeSession final : public QObject {
    Q_OBJECT

  public:
    SettingsRuntimeSession(const SettingsRegistry& registry, SettingsBackend& backend,
                           QObject* parent = nullptr);
    ~SettingsRuntimeSession() override = default;

    [[nodiscard]] const SettingsRegistry& registry() const;
    [[nodiscard]] SettingsFieldState state(const QString& fieldId) const;
    [[nodiscard]] SettingsOptions options(const QString& fieldId) const;
    [[nodiscard]] bool hasDirtyFields() const;
    [[nodiscard]] bool hasPendingWrites() const;
    [[nodiscard]] QStringList dirtyFieldIds() const;

    // Immediate reactive write API.  A rejected/failed write intentionally
    // keeps the attempted draft visible so the UI can offer retry or discard.
    bool submitDraft(const QString& fieldId, const QVariant& value);
    [[nodiscard]] mouse::Bindings mouseBindings() const {
        return m_backend.mouseBindings();
    }
    bool submitExplicitDraft(const QString& fieldId, const QVariant& value);
    [[nodiscard]] bool applyContextMenuShortcutBatch(const QMap<QString, QJsonValue>& changes);
    bool retry(const QString& fieldId);
    bool discard(const QString& fieldId);
    bool reset(SettingsSectionReset reset, QStringList* displacedFieldIds = nullptr);
    void refreshField(const QString& fieldId);
    void refreshAll();

    // Typed convenience methods translate catalog bindings to the registry's
    // stable field IDs. Widgets never receive the backend and therefore cannot
    // bypass the session's draft, validation, or conflict state.
    [[nodiscard]] QVariant selectValue(SettingsSelectBinding binding) const;
    [[nodiscard]] QVector<SettingsRuntimeOption>
    dynamicSelectOptions(SettingsSelectBinding binding) const;
    void requestFontOptions();
    void requestSelectOptions(SettingsSelectBinding binding) {
        m_backend.requestSelectOptions(binding);
    }
    [[nodiscard]] bool applySelectValue(SettingsSelectBinding binding, const QVariant& value);
    [[nodiscard]] bool switchValue(SettingsSwitchBinding binding) const;
    [[nodiscard]] bool switchEnabled(SettingsSwitchBinding binding) const;
    QString switchHint(SettingsSwitchBinding binding) const;
    [[nodiscard]] bool applySwitchValue(SettingsSwitchBinding binding, bool value);
    [[nodiscard]] QVariantList multiSelectValue(SettingsMultiSelectBinding binding) const;
    [[nodiscard]] bool applyMultiSelectValue(SettingsMultiSelectBinding binding,
                                             const QVariantList& value);
    [[nodiscard]] int integerValue(SettingsIntegerBinding binding) const;
    [[nodiscard]] bool applyIntegerValue(SettingsIntegerBinding binding, int value);
    [[nodiscard]] int sliderValue(SettingsSliderBinding binding) const;
    [[nodiscard]] bool applySliderValue(SettingsSliderBinding binding, int value);
    [[nodiscard]] QColor colorValue(SettingsColorBinding binding) const;
    [[nodiscard]] bool applyColorValue(SettingsColorBinding binding, const QColor& value);
    [[nodiscard]] QVector<QColor> colorPaletteValue(SettingsColorPaletteBinding binding) const;
    [[nodiscard]] bool applyColorPaletteValue(SettingsColorPaletteBinding binding,
                                              const QVector<QColor>& value);
    [[nodiscard]] QVariant radioValue(SettingsRadioBinding binding) const;
    [[nodiscard]] bool applyRadioValue(SettingsRadioBinding binding, const QVariant& value);
    [[nodiscard]] QString filePathValue(SettingsFilePathBinding binding) const;
    [[nodiscard]] bool applyFilePathValue(SettingsFilePathBinding binding, const QString& value);
    [[nodiscard]] QString filePathStatus(SettingsFilePathBinding binding) const;
    [[nodiscard]] bool filePathStatusError(SettingsFilePathBinding binding) const;
    [[nodiscard]] QString directoryPathValue(SettingsDirectoryPathBinding binding) const;
    [[nodiscard]] bool applyDirectoryPathValue(SettingsDirectoryPathBinding binding,
                                               const QString& value);
    [[nodiscard]] QString textValue(SettingsTextBinding binding) const;
    [[nodiscard]] bool applyTextValue(SettingsTextBinding binding, const QString& value);
    [[nodiscard]] storage::ScreenshotToolbarLayout
    toolbarLayout(storage::ScreenshotToolbarLayoutKind kind) const;
    [[nodiscard]] bool applyToolbarLayout(storage::ScreenshotToolbarLayoutKind kind,
                                          const storage::ScreenshotToolbarLayout& layout);
    [[nodiscard]] GlobalShortcutRegistrationState shortcutState(GlobalShortcutAction action) const;
    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(GlobalShortcutAction action, const shortcuts::ShortcutBinding& shortcut) const;
    [[nodiscard]] bool commitShortcutEdit(const QString& fieldId, const ShortcutEdit& edit);
    [[nodiscard]] bool applyShortcuts(GlobalShortcutAction action,
                                      const shortcuts::ShortcutBindingList& shortcuts);
    [[nodiscard]] shortcuts::ShortcutBindingList
    localShortcuts(shortcuts::LocalShortcutCategory scope, const QString& shortcutId) const;
    [[nodiscard]] GlobalShortcutValidationResult
    validateLocalShortcut(shortcuts::LocalShortcutCategory scope, const QString& shortcutId,
                          const shortcuts::ShortcutBinding& shortcut) const;
    [[nodiscard]] std::optional<ShortcutRemovalConflict>
    localShortcutRemovalConflict(const QString& key,
                                 const shortcuts::ShortcutBindingList& next) const;
    [[nodiscard]] bool applyLocalShortcuts(shortcuts::LocalShortcutCategory scope,
                                           const QString& shortcutId,
                                           const shortcuts::ShortcutBindingList& shortcuts);
    [[nodiscard]] quint64 suspendGlobalShortcuts();
    void resumeGlobalShortcuts(quint64 handle);
    [[nodiscard]] SettingsGlobalMouseCombination
    globalMouseCombination(SettingsGlobalMouseAction action) const;
    [[nodiscard]] bool
    applyGlobalMouseCombination(SettingsGlobalMouseAction action,
                                const SettingsGlobalMouseCombination& combination);
    [[nodiscard]] const SettingsFieldDescriptor*
    globalMouseCombinationOwner(SettingsGlobalMouseAction action,
                                const SettingsGlobalMouseCombination& combination) const;
    [[nodiscard]] const SettingsFieldDescriptor*
    shortcutConflictField(const ShortcutConflictOwner& owner) const;
    [[nodiscard]] bool clearBinding(const QString& fieldId,
                                    const shortcuts::ShortcutBinding& shortcut = {});
    [[nodiscard]] bool
    globalMouseCombinationAvailable(SettingsGlobalMouseAction action,
                                    const SettingsGlobalMouseCombination& combination) const;
    [[nodiscard]] SettingsActionState actionState(SettingsActionBinding binding) const;
    [[nodiscard]] bool triggerAction(SettingsActionBinding binding, const QString& filePath = {},
                                     bool includeToolbarStyles = false);
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
    [[nodiscard]] CustomAiModels customAiModels() const;
    bool applyCustomAiModels(const CustomAiModels& models);
    [[nodiscard]] TextTranslationConfigurations textTranslationConfigurations() const;
    bool applyTextTranslationConfigurations(const TextTranslationConfigurations& values);
#endif
    [[nodiscard]] CloudUploadSettings cloudUploadSettings() const;
    bool applyCloudUploadSettings(const CloudUploadSettings& values);
    bool
    importConfigurationSnapshot(const QMap<QString, QJsonValue>& values, int schemaVersion,
                                std::shared_future<storage::StorageResult>* completion = nullptr,
                                const QSet<QString>* explicitlyImported = nullptr) {
        const bool result = m_backend.importConfigurationSnapshot(values, schemaVersion, completion,
                                                                  explicitlyImported);
        refreshAll();
        return result;
    }
    [[nodiscard]] storage::StorageStatus storageStatus() const;
    void refreshPlatformSettings();
    void refreshStorageStatus();
    storage::StorageResult changeStorageDirectory(const QString& directory, bool migrate) {
        return m_backend.changeStorageDirectory(directory, migrate);
    }
    void refreshStorageStatusIfStale();
    [[nodiscard]] const CloudSettingsSyncState& cloudSettingsSyncState() const;
    void setCloudSettingsSyncState(CloudSettingsSyncState state);

    AppPermissionService* appPermissions() const {
        return m_backend.appPermissions();
    }

    GlobalMousePermissionState globalMousePermissionState() const {
        return m_backend.globalMousePermissionState();
    }
    void requestGlobalMousePermission() {
        m_backend.requestGlobalMousePermission();
    }
    void openGlobalMousePermissionSettings() {
        m_backend.openGlobalMousePermissionSettings();
    }
    void refreshGlobalMousePermission() {
        m_backend.refreshGlobalMousePermission();
    }

  signals:
    void directoryChangeProgress(const snow_shot::storage::StorageDirectoryProgress& progress);
    void directoryChangeFinished(const snow_shot::storage::StorageDirectoryChangeResult& result);
    void globalMousePermissionChanged();
    void operationMessage(const QString& message, bool warning);
    void fieldChanged(const QString& fieldId,
                      const snow_shot::presentation::settings::SettingsFieldState& state);
    // An accepted reset also invalidates editor previews when the draft value is unchanged.
    void fieldReset(const QString& fieldId);
    void optionsChanged(const QString& fieldId,
                        const snow_shot::presentation::settings::SettingsOptions& options);
    void commandStateChanged(snow_shot::presentation::settings::SettingsCommandKind commandKind,
                             const snow_shot::presentation::settings::SettingsCommandState& state);
    void storageStateChanged(const snow_shot::storage::StorageStatus& status);
    void cloudSettingsSyncStateChanged();
    void cloudSettingsSyncEnabledRequested(bool enabled);
    void cloudSettingsSyncRequested();
    void cloudSettingsSyncCheckRequested();
    void actionFinished(snow_shot::presentation::settings::SettingsActionBinding action,
                        bool success, const QString& error);
    void
    shortcutStateChanged(snow_shot::presentation::GlobalShortcutAction action,
                         const snow_shot::presentation::GlobalShortcutRegistrationState& state);
    void auxiliaryIntegerChanged(snow_shot::presentation::settings::SettingsIntegerBinding binding,
                                 int value);
    void filePathStatusChanged(snow_shot::presentation::settings::SettingsFilePathBinding binding);
    void refreshed();

  private:
    [[nodiscard]] const shortcuts::LocalShortcutIndex& draftShortcutIndex() const;

    struct FilePathStatus {
        QString text;
        bool error = false;
    };

    struct PendingWrite {
        QVariant target;
        QVariant baseline;
        quint64 revision = 0;
        QString fieldError;
        QString configurationError;
        QString historyError;
    };

    struct RetiredWrite {
        QVariant target;
        quint64 revision = 0;
        bool completionObserved = false;
    };

    const SettingsFieldDescriptor* descriptorFor(const QString& fieldId) const;
    const SettingsFieldDescriptor* descriptorForSelect(SettingsSelectBinding binding) const;
    const SettingsFieldDescriptor* descriptorForSwitch(SettingsSwitchBinding binding) const;
    const SettingsFieldDescriptor* descriptorForInteger(SettingsIntegerBinding binding) const;
    const SettingsFieldDescriptor* descriptorForMulti(SettingsMultiSelectBinding binding) const;
    const SettingsFieldDescriptor* descriptorForSlider(SettingsSliderBinding binding) const;
    const SettingsFieldDescriptor* descriptorForColor(SettingsColorBinding binding) const;
    const SettingsFieldDescriptor*
    descriptorForColorPalette(SettingsColorPaletteBinding binding) const;
    const SettingsFieldDescriptor* descriptorForRadio(SettingsRadioBinding binding) const;
    const SettingsFieldDescriptor* descriptorForFile(SettingsFilePathBinding binding) const;
    const SettingsFieldDescriptor*
    descriptorForDirectory(SettingsDirectoryPathBinding binding) const;
    const SettingsFieldDescriptor* descriptorForText(SettingsTextBinding binding) const;
    const SettingsFieldDescriptor* descriptorForShortcut(GlobalShortcutAction action) const;
    const SettingsFieldDescriptor* descriptorForLocal(shortcuts::LocalShortcutCategory scope,
                                                      const QString& shortcutId) const;
    const SettingsFieldDescriptor*
    descriptorForGlobalMouseAction(SettingsGlobalMouseAction action) const;
    const SettingsFieldDescriptor* descriptorForAction(SettingsActionBinding binding) const;
    const SettingsFieldDescriptor* descriptorForCustom(SettingsCustomRenderer renderer) const;

    [[nodiscard]] QVariant readValue(const SettingsFieldDescriptor& descriptor) const;
    [[nodiscard]] bool writeValue(const SettingsFieldDescriptor& descriptor, const QVariant& value);
    [[nodiscard]] bool isPending(const SettingsFieldDescriptor& descriptor) const;
    [[nodiscard]] QString writeError(const SettingsFieldDescriptor& descriptor) const;
    [[nodiscard]] bool valuesEqual(const SettingsFieldDescriptor& descriptor, const QVariant& first,
                                   const QVariant& second) const;
    [[nodiscard]] bool isReadOnly(const SettingsFieldDescriptor& descriptor) const;
    bool submitDraftInternal(const QString& fieldId, const QVariant& value, bool forceWrite);
    void refreshOptions(const SettingsFieldDescriptor& descriptor);
    void refreshCommandStates();
    [[nodiscard]] SettingsOptions buildOptions(const SettingsFieldDescriptor& descriptor) const;
    [[nodiscard]] QString backendError(const SettingsFieldDescriptor& descriptor) const;
    [[nodiscard]] bool operationErrorChanged(const SettingsFieldDescriptor& descriptor,
                                             const PendingWrite& operation) const;
    [[nodiscard]] bool matchesValue(const SettingsFieldDescriptor& descriptor,
                                    const QVariant& first, const QVariant& second) const;
    void retireWrite(const QString& fieldId, const PendingWrite& write);
    void forgetRetiredTarget(const SettingsFieldDescriptor& descriptor, const QVariant& target);
    [[nodiscard]] bool suppressRetiredCompletion(const SettingsFieldDescriptor& descriptor,
                                                 const QVariant& external, bool backendPending,
                                                 const PendingWrite* activeWrite);
    void refreshField(const QString& fieldId, std::optional<quint64> expectedRevision);
    void refreshAuxiliaryInteger(SettingsIntegerBinding binding);
    void refreshFilePathStatus(SettingsFilePathBinding binding);
    void updateState(const QString& fieldId, const SettingsFieldState& next);

    const SettingsRegistry& m_registry;
    SettingsBackend& m_backend;
    QHash<QString, SettingsFieldState> m_states;
    mutable std::optional<shortcuts::LocalShortcutIndex> m_draftShortcuts;
    QHash<QString, PendingWrite> m_pendingWrites;
    // Reset operations have no user draft, but asynchronous providers still
    // need revision/error tracking distinct from ordinary field writes.
    QHash<QString, PendingWrite> m_pendingResets;
    QHash<QString, QVector<RetiredWrite>> m_retiredWrites;
    bool m_fontOptionsLoaded = false;
    QVector<SettingsRuntimeOption> m_fontOptions;
    mutable QHash<QString, SettingsOptions> m_optionsCache;
    QHash<int, SettingsCommandState> m_commandStateCache;
    QHash<int, int> m_auxiliaryIntegerValues;
    QHash<int, FilePathStatus> m_filePathStatuses;
    storage::StorageStatus m_lastStorageStatus;
    CloudSettingsSyncState m_cloudSettingsSyncState;
    bool m_hasStorageStatus = false;
    bool m_refreshPending = false;
};

} // namespace snow_shot::presentation::settings

Q_DECLARE_METATYPE(snow_shot::presentation::settings::SettingsWritePhase)
Q_DECLARE_METATYPE(snow_shot::presentation::settings::SettingsFieldState)
Q_DECLARE_METATYPE(snow_shot::presentation::settings::SettingsOptions)
Q_DECLARE_METATYPE(snow_shot::presentation::settings::SettingsCommandState)

#endif // SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSRUNTIMESESSION_H
