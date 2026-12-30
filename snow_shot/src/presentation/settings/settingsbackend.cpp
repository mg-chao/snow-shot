#include "snow_shot/app/distribution.h"
#include "snow_shot/presentation/globalmousemanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/app/edition.h"
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
#include "snow_shot/translation/translationservice.h"
#include "snow_shot/translation/translationlanguages.h"
#endif
#include "snow_shot/presentation/fontfamilies.h"
#include "snow_shot/presentation/settings/settingsregistry.h"
#include "snow_shot/presentation/settings/applicationpriority.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/platform/windows/autostartregistration.h"
#ifdef Q_OS_WIN
#include "snow_shot/platform/windows/processpowerqos.h"
#endif
#ifdef Q_OS_MACOS
#include "snow_shot/platform/macos/loginitemservice.h"
#include <QGuiApplication>
#endif
#include "snow_shot/platform/windows/administratorlaunch.h"

#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/mainwindowskincontroller.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationarchive.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/localshortcutconfiguration.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/windowmemorysettings.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"
#include "snow_shot/shortcuts/menuaccesskey.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QMimeData>
#include <QPalette>
#include <QTimer>
#include <QtConcurrentRun>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <optional>

namespace snow_shot::presentation::settings {
namespace {
const QString kContextMenuModeKey = QStringLiteral("system/context_menu_mode");
const QString kContextMenuOptionsKey = QStringLiteral("system/context_menu_options");
const QString kContextMenuMergeKey = QStringLiteral("system/context_menu_merge");
const QString kMenuShortcutPrefix = QStringLiteral("context_menu_shortcuts/");

#ifdef Q_OS_WIN
const QString kPowerQoSKey = QStringLiteral("system/power_qos");

QStringList menuSettingKeys() {
    QStringList keys{kContextMenuModeKey, kContextMenuOptionsKey, kContextMenuMergeKey};
    for (const auto id : platform::windows::shellActionIds)
        keys.append(kMenuShortcutPrefix + QString::fromLatin1(id));
    return keys;
}
#endif

// Poll only readiness on the GUI thread. Waiting in a pool worker would make shutdown wait
// for the same unbounded native call that we moved out of the GUI event loop.
template <typename Result, typename Completion>
void observeCompletion(QObject* context, std::shared_future<Result> future, Completion completion) {
    auto* timer = new QTimer(context);
    timer->setInterval(16);
    const auto check = [timer, future = std::move(future), completion = std::move(completion)] {
        if (!timer->isActive() ||
            future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return;
        timer->stop();
        timer->deleteLater();
        completion(future.get());
    };
    QObject::connect(timer, &QTimer::timeout, timer, check);
    timer->start();
    QMetaObject::invokeMethod(timer, check, Qt::QueuedConnection);
}

std::shared_future<storage::StorageResult>
importCompletion(QObject* context, storage::StorageResult initialResult,
                 std::shared_future<platform::macos::LoginItemResult> login,
                 std::shared_future<storage::StorageResult> history) {
    if (!login.valid() && !history.valid()) {
        if (initialResult.error.isEmpty())
            return {};
        std::promise<storage::StorageResult> completion;
        completion.set_value(std::move(initialResult));
        return completion.get_future().share();
    }
    struct State {
        std::promise<storage::StorageResult> promise;
        int remaining = 0;
        bool finished = false;
        storage::StorageResult result = storage::StorageResult::ok();
        void complete(const storage::StorageResult& part) {
            if (finished)
                return;
            if (!part.success && result.error.isEmpty())
                result = part;
            if (--remaining == 0) {
                finished = true;
                promise.set_value(result);
            }
        }
    };
    auto state = std::make_shared<State>();
    state->remaining = int(login.valid()) + int(history.valid());
    state->result = std::move(initialResult);
    const auto future = state->promise.get_future().share();
    const auto lifetime = QObject::connect(context, &QObject::destroyed, [state] {
        if (!state->finished) {
            state->finished = true;
            state->promise.set_value(storage::StorageResult::failure({}));
        }
    });
    const auto complete = [state, lifetime](const storage::StorageResult& result) {
        state->complete(result);
        if (state->finished)
            QObject::disconnect(lifetime);
    };
    if (login.valid())
        observeCompletion(context, std::move(login),
                          [complete](const platform::macos::LoginItemResult& result) {
                              complete({result.success, result.error});
                          });
    if (history.valid())
        observeCompletion(context, std::move(history), complete);
    return future;
}

std::optional<SkinSurface> skinSurfaceForFilePath(SettingsFilePathBinding binding) {
    switch (binding) {
    case SettingsFilePathBinding::SkinPath:
        return SkinSurface::MainWindow;
    case SettingsFilePathBinding::ToolbarSkinPath:
        return SkinSurface::Toolbar;
    case SettingsFilePathBinding::TrayMenuSkinPath:
        return SkinSurface::TrayMenu;
    case SettingsFilePathBinding::TrayCustomIcon:
    case SettingsFilePathBinding::TrayDarkCustomIcon:
        return std::nullopt;
    }
    return std::nullopt;
}

QString themeModeValue(styles::ThemeMode mode) {
    switch (mode) {
    case styles::ThemeMode::Light:
        return QStringLiteral("light");
    case styles::ThemeMode::Dark:
        return QStringLiteral("dark");
    case styles::ThemeMode::FollowSystem:
    default:
        return QStringLiteral("system");
    }
}

styles::ThemeMode themeModeForValue(const QVariant& value) {
    const QString key = value.toString();
    if (key == QStringLiteral("light")) {
        return styles::ThemeMode::Light;
    }
    if (key == QStringLiteral("dark")) {
        return styles::ThemeMode::Dark;
    }
    return styles::ThemeMode::FollowSystem;
}

QMap<QString, QJsonValue> sectionDefaults(SettingsSectionReset reset) {
    QMap<QString, QJsonValue> defaults;
    const auto& registry = builtInSettingsRegistry();
    for (int fieldIndex : registry.fieldsForReset(reset)) {
        const auto& field = registry.fields().at(fieldIndex);
        defaults.insert(field.configurationKey, field.defaultValue);
    }
    return defaults;
}

bool resetAvailableConfigurationValues(QMap<QString, QJsonValue> values) {
    for (auto it = values.begin(); it != values.end();) {
        if (!storage::ConfigurationSchema::contains(it.key()))
            it = values.erase(it);
        else
            ++it;
    }
    return storage::ApplicationStorage::instance().configuration().setValues(
        values, storage::ConfigurationWriteOrigin::Reset);
}

QString configurationExportDirectory() {
    return QDir(storage::ApplicationStorage::instance().configurationDirectory())
        .filePath(QStringLiteral("exports/configuration"));
}

// The clipboard keeps a reference to the newest export, so only older
// siblings are removed and a small history of archives is retained.
void pruneConfigurationExports(const QString& directory, const QString& currentArchive) {
    QFileInfoList archives =
        QDir(directory).entryInfoList({QStringLiteral("snow-shot-configuration-*.zip")},
                                      QDir::Files | QDir::Hidden | QDir::System);
    std::sort(archives.begin(), archives.end(),
              [](const QFileInfo& first, const QFileInfo& second) {
                  return first.lastModified() > second.lastModified();
              });
    constexpr int kKeptConfigurationExports = 8;
    for (int index = kKeptConfigurationExports; index < archives.size(); ++index) {
        const QString path = archives.at(index).absoluteFilePath();
        if (path != currentArchive) {
            QFile::remove(path);
        }
    }
}

SettingsGlobalMouseCombination globalMouseCombinationFromJson(const QJsonValue& value) {
    const QJsonObject object = value.toObject();
    return {object.value(QStringLiteral("activation_key")).toVariant().toStringList(),
            object.value(QStringLiteral("mouse_button")).toString()};
}

QJsonObject globalMouseCombinationToJson(const SettingsGlobalMouseCombination& combination) {
    if (combination.isUnset()) {
        return {};
    }
    const QStringList keys = combination.sortedActivationKeys();
    return {{QStringLiteral("activation_key"), keys.size() == 1
                                                   ? QJsonValue(keys.front())
                                                   : QJsonValue(QJsonArray::fromStringList(keys))},
            {QStringLiteral("mouse_button"), combination.mouseButton}};
}

storage::CaptureHistoryPolicy defaultHistoryPolicy() {
    storage::CaptureHistoryPolicy policy;
    policy.keepPermanently = storage::ConfigurationSchema::defaultValue(
                                 QStringLiteral("capture_history/keep_permanently"))
                                 .toBool();
    policy.retentionDays =
        storage::ConfigurationSchema::defaultValue(QStringLiteral("capture_history/retention_days"))
            .toInt();
    policy.maxEntries =
        storage::ConfigurationSchema::defaultValue(QStringLiteral("capture_history/max_entries"))
            .toInt();
    policy.maxDiskMiB =
        storage::ConfigurationSchema::defaultValue(QStringLiteral("capture_history/max_disk_mib"))
            .toInt();
    return policy;
}

platform::windows::AdministratorResult applyNativeStartupSettings(
    bool enabled, bool elevated, platform::macos::LoginItemService* loginItems,
    platform::macos::LoginItemService::Completion completion, bool restartOnElevation) {
    if (app::distribution::isStoreManaged())
        elevated = false;
#ifdef Q_OS_MACOS
    Q_UNUSED(elevated);
    Q_UNUSED(restartOnElevation);
    const auto result = loginItems->setEnabled(enabled, std::move(completion));
    platform::windows::AdministratorResult converted;
    converted.success = result.success;
    converted.error = result.error;
    return converted;
#else
    Q_UNUSED(loginItems);
    Q_UNUSED(completion);
    using namespace platform::windows;
    auto& applicationStorage = storage::ApplicationStorage::instance();
    auto& configuration = applicationStorage.configuration();
    const bool oldEnabled = storage::SystemSettings().autoStartAtBoot();
    const bool oldElevated = storage::SystemSettings().launchAsAdministrator();
    const auto save = [&](bool start, bool admin) {
        return configuration.setValues(
                   {{QStringLiteral("system/auto_start_at_boot"), start},
                    {QStringLiteral("system/launch_as_administrator"), admin}}) &&
               configuration.flushNow().success;
    };
    std::function<bool()> flushBeforeRestart;
    if (restartOnElevation)
        flushBeforeRestart = [&applicationStorage] {
            return applicationStorage.flushNow().success;
        };
    const auto result = changeStartupMode(
        !enabled   ? StartupMode::Off
        : elevated ? StartupMode::ElevatedTask
                   : StartupMode::Registry,
        [&] { return save(enabled, enabled && elevated); }, flushBeforeRestart);
    const auto observed = result.success ? std::optional<StartupMode>() : observedStartupMode();
    const bool restoredEnabled = observed ? *observed != StartupMode::Off : oldEnabled;
    const bool restoredElevated = observed ? *observed == StartupMode::ElevatedTask : oldElevated;
    if (!result.success && !save(restoredEnabled, restoredElevated)) {
        auto failed = result;
        failed.error += QCoreApplication::translate(
            "AdministratorLaunch", " Settings recovery failed. Retry before closing Snow Shot");
        return failed;
    }
    return result;
#endif
}

} // namespace

BuiltInSettingsBackend::BuiltInSettingsBackend(
    ::snow_shot::presentation::GlobalShortcutManager& shortcutManager, QObject* parent,
    GlobalMouseManager* mouseManager, AppPermissionService* permissions,
    platform::macos::LoginItemService* loginItems,
    platform::windows::ShellContextMenuRegistration* shellContextMenu,
    std::function<platform::windows::AdministratorResult(bool, bool)> startupSettingsApply)
    : SettingsBackend(parent), m_shortcutManager(shortcutManager), m_permissions(permissions),
      m_mouseManager(mouseManager), m_loginItems(loginItems), m_shellContextMenu(shellContextMenu),
      m_startupSettingsApply(std::move(startupSettingsApply)) {
#ifdef Q_OS_WIN
    if (!m_shellContextMenu) {
        m_defaultShellContextMenu =
            std::make_unique<platform::windows::ShellContextMenuRegistration>();
        m_shellContextMenu = m_defaultShellContextMenu.get();
    }
#endif
#ifdef Q_OS_MACOS
    if (!m_loginItems)
        m_loginItems = &platform::macos::loginItemService();
    connect(m_loginItems, &platform::macos::LoginItemService::changed, this,
            &SettingsBackend::synchronized);
    connect(qApp, &QGuiApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
                if (state == Qt::ApplicationActive)
                    refreshPlatformSettings();
            });
#endif
    if (m_mouseManager)
        connect(m_mouseManager, &GlobalMouseManager::permissionStateChanged, this,
                &SettingsBackend::globalMousePermissionChanged);
    if (app::distribution::isStoreManaged())
        connect(qApp, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState state) {
                    if (state == Qt::ApplicationActive)
                        emit synchronized();
                });
    observeAppearanceChanges();

    auto& languageManager = LanguageManager::instance();
    connect(&languageManager, &LanguageManager::languageChanged, this,
            [this](const QString&, const QLocale&) {
                refreshPlatformSettings();
                emit synchronized();
            });
    connect(&languageManager, &LanguageManager::languageChangeFailed, this,
            [this](const QString&) { emit synchronized(); });

    connect(&m_shortcutManager, &GlobalShortcutManager::stateChanged, this,
            &SettingsBackend::shortcutStateChanged);

    auto& applicationStorage = storage::ApplicationStorage::instance();
    if (!applicationStorage.isInitialized()) {
        static_cast<void>(applicationStorage.initialize());
    }
    connect(&applicationStorage, &storage::ApplicationStorage::directoryChangeProgress, this,
            &SettingsBackend::directoryChangeProgress);
    connect(&applicationStorage, &storage::ApplicationStorage::directoryChangeFinished, this,
            &SettingsBackend::directoryChangeFinished);
    connect(&applicationStorage, &storage::ApplicationStorage::storageStatusChanged, this,
            [this](const storage::StorageStatus&) { emit synchronized(); });
    connect(&applicationStorage, &storage::ApplicationStorage::captureHistoryClearFinished, this,
            [this](bool, const QString&) { emit synchronized(); });
    connect(&applicationStorage, &storage::ApplicationStorage::smartSelectionModeChanged, this,
            [this](snow_shot::SmartSelectionMode) { emit synchronized(); });
    connect(&applicationStorage.configuration(), &storage::ConfigurationStore::valueChanged, this,
            [this](const QString& key, const QJsonValue& value) {
                // Window state has no settings fields. Avoid refreshing the entire editor.
                if (storage::WindowMemorySettings::ownsKey(key))
                    return;
                if ((key == QStringLiteral("interface/skin_path") ||
                     key == QStringLiteral("interface/toolbar_skin_path") ||
                     key == QStringLiteral("interface/tray_menu_skin_path")) &&
                    !value.toString().isEmpty())
                    connectSkinControllerIfNeeded();
                if (key == QStringLiteral("interface/skin_opacity") && value.toInt(100) > 0)
                    connectSkinControllerIfNeeded();
                emit synchronized();
            });
    connectSkinControllerIfNeeded();
}

void BuiltInSettingsBackend::observeAppearanceChanges() {
    auto& themeManager = styles::ThemeManager::instance();
    connect(&themeManager, &styles::ThemeManager::themeModeChanged, this,
            &SettingsBackend::synchronized);
    connect(&themeManager, &styles::ThemeManager::appFontFamilyChanged, this,
            &SettingsBackend::synchronized);
    connect(&themeManager, &styles::ThemeManager::appFontSizeChanged, this,
            &SettingsBackend::synchronized);
    qApp->installEventFilter(this);
}

bool BuiltInSettingsBackend::eventFilter(QObject* watched, QEvent* event) {
    if (watched == qApp && event->type() == QEvent::ApplicationPaletteChange) {
        // FollowSystem changes the resolved palette without changing the selected theme mode.
        // The runtime session coalesces notifications before reading the final palette.
        emit synchronized();
    }
    return SettingsBackend::eventFilter(watched, event);
}

platform::windows::AdministratorResult
BuiltInSettingsBackend::applyStartupSettings(bool enabled, bool elevated, bool reportError,
                                             bool restartOnElevation) {
    if (app::distribution::isStoreManaged())
        elevated = false;
    platform::macos::LoginItemService::Completion completion;
    if (reportError)
        completion = [guard = QPointer<BuiltInSettingsBackend>(this)](
                         const platform::macos::LoginItemResult& result) {
            if (guard && !result.success)
                emit guard->operationMessage(result.error, false);
        };
    return m_startupSettingsApply
               ? m_startupSettingsApply(enabled, elevated)
               : applyNativeStartupSettings(enabled, elevated, m_loginItems, std::move(completion),
                                            restartOnElevation);
}

void BuiltInSettingsBackend::connectSkinControllerIfNeeded() {
    auto* controller = MainWindowSkinController::existingInstance();
    const storage::InterfaceSettings interfaceSettings;
    if (controller == nullptr && interfaceSettings.skinOpacity() > 0 &&
        (!interfaceSettings.skinPath().isEmpty() ||
         !interfaceSettings.toolbarSkinPath().isEmpty() ||
         !interfaceSettings.trayMenuSkinPath().isEmpty()))
        controller = &MainWindowSkinController::instance();
    if (controller == nullptr || m_skinController == controller)
        return;
    disconnect(m_skinStatusConnection);
    m_skinController = controller;
    m_skinStatusConnection = connect(controller, &MainWindowSkinController::statusChanged, this,
                                     &SettingsBackend::synchronized);
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void BuiltInSettingsBackend::setTranslationService(translation::TranslationService* service) {
    if (m_translationService == service)
        return;
    if (m_translationService != nullptr)
        disconnect(m_translationService, nullptr, this, nullptr);
    m_translationService = service;
    if (service != nullptr) {
        connect(service, &translation::TranslationService::catalogChanged, this,
                &SettingsBackend::synchronized);
        connect(service, &translation::TranslationService::preferencesChanged, this,
                &SettingsBackend::synchronized);
        connect(service, &QObject::destroyed, this, &SettingsBackend::synchronized);
    }
    emit synchronized();
}
#endif

void BuiltInSettingsBackend::requestSelectOptions(SettingsSelectBinding binding) {
    if (binding == SettingsSelectBinding::ScreenRecordingMicrophoneDevice) {
        if (!m_microphoneProvider || m_microphoneScan == MicrophoneScan::Loading)
            return;
        m_microphoneScan = MicrophoneScan::Loading;
        emit selectOptionsChanged(binding);
        // Only the function pointer travels to the worker. Closing the dialog cancels
        // the context-bound continuation without waiting for the native device query.
        QtConcurrent::run(runtime::trackRuntimeWork(m_microphoneProvider))
            .then(this, [this, binding](const RecordingMicrophoneList& devices) {
                if (devices) {
                    m_microphoneOptions.clear();
                    m_microphoneOptions.reserve(devices->size());
                    for (const auto& device : *devices)
                        m_microphoneOptions.append({device.id, device.name});
                }
                m_microphoneScan = devices ? MicrophoneScan::Idle : MicrophoneScan::Failed;
                emit selectOptionsChanged(binding);
            });
        return;
    }
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (binding == SettingsSelectBinding::TranslationService && m_translationService != nullptr)
        m_translationService->refreshModels();
#else
    Q_UNUSED(binding);
#endif
}

bool BuiltInSettingsBackend::selectOptionsLoading(SettingsSelectBinding binding) const {
    if (binding == SettingsSelectBinding::ScreenRecordingMicrophoneDevice)
        return m_microphoneScan == MicrophoneScan::Loading;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    return binding == SettingsSelectBinding::TranslationService &&
           m_translationService != nullptr && m_translationService->loadingModels();
#else
    Q_UNUSED(binding);
    return false;
#endif
}

QString BuiltInSettingsBackend::selectOptionsError(SettingsSelectBinding binding) const {
    if (binding == SettingsSelectBinding::ScreenRecordingMicrophoneDevice &&
        m_microphoneScan == MicrophoneScan::Failed)
        return QCoreApplication::translate(
            "SettingsBackend", "Could not load microphones. Reopen the list to try again");
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (binding == SettingsSelectBinding::TranslationService)
        return m_translationService != nullptr
                   ? m_translationService->errorText()
                   : QCoreApplication::translate("SettingsBackend",
                                                 "Translation service is unavailable");
#else
    Q_UNUSED(binding);
#endif
    return {};
}

bool BuiltInSettingsBackend::selectEnabled(SettingsSelectBinding binding) const {
    if (binding == SettingsSelectBinding::HistoryCompressionLevel)
        return storage::ApplicationStorage::instance().captureHistoryPolicy().mode !=
               storage::CaptureHistoryMode::ResultsOnly;
    if (app::distribution::isStoreManaged() && binding == SettingsSelectBinding::UpdateMode)
        return false;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    return binding != SettingsSelectBinding::TranslationService || m_translationService != nullptr;
#else
    Q_UNUSED(binding);
    return true;
#endif
}

QVariant BuiltInSettingsBackend::selectValue(SettingsSelectBinding binding) const {
    switch (binding) {
    case SettingsSelectBinding::FullscreenWindowFilter:
        return storage::GlobalShortcutSettings().fullscreenWindowFilter();
    case SettingsSelectBinding::TranslationSourceLanguage:
    case SettingsSelectBinding::TranslationPrimaryTargetLanguage:
    case SettingsSelectBinding::TranslationSecondaryTargetLanguage:
    case SettingsSelectBinding::TranslationService:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {
        const auto config = storage::ScreenshotTranslationSettings().configuration();
        const translation::TranslationPreferences preferences =
            m_translationService != nullptr
                ? m_translationService->preferences()
                : translation::TranslationPreferences{
                      config.sourceLanguage,
                      config.targetLanguage.isEmpty()
                          ? translation::defaultTranslationTargetLanguage(
                                LanguageManager::instance().currentLocale())
                          : config.targetLanguage,
                      config.modelId, config.secondaryTargetLanguage,
                      config.languageDetectionConfidenceThreshold};
        if (binding == SettingsSelectBinding::TranslationSourceLanguage)
            return preferences.sourceLanguage;
        if (binding == SettingsSelectBinding::TranslationPrimaryTargetLanguage)
            return preferences.targetLanguage;
        if (binding == SettingsSelectBinding::TranslationSecondaryTargetLanguage)
            return preferences.secondaryTargetLanguage;
        if (m_translationService != nullptr) {
            const int index = translation::translationModelIndex(m_translationService->models(),
                                                                 preferences.modelId);
            if (index >= 0)
                return m_translationService->models()[index].id;
        }
        return preferences.modelId;
    }
#else
        return {};
#endif
    case SettingsSelectBinding::TranslationLayoutProcessing:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().layoutProcessing();
#else
        return {};
#endif
    case SettingsSelectBinding::PinTextFont:
        return storage::PinToScreenSettings().textFontFamily();
    case SettingsSelectBinding::AppFont:
        return styles::ThemeManager::instance().appFontFamily();
    case SettingsSelectBinding::Theme:
        return themeModeValue(styles::ThemeManager::instance().themeMode());
    case SettingsSelectBinding::SkinDisplayMode:
        return storage::InterfaceSettings().skinDisplayMode();
    case SettingsSelectBinding::SkinPosition:
        return storage::InterfaceSettings().skinPosition();
    case SettingsSelectBinding::ToolbarSkinPosition:
        return storage::InterfaceSettings().toolbarSkinPosition();
    case SettingsSelectBinding::TrayMenuSkinPosition:
        return storage::InterfaceSettings().trayMenuSkinPosition();
    case SettingsSelectBinding::Language:
        return LanguageManager::instance().languagePreference();
    case SettingsSelectBinding::ApplicationQoS:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("system/application_qos"))
            .toString();
    case SettingsSelectBinding::MemoryOptimizationPolicy:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("system/memory_optimization_policy"))
            .toString();
    case SettingsSelectBinding::ContextMenuMode:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("system/context_menu_mode"))
            .toString();
    case SettingsSelectBinding::ApplicationPriority: {
        auto& storage = storage::ApplicationStorage::instance();
        if (!storage.isInitialized()) {
            static_cast<void>(storage.initialize());
        }
        return storage.configuration()
            .value(QStringLiteral("system/application_priority"))
            .toString();
    }
    case SettingsSelectBinding::PowerQoS:
#ifdef Q_OS_WIN
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(kPowerQoSKey)
            .toString();
#else
        return {};
#endif
    case SettingsSelectBinding::Proxy:
        return storage::NetworkSettings().proxy();
    case SettingsSelectBinding::UpdateMode:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("updates/mode"))
            .toString();
    case SettingsSelectBinding::OcrModelType:
        return storage::TextRecognitionSettings().modelType();
    case SettingsSelectBinding::OcrTextDetectionProcessing:
        return storage::ApplicationStorage::instance()
                           .configuration()
                           .value(QStringLiteral("text_recognition/text_detection_processing"))
                           .toString() == QStringLiteral("speed_first")
                   ? QStringLiteral("speed_first")
                   : QStringLiteral("accuracy_first");
    case SettingsSelectBinding::ScreenshotApiMode:
        return storage::ScreenshotSettings().apiMode();
    case SettingsSelectBinding::ScreenRecordingApiMode:
        return storage::RecordingSettings().apiMode();
    case SettingsSelectBinding::HistoryRetentionMode:
        return storage::captureHistoryModeId(
            storage::ApplicationStorage::instance().captureHistoryPolicy().mode);
    case SettingsSelectBinding::SmartSelection:
        return smartSelectionModeId(storage::ApplicationStorage::instance().smartSelectionMode());
    case SettingsSelectBinding::WindowElementApi:
        return storage::ScreenshotSettings().windowElementApi();
    case SettingsSelectBinding::ScreenshotToolbarSize:
        return storage::ScreenshotUiSettings().toolbarSize();
    case SettingsSelectBinding::ToolbarTooltipDelay:
        return storage::ScreenshotUiSettings().toolbarTooltipDelay();
    case SettingsSelectBinding::SelectionTransitionAnimation:
        return static_cast<int>(storage::ScreenshotUiSettings().selectionTransitionAnimation());
    case SettingsSelectBinding::OcrFillStyle:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("text_recognition/fill_style"))
            .toString();
    case SettingsSelectBinding::OcrDefaultFormatting:
        return storage::TextRecognitionSettings().defaultFormatting();
    case SettingsSelectBinding::OcrDefaultPunctuation:
        return storage::TextRecognitionSettings().defaultPunctuation();
    case SettingsSelectBinding::ColorPickerDisplayMode:
        return storage::ScreenshotUiSettings().colorPickerDisplayMode();
    case SettingsSelectBinding::ScreenshotOcrAction:
        return storage::ScreenshotSettings().autoExecuteAfterTextRecognition();
    case SettingsSelectBinding::ScreenshotDoubleClickAction:
        return storage::ScreenshotSettings().doubleClickAction();
    case SettingsSelectBinding::ScreenshotMiddleClickAction:
        return storage::ScreenshotSettings().middleMouseButtonAction();
    case SettingsSelectBinding::ScreenshotSelectionResizeMode:
        return storage::ScreenshotSettings().selectionResizeMode();
    case SettingsSelectBinding::ScreenshotHiDpiImageScaling:
        return storage::ScreenshotSettings().hiDpiImageScaling();
    case SettingsSelectBinding::PinDoubleClickAction:
        return storage::PinToScreenSettings().doubleClickAction();
    case SettingsSelectBinding::PinMiddleClickAction:
        return storage::PinToScreenSettings().middleMouseButtonAction();
    case SettingsSelectBinding::PinDuplicateContentAction:
        return storage::PinToScreenSettings().duplicateContentAction();
    case SettingsSelectBinding::PinImageScalingEffect:
        return storage::PinToScreenSettings().imageScalingEffect();
    case SettingsSelectBinding::FloatingToolbarDropBehavior:
        return storage::FloatingToolbarSettings().dropBehavior();
    case SettingsSelectBinding::RadialMenuButtonSize:
        return storage::RadialMenuSettings().buttonSize();
    case SettingsSelectBinding::PinMouseWheelZoomMode:
        return storage::PinToScreenSettings().mouseWheelZoomMode();
    case SettingsSelectBinding::ScreenRecordingMicrophoneDevice:
        return storage::RecordingSettings().microphoneDeviceId();
    case SettingsSelectBinding::ScreenRecordingMicrophoneNoiseReduction:
        return storage::RecordingSettings().microphoneNoiseReduction();
    case SettingsSelectBinding::ScreenRecordingAudioQuality:
        return storage::RecordingSettings().audioQuality();
    case SettingsSelectBinding::ScreenRecordingClarity:
        return storage::RecordingSettings().screenRecordingClarity();
    case SettingsSelectBinding::ScreenRecordingFrameRate:
        return storage::RecordingSettings().frameRate();
    case SettingsSelectBinding::AnimatedImageClarity:
        return storage::RecordingSettings().animatedImageClarity();
    case SettingsSelectBinding::AnimatedImageFrameRate:
        return storage::RecordingSettings().animatedImageFrameRate();
    case SettingsSelectBinding::ScreenRecordingEncoder:
        return storage::RecordingSettings().encoder();
    case SettingsSelectBinding::ScreenRecordingEncodingPreset:
        return storage::RecordingSettings().encodingPreset();
    case SettingsSelectBinding::ScreenRecordingExportEncodingPreset:
        return storage::RecordingSettings().exportEncodingPreset();
    case SettingsSelectBinding::ScreenshotPdfPageSize:
        return storage::ScreenshotSettings().pdfPageSize();
    case SettingsSelectBinding::ScreenshotImageFormat:
        return storage::ScreenshotSettings().imageFormat();
    case SettingsSelectBinding::ScreenshotCompressionLevel:
        return storage::ScreenshotSettings().compressionLevel();
    case SettingsSelectBinding::HistoryCompressionLevel:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("capture_history/compression_level"))
            .toString();
    case SettingsSelectBinding::PinnedHistoryCompressionLevel:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("pinned_history/compression_level"))
            .toString();
    case SettingsSelectBinding::ScreenshotSaveAsFileDialog:
        return storage::ScreenshotSettings().saveAsFileDialog();
    case SettingsSelectBinding::TrayLeftClickAction:
        return storage::TraySettings().leftClickAction();
    case SettingsSelectBinding::TrayMiddleClickAction:
        return storage::TraySettings().middleClickAction();
    }
    return {};
}

QVector<SettingsRuntimeOption>
BuiltInSettingsBackend::dynamicSelectOptions(SettingsSelectBinding binding) const {
    if (binding == SettingsSelectBinding::ScreenRecordingMicrophoneDevice)
        return m_microphoneOptions;
    QVector<SettingsRuntimeOption> result;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (binding == SettingsSelectBinding::TranslationService && m_translationService != nullptr) {
        for (const auto& model : m_translationService->models())
            result.append({model.id, model.name});
        return result;
    }
#endif
    if (binding == SettingsSelectBinding::AppFont ||
        binding == SettingsSelectBinding::PinTextFont) {
        QStringList families = applicationFontFamilies();
        const QString saved = selectValue(binding).toString();
        if (!saved.isEmpty() && !families.contains(saved)) {
            families.append(saved);
            families.sort(Qt::CaseInsensitive);
        }
        result.reserve(families.size());
        for (const QString& family : families) {
            result.push_back({family, family});
        }
        return result;
    }
    if (binding != SettingsSelectBinding::Language) {
        return result;
    }
    const QList<LanguageCatalog> languages = LanguageManager::instance().availableLanguages();
    result.reserve(languages.size());
    for (const LanguageCatalog& language : languages) {
        result.push_back({language.localeName, language.nativeName});
    }
    return result;
}

bool BuiltInSettingsBackend::applySelectValue(SettingsSelectBinding binding,
                                              const QVariant& value) {
    switch (binding) {
    case SettingsSelectBinding::TranslationSourceLanguage:
    case SettingsSelectBinding::TranslationPrimaryTargetLanguage:
    case SettingsSelectBinding::TranslationSecondaryTargetLanguage:
    case SettingsSelectBinding::TranslationService:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    {
        if (m_translationService != nullptr) {
            translation::TranslationPreferenceChanges preferences;
            if (binding == SettingsSelectBinding::TranslationSourceLanguage)
                preferences.sourceLanguage = value.toString();
            else if (binding == SettingsSelectBinding::TranslationPrimaryTargetLanguage)
                preferences.targetLanguage = value.toString();
            else if (binding == SettingsSelectBinding::TranslationSecondaryTargetLanguage)
                preferences.secondaryTargetLanguage = value.toString();
            else
                preferences.modelId = value.toString();
            return m_translationService->savePreferenceChanges(preferences);
        }
        const QString key = binding == SettingsSelectBinding::TranslationSourceLanguage
                                ? QStringLiteral("screenshot_translation/source_language")
                            : binding == SettingsSelectBinding::TranslationPrimaryTargetLanguage
                                ? QStringLiteral("screenshot_translation/target_language")
                            : binding == SettingsSelectBinding::TranslationSecondaryTargetLanguage
                                ? QStringLiteral("screenshot_translation/secondary_target_language")
                                : QStringLiteral("screenshot_translation/model");
        return storage::ApplicationStorage::instance().configuration().setValue(key,
                                                                                value.toString());
    }
#else
        return false;
#endif
    case SettingsSelectBinding::SkinDisplayMode:
        return storage::InterfaceSettings().setSkinDisplayMode(value.toString());
    case SettingsSelectBinding::SkinPosition:
        return storage::InterfaceSettings().setSkinPosition(value.toString());
    case SettingsSelectBinding::ToolbarSkinPosition:
        return storage::InterfaceSettings().setToolbarSkinPosition(value.toString());
    case SettingsSelectBinding::TrayMenuSkinPosition:
        return storage::InterfaceSettings().setTrayMenuSkinPosition(value.toString());
    case SettingsSelectBinding::TranslationLayoutProcessing:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().setLayoutProcessing(value.toString());
#else
        return false;
#endif
    case SettingsSelectBinding::PinTextFont:
        return storage::PinToScreenSettings().setTextFontFamily(value.toString());
    case SettingsSelectBinding::AppFont:
        return styles::ThemeManager::instance().setAppFontFamily(value.toString());
    case SettingsSelectBinding::Theme: {
        const auto requested = themeModeForValue(value);
        styles::ThemeManager::instance().setThemeMode(requested);
        return styles::ThemeManager::instance().themeMode() == requested;
    }
    case SettingsSelectBinding::Language:
        return LanguageManager::instance().setLanguage(value.toString());
    case SettingsSelectBinding::ApplicationQoS: {
#ifdef Q_OS_MACOS
        if (!platform::applicationQoSForValue(value.toString()).has_value())
            return false;
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("system/application_qos"), value.toString());
#else
        return false;
#endif
    }
    case SettingsSelectBinding::ApplicationPriority: {
#ifdef Q_OS_MACOS
        return false;
#else
        const auto requested = applicationPriorityForValue(value.toString());
        if (!requested.has_value()) {
            return false;
        }
        auto& storage = storage::ApplicationStorage::instance();
        if (!storage.isInitialized()) {
            static_cast<void>(storage.initialize());
        }
        const auto previous =
            applicationPriorityForValue(storage.configuration()
                                            .value(QStringLiteral("system/application_priority"))
                                            .toString());
        if (!applyApplicationPriority(*requested)) {
            return false;
        }
        const bool persisted = storage.configuration().setValue(
            QStringLiteral("system/application_priority"), applicationPriorityValue(*requested));
        if (persisted) {
            emit synchronized();
        } else if (previous.has_value()) {
            static_cast<void>(applyApplicationPriority(*previous));
        }
        return persisted;
#endif
    }
    case SettingsSelectBinding::PowerQoS: {
#ifdef Q_OS_WIN
        auto& configuration = storage::ApplicationStorage::instance().configuration();
        const QString previous = configuration.value(kPowerQoSKey).toString();
        const QString requested = value.toString();
        if (!platform::windows::applyProcessPowerQoS(requested))
            return false;
        if (!configuration.setValue(kPowerQoSKey, requested)) {
            static_cast<void>(platform::windows::applyProcessPowerQoS(previous));
            return false;
        }
        emit synchronized();
        return true;
#else
        return false;
#endif
    }
    case SettingsSelectBinding::MemoryOptimizationPolicy:
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("system/memory_optimization_policy"), value.toString());
#else
        return false;
#endif
    case SettingsSelectBinding::ContextMenuMode: {
        return applyContextMenuSettings({{kContextMenuModeKey, QJsonValue::fromVariant(value)}});
    }
    case SettingsSelectBinding::Proxy:
        return storage::NetworkSettings().setProxy(value.toString());
    case SettingsSelectBinding::UpdateMode:
        if (app::distribution::isStoreManaged())
            return false;
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("updates/mode"), value.toString());
    case SettingsSelectBinding::OcrModelType:
        return storage::TextRecognitionSettings().setModelType(value.toString());
    case SettingsSelectBinding::OcrTextDetectionProcessing:
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("text_recognition/text_detection_processing"), value.toString());
    case SettingsSelectBinding::ScreenshotApiMode:
        return storage::ScreenshotSettings().setApiMode(value.toString());
    case SettingsSelectBinding::ScreenRecordingApiMode:
        return storage::RecordingSettings().setApiMode(value.toString());
    case SettingsSelectBinding::HistoryRetentionMode: {
        const auto normalized = storage::ConfigurationSchema::normalize(
            QStringLiteral("capture_history/retention_mode"), QJsonValue::fromVariant(value));
        if (!normalized.valid)
            return false;
        auto& appStorage = storage::ApplicationStorage::instance();
        auto policy = appStorage.captureHistoryPolicy();
        policy.mode = storage::captureHistoryModeFromId(normalized.value.toString());
        return appStorage.requestCaptureHistoryPolicy(policy);
    }
    case SettingsSelectBinding::SmartSelection: {
        const auto normalized = storage::ConfigurationSchema::normalize(
            QStringLiteral("screenshot_selection/smart_selection"), QJsonValue::fromVariant(value));
        return normalized.valid &&
               storage::ApplicationStorage::instance().requestSmartSelectionMode(
                   smartSelectionModeFromId(normalized.value.toString()));
    }
    case SettingsSelectBinding::WindowElementApi:
        return storage::ScreenshotSettings().setWindowElementApi(value.toString());
    case SettingsSelectBinding::ScreenshotToolbarSize:
        return storage::ScreenshotUiSettings().setToolbarSize(value.toString());
    case SettingsSelectBinding::ToolbarTooltipDelay:
        return storage::ScreenshotUiSettings().setToolbarTooltipDelay(value.toString());
    case SettingsSelectBinding::SelectionTransitionAnimation: {
        const auto normalized = storage::ConfigurationSchema::normalize(
            QStringLiteral("screenshot_ui/selection_transition_animation"),
            QJsonValue::fromVariant(value));
        return normalized.valid &&
               storage::ScreenshotUiSettings().setSelectionTransitionAnimation(
                   static_cast<SelectionTransitionAnimation>(normalized.value.toInt()));
    }
    case SettingsSelectBinding::OcrFillStyle:
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("text_recognition/fill_style"), value.toString());
    case SettingsSelectBinding::OcrDefaultFormatting:
        return storage::TextRecognitionSettings().setDefaultFormatting(value.toString());
    case SettingsSelectBinding::OcrDefaultPunctuation:
        return storage::TextRecognitionSettings().setDefaultPunctuation(value.toString());
    case SettingsSelectBinding::ColorPickerDisplayMode:
        return storage::ScreenshotUiSettings().setColorPickerDisplayMode(value.toString());
    case SettingsSelectBinding::ScreenshotOcrAction:
        return storage::ScreenshotSettings().setAutoExecuteAfterTextRecognition(value.toString());
    case SettingsSelectBinding::ScreenshotDoubleClickAction:
        return storage::ScreenshotSettings().setDoubleClickAction(value.toString());
    case SettingsSelectBinding::ScreenshotMiddleClickAction:
        return storage::ScreenshotSettings().setMiddleMouseButtonAction(value.toString());
    case SettingsSelectBinding::ScreenshotSelectionResizeMode:
        return storage::ScreenshotSettings().setSelectionResizeMode(value.toString());
    case SettingsSelectBinding::ScreenshotHiDpiImageScaling:
        return storage::ScreenshotSettings().setHiDpiImageScaling(value.toString());
    case SettingsSelectBinding::PinDoubleClickAction:
        return storage::PinToScreenSettings().setDoubleClickAction(value.toString());
    case SettingsSelectBinding::PinMiddleClickAction:
        return storage::PinToScreenSettings().setMiddleMouseButtonAction(value.toString());
    case SettingsSelectBinding::FloatingToolbarDropBehavior:
        return storage::FloatingToolbarSettings().setDropBehavior(value.toString());
    case SettingsSelectBinding::RadialMenuButtonSize:
        return storage::RadialMenuSettings().setButtonSize(value.toString());
    case SettingsSelectBinding::PinDuplicateContentAction:
        return storage::PinToScreenSettings().setDuplicateContentAction(value.toString());
    case SettingsSelectBinding::PinImageScalingEffect:
        return storage::PinToScreenSettings().setImageScalingEffect(value.toString());
    case SettingsSelectBinding::PinMouseWheelZoomMode:
        return storage::PinToScreenSettings().setMouseWheelZoomMode(value.toString());
    case SettingsSelectBinding::ScreenRecordingMicrophoneDevice:
        return storage::RecordingSettings().setMicrophoneDeviceId(value.toString());
    case SettingsSelectBinding::ScreenRecordingMicrophoneNoiseReduction:
        return storage::RecordingSettings().setMicrophoneNoiseReduction(value.toString());
    case SettingsSelectBinding::ScreenRecordingAudioQuality:
        return storage::RecordingSettings().setAudioQuality(value.toString());
    case SettingsSelectBinding::ScreenRecordingClarity:
        return storage::RecordingSettings().setScreenRecordingClarity(value.toString());
    case SettingsSelectBinding::ScreenRecordingFrameRate:
        return storage::RecordingSettings().setFrameRate(value.toInt());
    case SettingsSelectBinding::AnimatedImageClarity:
        return storage::RecordingSettings().setAnimatedImageClarity(value.toString());
    case SettingsSelectBinding::AnimatedImageFrameRate:
        return storage::RecordingSettings().setAnimatedImageFrameRate(value.toInt());
    case SettingsSelectBinding::ScreenRecordingEncoder:
        return storage::RecordingSettings().setEncoder(value.toString());
    case SettingsSelectBinding::ScreenRecordingEncodingPreset:
        return storage::RecordingSettings().setEncodingPreset(value.toString());
    case SettingsSelectBinding::ScreenRecordingExportEncodingPreset:
        return storage::RecordingSettings().setExportEncodingPreset(value.toString());
    case SettingsSelectBinding::ScreenshotPdfPageSize:
        return storage::ScreenshotSettings().setPdfPageSize(value.toString());
    case SettingsSelectBinding::ScreenshotImageFormat:
        return storage::ScreenshotSettings().setImageFormat(value.toString());
    case SettingsSelectBinding::ScreenshotCompressionLevel:
        return storage::ScreenshotSettings().setCompressionLevel(value.toString());
    case SettingsSelectBinding::HistoryCompressionLevel:
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("capture_history/compression_level"), value.toString());
    case SettingsSelectBinding::PinnedHistoryCompressionLevel:
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("pinned_history/compression_level"), value.toString());
    case SettingsSelectBinding::ScreenshotSaveAsFileDialog:
        return storage::ScreenshotSettings().setSaveAsFileDialog(value.toString());
    case SettingsSelectBinding::TrayLeftClickAction:
        return storage::TraySettings().setLeftClickAction(value.toString());
    case SettingsSelectBinding::TrayMiddleClickAction:
        return storage::TraySettings().setMiddleClickAction(value.toString());
    case SettingsSelectBinding::FullscreenWindowFilter:
        return storage::GlobalShortcutSettings().setFullscreenWindowFilter(value.toString());
    }
    return false;
}

bool BuiltInSettingsBackend::switchValue(SettingsSwitchBinding binding) const {
    switch (binding) {
    case SettingsSwitchBinding::OcrHardwareAcceleration:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("text_recognition/hardware_acceleration"))
            .toBool();
    case SettingsSwitchBinding::PinnedHistoryEnabled:
        return storage::ApplicationStorage::instance().pinnedWindowPolicy().enabled;
    case SettingsSwitchBinding::HistoryKeepPermanently:
        return storage::ApplicationStorage::instance().captureHistoryPolicy().keepPermanently;
    case SettingsSwitchBinding::PinnedHistoryKeepPermanently:
        return storage::ApplicationStorage::instance().pinnedWindowPolicy().keepPermanently;
    case SettingsSwitchBinding::OcrResidentProcess:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("text_recognition/resident_process"))
            .toBool();
    case SettingsSwitchBinding::OcrModelHotStart:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("text_recognition/model_hot_start"))
            .toBool();
    case SettingsSwitchBinding::ScreenshotAreaTypeHint:
        return storage::ScreenshotUiSettings().screenshotAreaTypeHintEnabled();
    case SettingsSwitchBinding::ShowGuidesByDefault:
        return storage::ScreenshotUiSettings().showGuidesByDefault();
    case SettingsSwitchBinding::AdaptiveGuideColors:
        return storage::ScreenshotUiSettings().adaptiveGuideColors();
    case SettingsSwitchBinding::ShowEditSelectionToolbar:
        return storage::ScreenshotUiSettings().showEditSelectionToolbar();
    case SettingsSwitchBinding::FloatingToolbarEnabled:
        return storage::FloatingToolbarSettings().enabled();
    case SettingsSwitchBinding::TrayEnabled:
        return storage::TraySettings().enabled();
    case SettingsSwitchBinding::TrayUseSystemIconColor:
        return storage::TraySettings().useSystemIconColor();
    case SettingsSwitchBinding::ScreenshotQuickSelectionModification:
        return storage::ScreenshotSettings().quickSelectionModification();
    case SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot:
        return storage::ScreenshotSettings().captureUiInScrollingScreenshot();
    case SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode:
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        return storage::ScreenshotSettings().autoRecognizeQrCode();
#else
        return false;
#endif
    case SettingsSwitchBinding::SilentExecutionMinimalMode:
        return storage::SilentExecutionSettings().minimalMode();
    case SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport:
        return storage::ScreenshotSettings().playShutterSoundOnExport();
    case SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut:
        return storage::ScreenshotSettings().confirmBeforeExitingViaShortcut();
    case SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors:
        return storage::ScreenshotSettings().restoreOriginalScreenColors();
    case SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard:
        return storage::ScreenshotSettings().copyImageFileToClipboard();
    case SettingsSwitchBinding::ScreenshotKeepAnnotationsEditableAfterPinningToScreen:
        return storage::ScreenshotSettings().keepAnnotationsEditableAfterPinningToScreen();
    case SettingsSwitchBinding::ScreenshotShowSaveResult:
        return storage::ScreenshotSettings().showSaveResult();
    case SettingsSwitchBinding::SaveRecognitionResultAsImage:
        return storage::TextRecognitionSettings().saveRecognitionResultAsImage();
    case SettingsSwitchBinding::ShowOriginalImagePreview:
        return storage::TextRecognitionSettings().showOriginalImagePreview();
    case SettingsSwitchBinding::ShowTextHighlighting:
        return storage::TextRecognitionSettings().showTextHighlighting();
    case SettingsSwitchBinding::PinAutomaticTextRecognition:
        return storage::PinToScreenSettings().automaticTextRecognition();
    case SettingsSwitchBinding::PinQuickTextSelection:
        return storage::PinToScreenSettings().quickTextSelection();
    case SettingsSwitchBinding::PinRectangularTextSelectionWhenDisplayed:
        return storage::PinToScreenSettings().rectangularTextSelectionWhenDisplayed();
    case SettingsSwitchBinding::PinQuickAnnotationForSelectedText:
        return storage::PinToScreenSettings().quickAnnotationForSelectedText();
    case SettingsSwitchBinding::PinAutoResizeWindow:
        return storage::PinToScreenSettings().autoResizeWindow();
    case SettingsSwitchBinding::PinShowWindowButtons:
        return storage::PinToScreenSettings().showWindowButtons();
    case SettingsSwitchBinding::PinShakeWindowToHideOthers:
        return storage::PinToScreenSettings().shakeWindowToHideOthers();
    case SettingsSwitchBinding::PinShowBorderByDefault:
        return storage::PinToScreenSettings().showBorderByDefault();
    case SettingsSwitchBinding::PinShowShadowByDefault:
        return storage::PinToScreenSettings().showShadowByDefault();
    case SettingsSwitchBinding::PinExitAnnotationModeBeforeClosing:
        return storage::PinToScreenSettings().exitAnnotationModeBeforeClosing();
    case SettingsSwitchBinding::PinConfirmBeforeClosingWindow:
        return storage::PinToScreenSettings().confirmBeforeClosingWindow();
    case SettingsSwitchBinding::PinConfirmBeforeDestroyingWindow:
        return storage::PinToScreenSettings().confirmBeforeDestroyingWindow();
    case SettingsSwitchBinding::StandaloneTranslationWindow:
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().standaloneTranslationWindow();
#else
        return false;
#endif
    case SettingsSwitchBinding::TranslationPageEnabled:
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().translationPageEnabled();
#else
        return false;
#endif
    case SettingsSwitchBinding::JumpToTranslationPage:
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().jumpToTranslationPage();
#else
        return false;
#endif
    case SettingsSwitchBinding::OriginalImageTranslation:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().originalImageTranslationEnabled();
#else
        return false;
#endif
    case SettingsSwitchBinding::CopyTranslationResultsAsImage:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().copyTranslationResultsAsImage();
#else
        return false;
#endif
    case SettingsSwitchBinding::SeparateRecordingAudioTracks:
        return storage::RecordingSettings().separateAudioTracks();
    case SettingsSwitchBinding::LoopAnimatedImages:
        return storage::RecordingSettings().loopAnimatedImages();
    case SettingsSwitchBinding::ScreenRecordingCaptureToolbar:
        return storage::RecordingSettings().captureToolbarInRecording();
    case SettingsSwitchBinding::ScreenRecordingAutoHideToolbar:
        return storage::RecordingSettings().autoHideToolbar();
    case SettingsSwitchBinding::ScreenRecordingShowStatusPrompts:
        return storage::RecordingSettings().showStatusPrompts();
    case SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds:
        return storage::RecordingSettings().autoExitAfterRecordingEnds();
    case SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes:
        return storage::RecordingSettings().notifyAfterExportCompletes();
    case SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose:
        return storage::RecordingSettings().deleteFilesOnRecordingClose();
    case SettingsSwitchBinding::FocusedWindowRulesEnabled:
        return storage::GlobalShortcutSettings().focusedWindowRulesEnabled();
    case SettingsSwitchBinding::ContextMenuMerge:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(kContextMenuMergeKey)
            .toBool();
    case SettingsSwitchBinding::McpEnabled:
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(QStringLiteral("mcp/enabled"))
            .toBool();
    case SettingsSwitchBinding::AutoStartAtBoot:
#ifdef Q_OS_MACOS
        return m_loginItems->snapshot().requested();
#else
        return app::distribution::isStoreManaged()
                   ? platform::windows::AutoStartRegistration::snapshot().exists
                   : storage::SystemSettings().autoStartAtBoot();
#endif
    case SettingsSwitchBinding::LaunchAsAdministrator:
        return !app::distribution::isStoreManaged() &&
               storage::SystemSettings().launchAsAdministrator();
    case SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements:
        return storage::DrawingSettings().automaticallySelectNewlyCreatedElements();
    case SettingsSwitchBinding::DrawingDeleteTextAfterCursor:
        return storage::DrawingSettings().deleteTextAfterCursor();
    case SettingsSwitchBinding::DrawingCursorStrokePreview:
        return storage::DrawingSettings().cursorStrokePreview();
    case SettingsSwitchBinding::DrawingRememberLastUsedTool:
        return storage::DrawingSettings().rememberLastUsedTool();
    case SettingsSwitchBinding::DrawingSyncToolColors:
        return storage::DrawingSettings().syncToolColors();
    case SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton:
        return storage::DrawingSettings().alwaysShowFirstToolbarGroupButton();
    }
    return false;
}

bool BuiltInSettingsBackend::applyContextMenuSettings(const QMap<QString, QJsonValue>& changes,
                                                      storage::ConfigurationWriteOrigin origin,
                                                      const QSet<QString>* imported) {
#ifdef Q_OS_WIN
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    if (!m_shellContextMenu || !configuration.isWritable())
        return false;
    auto merged = configuration.snapshot();
    QMap<QString, QJsonValue> previous, requested, shortcuts;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        const auto normalized = storage::ConfigurationSchema::normalize(it.key(), it.value());
        if (!normalized.valid)
            return false;
        if (it.key().startsWith(kMenuShortcutPrefix))
            shortcuts.insert(it.key(), normalized.value);
        previous.insert(it.key(), merged.value(it.key()));
        requested.insert(it.key(), normalized.value);
        merged.insert(it.key(), normalized.value);
    }
    if (!storage::validateLocalShortcutChanges(configuration.snapshot(), shortcuts).valid())
        return false;
    bool stored = false;
    auto result = m_shellContextMenu->change(m_shellContextMenu->preferences(merged), [&] {
        if (imported) {
            auto snapshot = configuration.snapshot();
            snapshot.insert(requested);
            stored = configuration.applySnapshot(
                snapshot, storage::ConfigurationSchema::currentVersion(), imported);
        } else {
            stored = configuration.setValues(requested, origin);
        }
        return stored && configuration.flushNow().success;
    });
    if (!result.success) {
        if (stored && previous != requested &&
            (!configuration.setValues(previous) || !configuration.flushNow().success)) {
            result.error +=
                QLatin1Char(' ') +
                QCoreApplication::translate(
                    "SettingsBackend", "Could not restore the Windows context menu preference");
        }
        emit operationMessage(result.error, false);
    }
    emit synchronized();
    return result.success;
#else
    Q_UNUSED(changes);
    Q_UNUSED(origin);
    Q_UNUSED(imported);
    return false;
#endif
}

bool BuiltInSettingsBackend::applyContextMenuShortcutBatch(
    const QMap<QString, QJsonValue>& changes) {
    return applyContextMenuSettings(changes);
}

void BuiltInSettingsBackend::refreshPlatformSettings() {
    if (app::distribution::isStoreManaged())
        return;
#ifdef Q_OS_MACOS
    m_loginItems->refresh();
#endif
#ifdef Q_OS_WIN
    if (m_shellContextMenu) {
        const auto result = m_shellContextMenu->refreshLabels(m_shellContextMenu->preferences(
            storage::ApplicationStorage::instance().configuration().snapshot()));
        if (!result.success)
            qWarning().noquote() << result.error;
    }
#endif
}
QString BuiltInSettingsBackend::fieldError(const QString& fieldId) const {
#ifdef Q_OS_MACOS
    if (fieldId == u"system.auto-start-at-boot")
        return m_loginItems->error();
#else
    Q_UNUSED(fieldId);
#endif
    return {};
}
bool BuiltInSettingsBackend::fieldUsesStorageErrors(const QString& fieldId) const {
#ifdef Q_OS_MACOS
    if (fieldId == u"system.auto-start-at-boot")
        return false;
#else
    Q_UNUSED(fieldId);
#endif
    return true;
}
bool BuiltInSettingsBackend::fieldPending(const QString& fieldId) const {
#ifdef Q_OS_MACOS
    if (fieldId == u"system.auto-start-at-boot")
        return m_loginItems->pending();
#endif
    return platform::windows::administratorOperationPending() &&
           (fieldId == u"system.auto-start-at-boot" ||
            fieldId == u"system.launch-as-administrator" ||
            fieldId == u"system.restart-as-administrator");
}
QString BuiltInSettingsBackend::switchHint(SettingsSwitchBinding binding) const {
    if (app::distribution::isStoreManaged() && binding == SettingsSwitchBinding::AutoStartAtBoot)
        return platform::windows::AutoStartRegistration::hint();
#ifdef Q_OS_MACOS
    if (binding == SettingsSwitchBinding::AutoStartAtBoot)
        return m_loginItems->hint();
#endif
    if (binding != SettingsSwitchBinding::LaunchAsAdministrator)
        return {};
    return platform::windows::administratorPresentation(
               platform::windows::administratorState(), storage::SystemSettings().autoStartAtBoot(),
               platform::windows::administratorOperationPending())
        .launchHint;
}
bool BuiltInSettingsBackend::switchEnabled(SettingsSwitchBinding binding) const {
    if (binding == SettingsSwitchBinding::ScreenshotShowSaveResult)
        return storage::ScreenshotSettings().saveAsFileDialog() == QStringLiteral("snow_shot");
    if (app::distribution::isStoreManaged()) {
        if (binding == SettingsSwitchBinding::LaunchAsAdministrator)
            return false;
        if (binding == SettingsSwitchBinding::AutoStartAtBoot) {
            const auto state = platform::windows::AutoStartRegistration::snapshot().state;
            return platform::windows::AutoStartRegistration::canChangeState(state);
        }
    }
#if !SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    if (binding == SettingsSwitchBinding::TranslationPageEnabled ||
        binding == SettingsSwitchBinding::StandaloneTranslationWindow ||
        binding == SettingsSwitchBinding::JumpToTranslationPage)
        return false;
#endif
#if !SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (binding == SettingsSwitchBinding::OriginalImageTranslation ||
        binding == SettingsSwitchBinding::CopyTranslationResultsAsImage)
        return false;
#endif
#if !SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (binding == SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode)
        return false;
#endif
    if (binding == SettingsSwitchBinding::LaunchAsAdministrator)
        return platform::windows::administratorPresentation(
                   platform::windows::administratorState(),
                   storage::SystemSettings().autoStartAtBoot(),
                   platform::windows::administratorOperationPending())
            .launchEnabled;
    if (binding == SettingsSwitchBinding::OcrModelHotStart)
        return switchValue(SettingsSwitchBinding::OcrResidentProcess);
    if (binding == SettingsSwitchBinding::StandaloneTranslationWindow ||
        binding == SettingsSwitchBinding::JumpToTranslationPage) {
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().translationPageEnabled();
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::AutoStartAtBoot) {
#ifdef Q_OS_MACOS
        return m_loginItems->available() && !m_loginItems->pending();
#else
        return snow_shot::platform::windows::AutoStartRegistration::isSupported() &&
               !platform::windows::administratorOperationPending();
#endif
    }
    return true;
}

bool BuiltInSettingsBackend::applySwitchValue(SettingsSwitchBinding binding, bool value) {
    if (binding == SettingsSwitchBinding::OcrHardwareAcceleration) {
        const bool accepted = storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("text_recognition/hardware_acceleration"), value);
        if (accepted)
            emit synchronized();
        return accepted;
    }
    if (binding == SettingsSwitchBinding::ScreenshotShowSaveResult)
        return switchEnabled(binding) && storage::ScreenshotSettings().setShowSaveResult(value);
    if (binding == SettingsSwitchBinding::OcrResidentProcess ||
        binding == SettingsSwitchBinding::OcrModelHotStart) {
        const auto key = binding == SettingsSwitchBinding::OcrResidentProcess
                             ? QStringLiteral("text_recognition/resident_process")
                             : QStringLiteral("text_recognition/model_hot_start");
        const bool accepted =
            storage::ApplicationStorage::instance().configuration().setValue(key, value);
        if (accepted)
            emit synchronized();
        return accepted;
    }
    if (binding == SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        return storage::ScreenshotSettings().setAutoRecognizeQrCode(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport) {
        return storage::ScreenshotSettings().setPlayShutterSoundOnExport(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut) {
        return storage::ScreenshotSettings().setConfirmBeforeExitingViaShortcut(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotQuickSelectionModification) {
        return storage::ScreenshotSettings().setQuickSelectionModification(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot) {
        return storage::ScreenshotSettings().setCaptureUiInScrollingScreenshot(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors) {
        return storage::ScreenshotSettings().setRestoreOriginalScreenColors(value);
    }

    if (binding == SettingsSwitchBinding::ScreenshotAreaTypeHint) {
        return storage::ScreenshotUiSettings().setScreenshotAreaTypeHintEnabled(value);
    }
    if (binding == SettingsSwitchBinding::ShowGuidesByDefault) {
        return storage::ScreenshotUiSettings().setShowGuidesByDefault(value);
    }
    if (binding == SettingsSwitchBinding::AdaptiveGuideColors) {
        return storage::ScreenshotUiSettings().setAdaptiveGuideColors(value);
    }
    if (binding == SettingsSwitchBinding::ShowEditSelectionToolbar) {
        return storage::ScreenshotUiSettings().setShowEditSelectionToolbar(value);
    }
    if (binding == SettingsSwitchBinding::FloatingToolbarEnabled)
        return storage::FloatingToolbarSettings().setEnabled(value);
    if (binding == SettingsSwitchBinding::TrayEnabled) {
        return storage::TraySettings().setEnabled(value);
    }
    if (binding == SettingsSwitchBinding::TrayUseSystemIconColor) {
        return storage::TraySettings().setUseSystemIconColor(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard) {
        return storage::ScreenshotSettings().setCopyImageFileToClipboard(value);
    }
    if (binding == SettingsSwitchBinding::ScreenshotKeepAnnotationsEditableAfterPinningToScreen) {
        return storage::ScreenshotSettings().setKeepAnnotationsEditableAfterPinningToScreen(value);
    }
    if (binding == SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements) {
        return storage::DrawingSettings().setAutomaticallySelectNewlyCreatedElements(value);
    }
    if (binding == SettingsSwitchBinding::DrawingDeleteTextAfterCursor) {
        return storage::DrawingSettings().setDeleteTextAfterCursor(value);
    }
    if (binding == SettingsSwitchBinding::DrawingCursorStrokePreview) {
        return storage::DrawingSettings().setCursorStrokePreview(value);
    }
    if (binding == SettingsSwitchBinding::DrawingRememberLastUsedTool) {
        return storage::DrawingSettings().setRememberLastUsedTool(value);
    }
    if (binding == SettingsSwitchBinding::DrawingSyncToolColors) {
        return storage::DrawingSettings().setSyncToolColors(value);
    }
    if (binding == SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton) {
        return storage::DrawingSettings().setAlwaysShowFirstToolbarGroupButton(value);
    }
    if (binding == SettingsSwitchBinding::SaveRecognitionResultAsImage) {
        return storage::TextRecognitionSettings().setSaveRecognitionResultAsImage(value);
    }
    if (binding == SettingsSwitchBinding::ShowOriginalImagePreview) {
        return storage::TextRecognitionSettings().setShowOriginalImagePreview(value);
    }
    if (binding == SettingsSwitchBinding::ShowTextHighlighting) {
        return storage::TextRecognitionSettings().setShowTextHighlighting(value);
    }
    if (binding == SettingsSwitchBinding::PinAutomaticTextRecognition) {
        return storage::PinToScreenSettings().setAutomaticTextRecognition(value);
    }
    if (binding == SettingsSwitchBinding::PinQuickTextSelection) {
        return storage::PinToScreenSettings().setQuickTextSelection(value);
    }
    if (binding == SettingsSwitchBinding::PinRectangularTextSelectionWhenDisplayed) {
        return storage::PinToScreenSettings().setRectangularTextSelectionWhenDisplayed(value);
    }
    if (binding == SettingsSwitchBinding::PinQuickAnnotationForSelectedText) {
        return storage::PinToScreenSettings().setQuickAnnotationForSelectedText(value);
    }
    if (binding == SettingsSwitchBinding::PinAutoResizeWindow) {
        return storage::PinToScreenSettings().setAutoResizeWindow(value);
    }
    if (binding == SettingsSwitchBinding::PinShowWindowButtons) {
        return storage::PinToScreenSettings().setShowWindowButtons(value);
    }
    if (binding == SettingsSwitchBinding::PinShakeWindowToHideOthers) {
        return storage::PinToScreenSettings().setShakeWindowToHideOthers(value);
    }
    if (binding == SettingsSwitchBinding::PinShowBorderByDefault) {
        return storage::PinToScreenSettings().setShowBorderByDefault(value);
    }
    if (binding == SettingsSwitchBinding::PinShowShadowByDefault) {
        return storage::PinToScreenSettings().setShowShadowByDefault(value);
    }
    if (binding == SettingsSwitchBinding::PinExitAnnotationModeBeforeClosing) {
        return storage::PinToScreenSettings().setExitAnnotationModeBeforeClosing(value);
    }
    if (binding == SettingsSwitchBinding::PinConfirmBeforeClosingWindow) {
        return storage::PinToScreenSettings().setConfirmBeforeClosingWindow(value);
    }
    if (binding == SettingsSwitchBinding::PinConfirmBeforeDestroyingWindow) {
        return storage::PinToScreenSettings().setConfirmBeforeDestroyingWindow(value);
    }
    if (binding == SettingsSwitchBinding::StandaloneTranslationWindow) {
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return switchEnabled(binding) &&
               storage::ExtendedFeaturesSettings().setStandaloneTranslationWindow(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::TranslationPageEnabled) {
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().setTranslationPageEnabled(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::JumpToTranslationPage) {
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return switchEnabled(binding) &&
               storage::ExtendedFeaturesSettings().setJumpToTranslationPage(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::OriginalImageTranslation) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().setOriginalImageTranslationEnabled(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::CopyTranslationResultsAsImage) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return storage::ScreenshotTranslationSettings().setCopyTranslationResultsAsImage(value);
#else
        return false;
#endif
    }
    if (binding == SettingsSwitchBinding::SeparateRecordingAudioTracks) {
        return storage::RecordingSettings().setSeparateAudioTracks(value);
    }
    if (binding == SettingsSwitchBinding::LoopAnimatedImages) {
        return storage::RecordingSettings().setLoopAnimatedImages(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingCaptureToolbar) {
        return storage::RecordingSettings().setCaptureToolbarInRecording(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingAutoHideToolbar) {
        return storage::RecordingSettings().setAutoHideToolbar(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingShowStatusPrompts) {
        return storage::RecordingSettings().setShowStatusPrompts(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds) {
        return storage::RecordingSettings().setAutoExitAfterRecordingEnds(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes) {
        return storage::RecordingSettings().setNotifyAfterExportCompletes(value);
    }
    if (binding == SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose) {
        return storage::RecordingSettings().setDeleteFilesOnRecordingClose(value);
    }
    if (binding == SettingsSwitchBinding::FocusedWindowRulesEnabled) {
        return storage::GlobalShortcutSettings().setFocusedWindowRulesEnabled(value);
    }
    if (binding == SettingsSwitchBinding::ContextMenuMerge)
        return applyContextMenuSettings({{kContextMenuMergeKey, value}});
    if (binding == SettingsSwitchBinding::McpEnabled) {
        const bool accepted = storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("mcp/enabled"), value);
        if (accepted)
            emit synchronized();
        return accepted;
    }
    if (binding == SettingsSwitchBinding::AutoStartAtBoot ||
        binding == SettingsSwitchBinding::LaunchAsAdministrator) {
        if (!switchEnabled(binding))
            return false;
        emit synchronized();
        const bool administratorSwitch = binding == SettingsSwitchBinding::LaunchAsAdministrator;
        const auto result = applyStartupSettings(
            administratorSwitch ? storage::SystemSettings().autoStartAtBoot() : value,
            administratorSwitch ? value : storage::SystemSettings().launchAsAdministrator(),
            /*reportError=*/true, /*restartOnElevation=*/administratorSwitch && value);
        if (!result.success)
            emit operationMessage(result.error, false);
        emit synchronized();
        return result.success;
    }

    auto policy = storage::ApplicationStorage::instance().captureHistoryPolicy();
    switch (binding) {
    case SettingsSwitchBinding::PinnedHistoryEnabled: {
        auto pinnedPolicy = storage::ApplicationStorage::instance().pinnedWindowPolicy();
        pinnedPolicy.enabled = value;
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(pinnedPolicy);
    }
    case SettingsSwitchBinding::HistoryKeepPermanently:
        policy.keepPermanently = value;
        break;
    case SettingsSwitchBinding::PinnedHistoryKeepPermanently: {
        auto pinnedPolicy = storage::ApplicationStorage::instance().pinnedWindowPolicy();
        pinnedPolicy.keepPermanently = value;
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(pinnedPolicy);
    }
    case SettingsSwitchBinding::OcrResidentProcess:
    case SettingsSwitchBinding::OcrModelHotStart:
    case SettingsSwitchBinding::OcrHardwareAcceleration:
        return false;
    case SettingsSwitchBinding::SilentExecutionMinimalMode:
        return storage::SilentExecutionSettings().setMinimalMode(value);
    case SettingsSwitchBinding::ScreenshotAreaTypeHint:
    case SettingsSwitchBinding::ShowGuidesByDefault:
    case SettingsSwitchBinding::AdaptiveGuideColors:
    case SettingsSwitchBinding::ShowEditSelectionToolbar:
    case SettingsSwitchBinding::FloatingToolbarEnabled:
    case SettingsSwitchBinding::TrayEnabled:
    case SettingsSwitchBinding::TrayUseSystemIconColor:
    case SettingsSwitchBinding::ScreenshotQuickSelectionModification:
    case SettingsSwitchBinding::ScreenshotCaptureUiInScrollingScreenshot:
    case SettingsSwitchBinding::ScreenshotAutoRecognizeQrCode:
    case SettingsSwitchBinding::ScreenshotPlayShutterSoundOnExport:
    case SettingsSwitchBinding::ScreenshotConfirmBeforeExitingViaShortcut:
    case SettingsSwitchBinding::ScreenshotRestoreOriginalScreenColors:
    case SettingsSwitchBinding::ScreenshotCopyImageFileToClipboard:
    case SettingsSwitchBinding::ScreenshotShowSaveResult:
    case SettingsSwitchBinding::ScreenshotKeepAnnotationsEditableAfterPinningToScreen:
    case SettingsSwitchBinding::SaveRecognitionResultAsImage:
    case SettingsSwitchBinding::ShowOriginalImagePreview:
    case SettingsSwitchBinding::ShowTextHighlighting:
    case SettingsSwitchBinding::PinAutomaticTextRecognition:
    case SettingsSwitchBinding::PinQuickTextSelection:
    case SettingsSwitchBinding::PinRectangularTextSelectionWhenDisplayed:
    case SettingsSwitchBinding::PinQuickAnnotationForSelectedText:
    case SettingsSwitchBinding::PinAutoResizeWindow:
    case SettingsSwitchBinding::PinShowWindowButtons:
    case SettingsSwitchBinding::PinShakeWindowToHideOthers:
    case SettingsSwitchBinding::PinShowBorderByDefault:
    case SettingsSwitchBinding::PinShowShadowByDefault:
    case SettingsSwitchBinding::PinExitAnnotationModeBeforeClosing:
    case SettingsSwitchBinding::PinConfirmBeforeClosingWindow:
    case SettingsSwitchBinding::PinConfirmBeforeDestroyingWindow:
    case SettingsSwitchBinding::TranslationPageEnabled:
    case SettingsSwitchBinding::JumpToTranslationPage:
    case SettingsSwitchBinding::StandaloneTranslationWindow:
    case SettingsSwitchBinding::OriginalImageTranslation:
    case SettingsSwitchBinding::CopyTranslationResultsAsImage:
    case SettingsSwitchBinding::SeparateRecordingAudioTracks:
    case SettingsSwitchBinding::LoopAnimatedImages:
    case SettingsSwitchBinding::ScreenRecordingCaptureToolbar:
    case SettingsSwitchBinding::ScreenRecordingAutoHideToolbar:
    case SettingsSwitchBinding::ScreenRecordingShowStatusPrompts:
    case SettingsSwitchBinding::ScreenRecordingAutoExitAfterRecordingEnds:
    case SettingsSwitchBinding::ScreenRecordingNotifyAfterExportCompletes:
    case SettingsSwitchBinding::ScreenRecordingDeleteFilesOnRecordingClose:
    case SettingsSwitchBinding::FocusedWindowRulesEnabled:
    case SettingsSwitchBinding::ContextMenuMerge:
    case SettingsSwitchBinding::McpEnabled:
    case SettingsSwitchBinding::AutoStartAtBoot:
    case SettingsSwitchBinding::LaunchAsAdministrator:
    case SettingsSwitchBinding::DrawingAutomaticallySelectNewlyCreatedElements:
    case SettingsSwitchBinding::DrawingDeleteTextAfterCursor:
    case SettingsSwitchBinding::DrawingCursorStrokePreview:
    case SettingsSwitchBinding::DrawingRememberLastUsedTool:
    case SettingsSwitchBinding::DrawingSyncToolColors:
    case SettingsSwitchBinding::DrawingAlwaysShowFirstToolbarGroupButton:
        return false;
    }
    return storage::ApplicationStorage::instance().requestCaptureHistoryPolicy(policy);
}

int BuiltInSettingsBackend::integerValue(SettingsIntegerBinding binding) const {
    const storage::CaptureHistoryPolicy policy =
        storage::ApplicationStorage::instance().captureHistoryPolicy();
    switch (binding) {
    case SettingsIntegerBinding::PinTextMaximumWidth:
        return storage::PinToScreenSettings().textMaximumWidth();
    case SettingsIntegerBinding::PinTextFontSize:
        return storage::PinToScreenSettings().textFontSize();
    case SettingsIntegerBinding::HistoryRetentionDays:
        return policy.retentionDays;
    case SettingsIntegerBinding::PinnedHistoryRetentionDays:
        return storage::ApplicationStorage::instance().pinnedWindowPolicy().retentionDays;
    case SettingsIntegerBinding::HistoryMaxEntries:
        return policy.maxEntries;
    case SettingsIntegerBinding::PinnedHistoryMaxEntries:
        return storage::ApplicationStorage::instance().pinnedWindowPolicy().maxEntries;
    case SettingsIntegerBinding::HistoryMaxDiskMiB:
        return policy.maxDiskMiB;
    case SettingsIntegerBinding::PinnedHistoryMaxDiskMiB:
        return storage::ApplicationStorage::instance().pinnedWindowPolicy().maxDiskMiB;
    case SettingsIntegerBinding::ScreenshotDelaySeconds:
        return storage::ScreenshotSettings().delaySeconds();
    case SettingsIntegerBinding::TranslationLanguageDetectionConfidenceThreshold:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        return m_translationService != nullptr
                   ? m_translationService->preferences().languageDetectionConfidenceThreshold
                   : storage::ScreenshotTranslationSettings()
                         .configuration()
                         .languageDetectionConfidenceThreshold;
#else
        return 0;
#endif
    }
    return 0;
}

bool BuiltInSettingsBackend::applyIntegerValue(SettingsIntegerBinding binding, int value) {
    auto policy = storage::ApplicationStorage::instance().captureHistoryPolicy();
    switch (binding) {
    case SettingsIntegerBinding::PinTextMaximumWidth:
    case SettingsIntegerBinding::PinTextFontSize: {
        const auto* field = builtInSettingsRegistry().fieldForInteger(binding);
        const auto* schema =
            field ? storage::ConfigurationSchema::entry(field->configurationKey) : nullptr;
        if (!schema || !schema->integerRange || value < schema->integerRange->minimum ||
            value > schema->integerRange->maximum)
            return false;
        const storage::PinToScreenSettings settings;
        return binding == SettingsIntegerBinding::PinTextMaximumWidth
                   ? settings.setTextMaximumWidth(value)
                   : settings.setTextFontSize(value);
    }
    case SettingsIntegerBinding::TranslationLanguageDetectionConfidenceThreshold:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        if (m_translationService != nullptr) {
            return m_translationService->savePreferenceChanges(
                {.languageDetectionConfidenceThreshold = value});
        }
        return storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("screenshot_translation/language_detection_confidence_threshold"),
            value);
#else
        return false;
#endif
    case SettingsIntegerBinding::HistoryRetentionDays:
        policy.retentionDays = value;
        break;
    case SettingsIntegerBinding::PinnedHistoryRetentionDays: {
        auto pinnedPolicy = storage::ApplicationStorage::instance().pinnedWindowPolicy();
        pinnedPolicy.retentionDays = value;
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(pinnedPolicy);
    }
    case SettingsIntegerBinding::HistoryMaxEntries:
        policy.maxEntries = value;
        break;
    case SettingsIntegerBinding::PinnedHistoryMaxEntries: {
        auto pinnedPolicy = storage::ApplicationStorage::instance().pinnedWindowPolicy();
        pinnedPolicy.maxEntries = value;
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(pinnedPolicy);
    }
    case SettingsIntegerBinding::HistoryMaxDiskMiB:
        policy.maxDiskMiB = value;
        break;
    case SettingsIntegerBinding::PinnedHistoryMaxDiskMiB: {
        auto pinnedPolicy = storage::ApplicationStorage::instance().pinnedWindowPolicy();
        pinnedPolicy.maxDiskMiB = value;
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(pinnedPolicy);
    }
    case SettingsIntegerBinding::ScreenshotDelaySeconds: {
        const auto* schema =
            storage::ConfigurationSchema::entry(QStringLiteral("screenshot/delay_seconds"));
        if (schema == nullptr || !schema->integerRange.has_value() ||
            value < schema->integerRange->minimum || value > schema->integerRange->maximum) {
            return false;
        }
        const bool accepted = storage::ScreenshotSettings().setDelaySeconds(value);
        if (accepted) {
            emit synchronized();
        }
        return accepted;
    }
    }
    return storage::ApplicationStorage::instance().requestCaptureHistoryPolicy(policy);
}

QVariantList BuiltInSettingsBackend::multiSelectValue(SettingsMultiSelectBinding binding) const {
    QVariantList values;
    if (binding == SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools) {
        for (const QString& value : storage::DrawingSettings().automaticSelectionExcludedTools()) {
            values.push_back(value);
        }
    } else if (binding == SettingsMultiSelectBinding::DrawingQuickSelectionDisabledTools) {
        for (const QString& value : storage::DrawingSettings().quickSelectionDisabledTools()) {
            values.push_back(value);
        }
    } else if (binding == SettingsMultiSelectBinding::TrayMenuOptions) {
        for (const QString& value : storage::TraySettings().menuOptions()) {
            values.push_back(value);
        }
    } else if (const auto trigger = exportTriggerForBinding(binding)) {
        for (const auto& value : storage::ScreenshotSettings().selectedExportTaskIds(*trigger))
            values.push_back(value);
    } else if (binding == SettingsMultiSelectBinding::SilentExecutionScenarios) {
        return QVariant(storage::SilentExecutionSettings().scenarios()).toList();
    } else if (binding == SettingsMultiSelectBinding::SilentExecutionExcludedActions) {
        return QVariant(storage::SilentExecutionSettings().excludedActions()).toList();
    } else if (binding == SettingsMultiSelectBinding::ScreenshotShowCursor) {
        return QVariant(storage::ScreenshotSettings().cursorScenarios()).toList();
    } else if (binding == SettingsMultiSelectBinding::ScreenshotShutterSoundNotification) {
        return QVariant(storage::ScreenshotSettings().shutterSoundTargets()).toList();
    } else if (binding == SettingsMultiSelectBinding::ContextMenuOptions) {
        return storage::ApplicationStorage::instance()
            .configuration()
            .value(kContextMenuOptionsKey)
            .toArray()
            .toVariantList();
    } else if (binding == SettingsMultiSelectBinding::WindowDisableScope) {
        for (const QString& value : storage::GlobalShortcutSettings().windowDisableScope()) {
            values.push_back(value);
        }
    } else if (binding == SettingsMultiSelectBinding::PinIgnoredExportImageProcessing) {
        return QVariant(storage::PinToScreenSettings().ignoredExportImageProcessing()).toList();
    }
    return values;
}

bool BuiltInSettingsBackend::applyMultiSelectValue(SettingsMultiSelectBinding binding,
                                                   const QVariantList& value) {
    QStringList tools;
    tools.reserve(value.size());
    for (const QVariant& item : value) {
        tools.push_back(item.toString());
    }
    if (binding == SettingsMultiSelectBinding::DrawingAutomaticSelectionExcludedTools) {
        return storage::DrawingSettings().setAutomaticSelectionExcludedTools(tools);
    }
    if (binding == SettingsMultiSelectBinding::DrawingQuickSelectionDisabledTools) {
        return storage::DrawingSettings().setQuickSelectionDisabledTools(tools);
    }
    if (binding == SettingsMultiSelectBinding::TrayMenuOptions) {
        return storage::TraySettings().setMenuOptions(tools);
    }
    if (const auto trigger = exportTriggerForBinding(binding))
        return storage::ScreenshotSettings().setSelectedExportTaskIds(*trigger, tools);
    if (binding == SettingsMultiSelectBinding::SilentExecutionScenarios)
        return storage::SilentExecutionSettings().setScenarios(tools);
    if (binding == SettingsMultiSelectBinding::SilentExecutionExcludedActions)
        return storage::SilentExecutionSettings().setExcludedActions(tools);
    if (binding == SettingsMultiSelectBinding::ScreenshotShowCursor)
        return storage::ScreenshotSettings().setCursorScenarios(tools);
    if (binding == SettingsMultiSelectBinding::ScreenshotShutterSoundNotification) {
        return storage::ScreenshotSettings().setShutterSoundTargets(tools);
    }
    if (binding == SettingsMultiSelectBinding::ContextMenuOptions)
        return applyContextMenuSettings(
            {{kContextMenuOptionsKey, QJsonArray::fromStringList(tools)}});
    if (binding == SettingsMultiSelectBinding::WindowDisableScope) {
        return storage::GlobalShortcutSettings().setWindowDisableScope(tools);
    }
    if (binding == SettingsMultiSelectBinding::PinIgnoredExportImageProcessing) {
        return storage::PinToScreenSettings().setIgnoredExportImageProcessing(tools);
    }
    return false;
}

int BuiltInSettingsBackend::sliderValue(SettingsSliderBinding binding) const {
    switch (binding) {
    case SettingsSliderBinding::AppFontSize:
        return styles::ThemeManager::instance().appFontSize();
    case SettingsSliderBinding::SkinOpacity:
        return storage::InterfaceSettings().skinOpacity();
    case SettingsSliderBinding::SkinBlurLevel:
        return storage::InterfaceSettings().skinBlurLevel();
    case SettingsSliderBinding::SkinMaskOpacity:
        return storage::InterfaceSettings().skinMaskOpacity();
    case SettingsSliderBinding::ShortcutHintOpacity:
        return storage::ScreenshotUiSettings().shortcutHintOpacity();
    case SettingsSliderBinding::FloatingToolbarOpacity:
        return storage::FloatingToolbarSettings().opacity();
    case SettingsSliderBinding::ScreenshotImageQuality:
        return storage::ScreenshotSettings().imageQuality();
    case SettingsSliderBinding::ScreenRecordingVideoQuality:
        return storage::RecordingSettings().videoQuality();
    case SettingsSliderBinding::PinBorderWidth:
        return storage::PinToScreenSettings().borderWidth();
    case SettingsSliderBinding::PinMouseWheelOpacityStep:
        return storage::PinToScreenSettings().mouseWheelOpacityStep();
    case SettingsSliderBinding::PinMouseWheelZoomStep:
        return storage::PinToScreenSettings().mouseWheelZoomStep();
    }
    return 0;
}

bool BuiltInSettingsBackend::applySliderValue(SettingsSliderBinding binding, int value) {
    switch (binding) {
    case SettingsSliderBinding::AppFontSize:
        return styles::ThemeManager::instance().setAppFontSize(value);
    case SettingsSliderBinding::SkinOpacity:
        return storage::InterfaceSettings().setSkinOpacity(value);
    case SettingsSliderBinding::SkinBlurLevel:
        return storage::InterfaceSettings().setSkinBlurLevel(value);
    case SettingsSliderBinding::SkinMaskOpacity:
        return storage::InterfaceSettings().setSkinMaskOpacity(value);
    case SettingsSliderBinding::ShortcutHintOpacity:
        return storage::ScreenshotUiSettings().setShortcutHintOpacity(value);
    case SettingsSliderBinding::FloatingToolbarOpacity:
        return storage::FloatingToolbarSettings().setOpacity(value);
    case SettingsSliderBinding::ScreenshotImageQuality:
        return storage::ScreenshotSettings().setImageQuality(value);
    case SettingsSliderBinding::ScreenRecordingVideoQuality:
        return storage::RecordingSettings().setVideoQuality(value);
    case SettingsSliderBinding::PinBorderWidth:
        return storage::PinToScreenSettings().setBorderWidth(value);
    case SettingsSliderBinding::PinMouseWheelOpacityStep:
        return storage::PinToScreenSettings().setMouseWheelOpacityStep(value);
    case SettingsSliderBinding::PinMouseWheelZoomStep:
        return storage::PinToScreenSettings().setMouseWheelZoomStep(value);
    }
    return false;
}

QVector<QColor>
BuiltInSettingsBackend::colorPaletteValue(SettingsColorPaletteBinding binding) const {
    const storage::ScreenshotColorPresetSettings settings;
    switch (binding) {
    case SettingsColorPaletteBinding::StrokeColors:
        return settings.strokeColors();
    case SettingsColorPaletteBinding::FillColors:
        return settings.fillColors();
    case SettingsColorPaletteBinding::HighlightColors:
        return settings.highlightColors();
    }
    return {};
}

bool BuiltInSettingsBackend::applyColorPaletteValue(SettingsColorPaletteBinding binding,
                                                    const QVector<QColor>& value) {
    const storage::ScreenshotColorPresetSettings settings;
    switch (binding) {
    case SettingsColorPaletteBinding::StrokeColors:
        return settings.setStrokeColors(value);
    case SettingsColorPaletteBinding::FillColors:
        return settings.setFillColors(value);
    case SettingsColorPaletteBinding::HighlightColors:
        return settings.setHighlightColors(value);
    }
    return false;
}

QColor BuiltInSettingsBackend::colorValue(SettingsColorBinding binding) const {
    const storage::ScreenshotUiSettings screenshot;
    switch (binding) {
    case SettingsColorBinding::PinTextColor: {
        const QColor color = storage::PinToScreenSettings().textColor();
        return color.isValid() ? color : QApplication::palette().color(QPalette::Text);
    }
    case SettingsColorBinding::PinTextBackgroundColor: {
        const QColor color = storage::PinToScreenSettings().textBackgroundColor();
        return color.isValid() ? color : QApplication::palette().color(QPalette::Base);
    }
    case SettingsColorBinding::ThemePrimaryColor:
        return storage::InterfaceSettings().themePrimaryColor();
    case SettingsColorBinding::SelectionBorderColor:
        return screenshot.selectionBorderColor();
    case SettingsColorBinding::SelectionMaskColor:
        return screenshot.selectionMaskColor();
    case SettingsColorBinding::CursorGuideLineColor:
        return screenshot.cursorGuideLineColor();
    case SettingsColorBinding::SelectionCenterGuideLineColor:
        return screenshot.selectionCenterGuideLineColor();
    case SettingsColorBinding::SelectionGridGuideLineColor:
        return screenshot.selectionGridGuideLineColor();
    case SettingsColorBinding::MonitorCenterGuideLineColor:
        return screenshot.monitorCenterGuideLineColor();
    case SettingsColorBinding::ColorPickerCenterGuideLineColor:
        return screenshot.colorPickerCenterGuideLineColor();
    case SettingsColorBinding::PinBorderColor:
        return storage::PinToScreenSettings().borderColor();
    case SettingsColorBinding::PinBorderActiveColor:
        return storage::PinToScreenSettings().borderActiveColor();
    case SettingsColorBinding::PinLockedBorderColor:
        return storage::PinToScreenSettings().lockedBorderColor();
    case SettingsColorBinding::PinShadowColor:
        return storage::PinToScreenSettings().shadowColor();
    case SettingsColorBinding::PinShadowActiveColor:
        return storage::PinToScreenSettings().shadowActiveColor();
    case SettingsColorBinding::PinLockedShadowColor:
        return storage::PinToScreenSettings().lockedShadowColor();
    }
    return {};
}

bool BuiltInSettingsBackend::applyColorValue(SettingsColorBinding binding, const QColor& value) {
    const storage::ScreenshotUiSettings screenshot;
    switch (binding) {
    case SettingsColorBinding::PinTextColor:
        return storage::PinToScreenSettings().setTextColor(value);
    case SettingsColorBinding::PinTextBackgroundColor:
        return storage::PinToScreenSettings().setTextBackgroundColor(value);
    case SettingsColorBinding::ThemePrimaryColor:
        return styles::ThemeManager::instance().setThemePrimaryColor(value);
    case SettingsColorBinding::SelectionBorderColor:
        return screenshot.setSelectionBorderColor(value);
    case SettingsColorBinding::SelectionMaskColor:
        return screenshot.setSelectionMaskColor(value);
    case SettingsColorBinding::CursorGuideLineColor:
        return screenshot.setCursorGuideLineColor(value);
    case SettingsColorBinding::SelectionCenterGuideLineColor:
        return screenshot.setSelectionCenterGuideLineColor(value);
    case SettingsColorBinding::SelectionGridGuideLineColor:
        return screenshot.setSelectionGridGuideLineColor(value);
    case SettingsColorBinding::MonitorCenterGuideLineColor:
        return screenshot.setMonitorCenterGuideLineColor(value);
    case SettingsColorBinding::ColorPickerCenterGuideLineColor:
        return screenshot.setColorPickerCenterGuideLineColor(value);
    case SettingsColorBinding::PinBorderColor:
        return storage::PinToScreenSettings().setBorderColor(value);
    case SettingsColorBinding::PinBorderActiveColor:
        return storage::PinToScreenSettings().setBorderActiveColor(value);
    case SettingsColorBinding::PinLockedBorderColor:
        return storage::PinToScreenSettings().setLockedBorderColor(value);
    case SettingsColorBinding::PinShadowColor:
        return storage::PinToScreenSettings().setShadowColor(value);
    case SettingsColorBinding::PinShadowActiveColor:
        return storage::PinToScreenSettings().setShadowActiveColor(value);
    case SettingsColorBinding::PinLockedShadowColor:
        return storage::PinToScreenSettings().setLockedShadowColor(value);
    }
    return false;
}

QVariant BuiltInSettingsBackend::radioValue(SettingsRadioBinding binding) const {
    switch (binding) {
    case SettingsRadioBinding::TrayIcon:
        return storage::TraySettings().icon();
    case SettingsRadioBinding::TrayDarkIcon:
        return storage::TraySettings().darkIcon();
    }
    return {};
}

bool BuiltInSettingsBackend::applyRadioValue(SettingsRadioBinding binding, const QVariant& value) {
    switch (binding) {
    case SettingsRadioBinding::TrayIcon:
        return storage::TraySettings().setIcon(value.toString());
    case SettingsRadioBinding::TrayDarkIcon:
        return storage::TraySettings().setDarkIcon(value.toString());
    }
    return false;
}

QString BuiltInSettingsBackend::filePathValue(SettingsFilePathBinding binding) const {
    switch (binding) {
    case SettingsFilePathBinding::SkinPath:
        return storage::InterfaceSettings().skinPath();
    case SettingsFilePathBinding::ToolbarSkinPath:
        return storage::InterfaceSettings().toolbarSkinPath();
    case SettingsFilePathBinding::TrayMenuSkinPath:
        return storage::InterfaceSettings().trayMenuSkinPath();
    case SettingsFilePathBinding::TrayCustomIcon:
        return storage::TraySettings().customIcon();
    case SettingsFilePathBinding::TrayDarkCustomIcon:
        return storage::TraySettings().darkCustomIcon();
    }
    return {};
}

bool BuiltInSettingsBackend::applyFilePathValue(SettingsFilePathBinding binding,
                                                const QString& value) {
    const auto surface = skinSurfaceForFilePath(binding);
    const bool changed = surface.has_value() && filePathValue(binding) != value;
    const QPointer<BuiltInSettingsBackend> receiver(this);
    bool accepted = false;
    switch (binding) {
    case SettingsFilePathBinding::SkinPath:
        accepted = storage::InterfaceSettings().setSkinPath(value);
        break;
    case SettingsFilePathBinding::ToolbarSkinPath:
        accepted = storage::InterfaceSettings().setToolbarSkinPath(value);
        break;
    case SettingsFilePathBinding::TrayMenuSkinPath:
        accepted = storage::InterfaceSettings().setTrayMenuSkinPath(value);
        break;
    case SettingsFilePathBinding::TrayCustomIcon:
        return storage::TraySettings().setCustomIcon(value);
    case SettingsFilePathBinding::TrayDarkCustomIcon:
        return storage::TraySettings().setDarkCustomIcon(value);
    }
    if (accepted && changed && receiver && !value.isEmpty()) {
        // An explicit file edit validates even while rendering is disabled.
        const QPointer<MainWindowSkinController> controller(&MainWindowSkinController::instance());
        if (receiver)
            connectSkinControllerIfNeeded();
        if (receiver && controller)
            controller->validate(*surface);
    }
    return accepted;
}

QString BuiltInSettingsBackend::filePathStatus(SettingsFilePathBinding binding) const {
    const auto* controller = MainWindowSkinController::existingInstance();
    const auto surface = skinSurfaceForFilePath(binding);
    return surface.has_value() && controller != nullptr && !filePathValue(binding).isEmpty()
               ? controller->statusText(*surface)
               : QString();
}

bool BuiltInSettingsBackend::filePathStatusError(SettingsFilePathBinding binding) const {
    const auto* controller = MainWindowSkinController::existingInstance();
    const auto surface = skinSurfaceForFilePath(binding);
    return surface.has_value() && controller != nullptr && !filePathValue(binding).isEmpty() &&
           controller->hasError(*surface);
}

void BuiltInSettingsBackend::reloadFilePathValue(SettingsFilePathBinding binding) {
    const auto surface = skinSurfaceForFilePath(binding);
    if (!surface.has_value() || filePathValue(binding).isEmpty())
        return;
    const QPointer<BuiltInSettingsBackend> receiver(this);
    const QPointer<MainWindowSkinController> controller(&MainWindowSkinController::instance());
    if (!receiver)
        return;
    connectSkinControllerIfNeeded();
    if (receiver && controller) {
        controller->reload(*surface);
        if (controller && receiver)
            controller->validate(*surface);
    }
}

QString BuiltInSettingsBackend::directoryPathValue(SettingsDirectoryPathBinding binding) const {
    switch (binding) {
    case SettingsDirectoryPathBinding::ScreenshotImageDirectory:
        return storage::ScreenshotSettings().imageSaveDirectory();
    case SettingsDirectoryPathBinding::ScreenRecordingVideoDirectory:
        return storage::RecordingSettings().videoSaveDirectory();
    }
    return {};
}

bool BuiltInSettingsBackend::applyDirectoryPathValue(SettingsDirectoryPathBinding binding,
                                                     const QString& value) {
    switch (binding) {
    case SettingsDirectoryPathBinding::ScreenshotImageDirectory:
        return storage::ScreenshotSettings().setImageSaveDirectory(value);
    case SettingsDirectoryPathBinding::ScreenRecordingVideoDirectory:
        return storage::RecordingSettings().setVideoSaveDirectory(value);
    }
    return false;
}

QString BuiltInSettingsBackend::textValue(SettingsTextBinding binding) const {
    switch (binding) {
    case SettingsTextBinding::HttpProxy:
        return storage::NetworkSettings().httpProxy();
    case SettingsTextBinding::ServerUrl:
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
        return storage::ApiConfigurationSettings().serverUrl();
#else
        return {};
#endif
    case SettingsTextBinding::ScreenshotManualFilenameFormat:
        return storage::ScreenshotSettings().manualSaveFilenameFormat();
    case SettingsTextBinding::ScreenshotAutoFilenameFormat:
        return storage::ScreenshotSettings().autoSaveFilenameFormat();
    case SettingsTextBinding::ScreenRecordingVideoFilenameFormat:
        return storage::RecordingSettings().videoFilenameFormat();
    }
    return {};
}

bool BuiltInSettingsBackend::applyTextValue(SettingsTextBinding binding, const QString& value) {
    switch (binding) {
    case SettingsTextBinding::HttpProxy:
        return storage::NetworkSettings().setHttpProxy(value);
    case SettingsTextBinding::ServerUrl:
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
        return storage::ApiConfigurationSettings().setServerUrl(value);
#else
        return false;
#endif
    case SettingsTextBinding::ScreenshotManualFilenameFormat:
        return storage::ScreenshotSettings().setManualSaveFilenameFormat(value);
    case SettingsTextBinding::ScreenshotAutoFilenameFormat:
        return storage::ScreenshotSettings().setAutoSaveFilenameFormat(value);
    case SettingsTextBinding::ScreenRecordingVideoFilenameFormat:
        return storage::RecordingSettings().setVideoFilenameFormat(value);
    }
    return false;
}

storage::ScreenshotToolbarLayout
BuiltInSettingsBackend::toolbarLayout(storage::ScreenshotToolbarLayoutKind kind) const {
    return storage::ScreenshotToolbarSettings().layout(kind);
}

bool BuiltInSettingsBackend::applyToolbarLayout(storage::ScreenshotToolbarLayoutKind kind,
                                                const storage::ScreenshotToolbarLayout& layout) {
    return storage::ScreenshotToolbarSettings().setLayout(kind, layout);
}

storage::RadialMenuLayout BuiltInSettingsBackend::radialMenuLayout() const {
    return storage::RadialMenuSettings().layout();
}

bool BuiltInSettingsBackend::applyRadialMenuLayout(const storage::RadialMenuLayout& layout) {
    return storage::RadialMenuSettings().setLayout(layout);
}

GlobalShortcutRegistrationState
BuiltInSettingsBackend::shortcutState(GlobalShortcutAction action) const {
    return m_shortcutManager.state(action);
}

GlobalShortcutValidationResult
BuiltInSettingsBackend::validateShortcut(GlobalShortcutAction action,
                                         const shortcuts::ShortcutBinding& shortcut) const {
    return m_shortcutManager.validateShortcut(action, shortcut);
}

bool BuiltInSettingsBackend::applyShortcuts(GlobalShortcutAction action,
                                            const shortcuts::ShortcutBindingList& shortcuts) {
    return m_shortcutManager.setShortcuts(action, shortcuts);
}

shortcuts::ShortcutBindingList
BuiltInSettingsBackend::localShortcuts(shortcuts::LocalShortcutCategory scope,
                                       const QString& shortcutId) const {
    return storage::localShortcutBindings(shortcuts::localShortcutKey(scope, shortcutId));
}

GlobalShortcutValidationResult
BuiltInSettingsBackend::validateLocalShortcut(shortcuts::LocalShortcutCategory scope,
                                              const QString& shortcutId,
                                              const shortcuts::ShortcutBinding& shortcut) const {
    const QString key = shortcuts::localShortcutKey(scope, shortcutId);
    const bool menu = scope == shortcuts::LocalShortcutCategory::WindowsContextMenu;
    const auto canonical =
        menu ? shortcuts::ShortcutBinding{shortcuts::canonicalMenuAccessKey(shortcut.portableText)}
             : shortcuts::canonicalBinding(shortcut, shortcuts::allowsModifierOnlyShift(key),
                                           shortcuts::allowsModifierOnlyAlt(key),
                                           shortcuts::ShortcutPolicy::Application);
    if (canonical.portableText.isEmpty() || !storage::ConfigurationSchema::contains(key))
        return {shortcut.portableText, false, GlobalShortcutFailureReason::InvalidShortcut,
                canonical};

    const auto validation = storage::validateLocalShortcutCandidate(
        *storage::ApplicationStorage::instance().configuration().localShortcutIndex(), key,
        canonical);
    if (!validation.valid()) {
        const auto failure =
            validation.failure == storage::LocalShortcutValidation::Failure::AlreadyInUse
                ? GlobalShortcutFailureReason::AlreadyInUse
                : GlobalShortcutFailureReason::InvalidShortcut;
        return {canonical.portableText, false, failure, canonical,
                ShortcutConflictOwners(validation.conflictKeys.cbegin(),
                                       validation.conflictKeys.cend())};
    }
    return {canonical.portableText, true, GlobalShortcutFailureReason::None, canonical};
}

bool BuiltInSettingsBackend::applyLocalShortcuts(shortcuts::LocalShortcutCategory scope,
                                                 const QString& shortcutId,
                                                 const shortcuts::ShortcutBindingList& shortcuts) {
    if (scope == shortcuts::LocalShortcutCategory::WindowsContextMenu) {
        if (!storage::ConfigurationSchema::contains(kMenuShortcutPrefix + shortcutId) ||
            shortcuts.size() > 1)
            return false;
        for (const auto& binding : shortcuts)
            if (!validateLocalShortcut(scope, shortcutId, binding).supported)
                return false;
        return applyContextMenuSettings(
            {{kMenuShortcutPrefix + shortcutId, shortcuts::shortcutBindingsToJson(shortcuts)}});
    }
    // The storage transaction validates the complete replacement against one snapshot.
    const auto value = shortcuts::shortcutBindingsToJson(shortcuts);
    return value.size() == shortcuts.size() &&
           storage::setLocalShortcutValuesAtomic(
               {{shortcuts::localShortcutKey(scope, shortcutId), value}});
}

namespace {
QString transferSourceKey(const ShortcutConflictOwner& owner,
                          const shortcuts::LocalShortcut* target) {
    if (!target) {
        const auto* action = std::get_if<GlobalShortcutAction>(&owner);
        return action && globalActionSupportedInBuild(*action)
                   ? globalShortcutConfigurationKey(*action)
                   : QString{};
    }
    const auto* key = std::get_if<QString>(&owner);
    const auto* source = key ? shortcuts::localShortcut(*key) : nullptr;
    constexpr auto menu = shortcuts::LocalShortcutCategory::WindowsContextMenu;
    if (!source || (source->category == menu) != (target->category == menu))
        return {};
    return *key;
}

// Suspended native registrations can hide another contender. Check the desired
// shortcut lists after all approved releases, including disabled commands.
bool globalTransferAvailable(const storage::ConfigurationStore& configuration,
                             const QString& targetKey,
                             const shortcuts::ShortcutBindingMap& changes) {
    const auto target = changes.value(targetKey);
    bool known = false;
    for (const auto& entry : globalActionTraitsCatalog) {
        if (!globalActionSupportedInBuild(entry.action))
            continue;
        const auto key = globalShortcutConfigurationKey(entry.action);
        if (key == targetKey) {
            known = true;
            continue;
        }
        const auto other =
            changes.contains(key) ? changes.value(key) : configuration.shortcutBindings(key);
        for (const auto& binding : target) {
            for (const auto& candidate : other)
                if (shortcuts::bindingsConflict(candidate, binding,
                                                shortcuts::ShortcutPolicy::Native))
                    return false;
        }
    }
    return known;
}
} // namespace

bool BuiltInSettingsBackend::applyShortcutTransfer(const QString& targetKey,
                                                   const ShortcutEdit& edit) {
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto revision = configuration.revision();
    if (edit.reassignments.isEmpty() || configuration.shortcutBindings(targetKey) != edit.original)
        return false;

    const auto* target = shortcuts::localShortcut(targetKey);
    const auto policy =
        target ? shortcuts::ShortcutPolicy::Application : shortcuts::ShortcutPolicy::Native;
    shortcuts::ShortcutBindingMap changes{{targetKey, edit.bindings}};
    for (const auto& [owner, binding] : edit.reassignments) {
        const auto source = transferSourceKey(owner, target);
        if (source.isEmpty() || source == targetKey || !edit.bindings.contains(binding))
            return false;
        // Read the latest owner list so an unrelated edit to its other alias survives.
        if (!changes.contains(source))
            changes.insert(source, configuration.shortcutBindings(source));
        const auto removed = changes[source].removeIf(
            [&](const auto& old) { return shortcuts::bindingsConflict(old, binding, policy); });
        if (removed != 1)
            return false;
    }
    if (!target && !globalTransferAvailable(configuration, targetKey, changes))
        return false;

    QMap<QString, QJsonValue> values;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        const auto encoded = shortcuts::shortcutBindingsToJson(it.value());
        if (storage::ConfigurationSchema::shortcutBindings(it.key(), encoded) != it.value())
            return false;
        values.insert(it.key(), encoded);
    }

    // Recheck the snapshot under the store's mutation lock. Context-menu
    // changes must also go through the native shell transaction.
    return configuration.mutateIfRevision(revision, [&] {
        if (!target)
            return configuration.setValues(values);
        if (target->category == shortcuts::LocalShortcutCategory::WindowsContextMenu)
            return applyContextMenuSettings(values);
        return storage::setLocalShortcutValuesAtomic(values);
    });
}

quint64 BuiltInSettingsBackend::suspendGlobalShortcuts() {
    return m_shortcutManager.suspendRegistrations();
}

void BuiltInSettingsBackend::resumeGlobalShortcuts(quint64 handle) {
    m_shortcutManager.resumeRegistrations(handle);
}

GlobalMousePermissionState BuiltInSettingsBackend::globalMousePermissionState() const {
    return m_mouseManager ? m_mouseManager->permissionState()
                          : SettingsBackend::globalMousePermissionState();
}
void BuiltInSettingsBackend::requestGlobalMousePermission() {
    if (m_permissions) {
        m_permissions->refreshNow();
        const auto missing =
            m_permissions->missing({AppPermission::InputMonitoring, AppPermission::Accessibility});
        if (!missing.isEmpty())
            m_permissions->request(missing.first());
        return;
    }
    if (m_mouseManager)
        m_mouseManager->requestPermission();
}
void BuiltInSettingsBackend::openGlobalMousePermissionSettings() {
    if (m_permissions) {
        m_permissions->refreshNow();
        const auto missing =
            m_permissions->missing({AppPermission::InputMonitoring, AppPermission::Accessibility});
        if (!missing.isEmpty())
            static_cast<void>(m_permissions->openSettings(missing.first()));
        return;
    }
    if (m_mouseManager)
        m_mouseManager->openPermissionSettings();
}
void BuiltInSettingsBackend::refreshGlobalMousePermission() {
    if (m_permissions) {
        m_permissions->refresh();
        return;
    }
    if (m_mouseManager)
        m_mouseManager->refreshPermission();
}

SettingsGlobalMouseCombination
BuiltInSettingsBackend::globalMouseCombination(SettingsGlobalMouseAction action) const {
    return globalMouseCombinationFromJson(
        storage::ApplicationStorage::instance().configuration().value(
            globalMouseConfigurationKey(action)));
}

bool BuiltInSettingsBackend::applyGlobalMouseCombination(
    SettingsGlobalMouseAction action, const SettingsGlobalMouseCombination& combination) {
    return storage::ApplicationStorage::instance().configuration().setValue(
        globalMouseConfigurationKey(action), globalMouseCombinationToJson(combination));
}

SettingsActionState BuiltInSettingsBackend::actionState(SettingsActionBinding binding) const {
    const storage::StorageStatus status = storage::ApplicationStorage::instance().status();
    switch (binding) {
    case SettingsActionBinding::RestartAsAdministrator: {
        const auto state = platform::windows::administratorPresentation(
            platform::windows::administratorState(), storage::SystemSettings().autoStartAtBoot(),
            platform::windows::administratorOperationPending());
        return {state.restartEnabled,
                platform::windows::administratorOperationPending() && !state.elevated,
                state.restartLabel, state.restartHint, state.elevated};
    }
    case SettingsActionBinding::ClearPinnedHistory:
        return {status.writeAvailable && !status.pinnedClearing, status.pinnedClearing};
    case SettingsActionBinding::ClearCaptureHistory:
        return {
            status.writeAvailable && !status.historyClearing,
            status.historyClearing,
        };
    case SettingsActionBinding::ExportLogs:
        return {!status.diagnostics.directory.isEmpty() && !m_exportLogsBusy &&
                    !status.diagnostics.exporting,
                m_exportLogsBusy || status.diagnostics.exporting};
    case SettingsActionBinding::ClearThumbnailCache:
        return {status.appUsage.thumbnailCacheBytes > 0 && !status.cacheClearing &&
                    !status.appUsage.scanning,
                status.cacheClearing || status.appUsage.scanning};
    case SettingsActionBinding::ClearRecordingTemp:
        return {status.appUsage.recordingTempBytes > 0 && !status.cacheClearing &&
                    !status.appUsage.scanning,
                status.cacheClearing || status.appUsage.scanning};
    case SettingsActionBinding::ExportConfiguration:
        return {status.readAvailable && !m_configurationBusy, m_configurationBusy};
    case SettingsActionBinding::ImportConfiguration:
        return {status.writeAvailable && !m_configurationBusy, m_configurationBusy};
    }
    return {};
}

bool BuiltInSettingsBackend::triggerAction(SettingsActionBinding binding, const QString& filePath,
                                           bool includeToolbarStyles) {
    switch (binding) {
    case SettingsActionBinding::RestartAsAdministrator: {
        emit synchronized();
        const auto result = platform::windows::restartAsAdministrator(
            [] { return storage::ApplicationStorage::instance().flushNow().success; });
        if (!result.success)
            emit operationMessage(result.error, result.cancelled);
        emit synchronized();
        return result.success;
    }
    case SettingsActionBinding::ExportLogs: {
        if (!actionState(binding).enabled)
            return false;
        m_exportLogsBusy = true;
        emit synchronized();
        const auto future = diagnostics::DiagnosticsService::instance().exportLogs();
        const auto publication = ScreenshotClipboardService::reservePublication();
        auto* poll = new QTimer(this);
        poll->setInterval(25);
        connect(poll, &QTimer::timeout, this, [this, poll, future, publication, binding] {
            if (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                return;
            poll->stop();
            poll->deleteLater();
            diagnostics::LogExportResult result;
            try {
                result = future.get();
            } catch (...) {
                result.error = QCoreApplication::translate(
                    "DiagnosticsService", "The diagnostics writer stopped unexpectedly");
            }
            if (!result.success) {
                m_exportLogsBusy = false;
                emit synchronized();
                emit operationMessage(QCoreApplication::translate(
                                          "DiagnosticsService", result.error.toUtf8().constData()),
                                      false);
                emit actionFinished(binding, false, result.error);
                return;
            }
            auto* mime = new QMimeData();
            mime->setUrls({QUrl::fromLocalFile(result.path)});
            const auto handle = ScreenshotClipboardService::commitMimeData(
                QApplication::clipboard(), this, mime, publication,
                [this, path = result.path, binding](ScreenshotClipboardCommitResult committed) {
                    m_exportLogsBusy = false;
                    const bool published = committed.succeeded() && !committed.superseded;
                    const QString error =
                        committed.superseded
                            ? QCoreApplication::translate(
                                  "SettingsBackend",
                                  "Another clipboard operation replaced the log export")
                            : committed.errorString();
                    if (published)
                        diagnostics::DiagnosticsService::instance().protectSnapshot(path);
                    else {
                        diagnostics::DiagnosticsService::instance().discardSnapshot(path);
                        emit operationMessage(error, committed.superseded);
                    }
                    emit synchronized();
                    emit actionFinished(binding, published, error);
                });
            if (!handle.isValid()) {
                m_exportLogsBusy = false;
                diagnostics::DiagnosticsService::instance().discardSnapshot(result.path);
                emit synchronized();
                emit operationMessage(
                    QCoreApplication::translate("SettingsBackend", "The clipboard is unavailable"),
                    false);
                emit actionFinished(
                    binding, false,
                    QCoreApplication::translate("SettingsBackend", "The clipboard is unavailable"));
            }
        });
        poll->start();
        return true;
    }
    case SettingsActionBinding::ClearCaptureHistory:
        return storage::ApplicationStorage::instance().requestCaptureHistoryClear();
    case SettingsActionBinding::ClearPinnedHistory:
        return storage::ApplicationStorage::instance().requestPinnedWindowClear();
    case SettingsActionBinding::ClearThumbnailCache:
        return storage::ApplicationStorage::instance().requestThumbnailCacheClear();
    case SettingsActionBinding::ClearRecordingTemp:
        return storage::ApplicationStorage::instance().requestRecordingTempClear();
    case SettingsActionBinding::ExportConfiguration: {
        if (!actionState(binding).enabled)
            return false;
        m_configurationBusy = true;
        emit synchronized();
        storage::ApplicationStorage& applicationStorage = storage::ApplicationStorage::instance();
        const storage::StorageResult flushed = applicationStorage.flushNow();
        if (!flushed.success) {
            m_configurationBusy = false;
            emit synchronized();
            emit operationMessage(flushed.error, false);
            emit actionFinished(binding, false, flushed.error);
            return true;
        }
        const QString directory = configurationExportDirectory();
        const QString archivePath = QDir(directory).filePath(
            QStringLiteral("snow-shot-configuration-%1-%2.zip")
                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")),
                     QUuid::createUuid().toString(QUuid::Id128).left(8)));
        auto values = applicationStorage.configuration().snapshot();
        if (!includeToolbarStyles) {
            for (auto it = values.begin(); it != values.end();) {
                if (it.key().startsWith(QStringLiteral("drawing/")) &&
                    it.key().endsWith(QStringLiteral("_style"))) {
                    it = values.erase(it);
                } else {
                    ++it;
                }
            }
        }
        const QString archiveError = storage::ConfigurationArchive::write(
            archivePath, values, storage::ConfigurationStore::currentSchemaVersion());
        if (!archiveError.isEmpty()) {
            m_configurationBusy = false;
            emit synchronized();
            emit operationMessage(archiveError, false);
            emit actionFinished(binding, false, archiveError);
            return true;
        }
        pruneConfigurationExports(directory, archivePath);
        const auto publication = ScreenshotClipboardService::reservePublication();
        auto* mime = new QMimeData();
        mime->setUrls({QUrl::fromLocalFile(archivePath)});
        const auto handle = ScreenshotClipboardService::commitMimeData(
            QApplication::clipboard(), this, mime, publication,
            [this, binding](ScreenshotClipboardCommitResult committed) {
                m_configurationBusy = false;
                emit synchronized();
                emit actionFinished(binding, committed.succeeded(), committed.errorString());
            });
        if (!handle.isValid()) {
            m_configurationBusy = false;
            emit synchronized();
            const QString error =
                QCoreApplication::translate("SettingsBackend", "The clipboard is unavailable");
            emit operationMessage(error, false);
            emit actionFinished(binding, false, error);
        }
        return true;
    }
    case SettingsActionBinding::ImportConfiguration: {
        if (filePath.isEmpty() || !actionState(binding).enabled)
            return false;
        m_configurationBusy = true;
        emit synchronized();
        const auto finish = [this, binding](bool success, const QString& error) {
            m_configurationBusy = false;
            emit synchronized();
            if (!success)
                emit operationMessage(error, false);
            emit actionFinished(binding, success, error);
        };
        storage::ConfigurationArchiveReadResult read =
            storage::ConfigurationArchive::read(filePath, storage::ApplicationStorage::instance()
                                                              .configuration()
                                                              .defaultValue(kContextMenuModeKey)
                                                              .toString());
        if (!read.isValid()) {
            finish(false, read.error);
            return true;
        }
        storage::ApplicationStorage& applicationStorage = storage::ApplicationStorage::instance();
        // An import preserves device-local paths and redacted credentials.
        // Other keys the archive does not carry revert to schema defaults, using
        // the same salvage and upgrade rules as loading persisted configuration.
        const auto current = applicationStorage.configuration().snapshot();
        read.preserveLocalPaths(current);
        read.preserveOmittedCredentials(current);
        std::shared_future<storage::StorageResult> completion;
        const bool accepted = importConfigurationSnapshot(read.values, read.schemaVersion,
                                                          &completion, &read.explicitlyImported);
        const auto complete = [finish, accepted](const storage::StorageResult& result) {
            if (!accepted || !result.success) {
                finish(false,
                       result.error.isEmpty()
                           ? QCoreApplication::translate("SettingsBackend",
                                                         "The configuration could not be imported")
                           : result.error);
                return;
            }
            const auto flushed = storage::ApplicationStorage::instance().flushNow();
            finish(flushed.success, flushed.error);
        };
        if (completion.valid())
            observeCompletion(this, std::move(completion), complete);
        else
            complete(storage::StorageResult::ok());
        return true;
    }
    }
    return false;
}

#if SNOW_SHOT_ENABLE_API_CONFIGURATION
CustomAiModels BuiltInSettingsBackend::customAiModels() const {
    return storage::ApiConfigurationSettings().customModels();
}
bool BuiltInSettingsBackend::applyCustomAiModels(const CustomAiModels& models) {
    return storage::ApiConfigurationSettings().setCustomModels(models);
}

TextTranslationConfigurations BuiltInSettingsBackend::textTranslationConfigurations() const {
    return storage::ApiConfigurationSettings().textTranslationConfigurations();
}
bool BuiltInSettingsBackend::applyTextTranslationConfigurations(
    const TextTranslationConfigurations& models) {
    return storage::ApiConfigurationSettings().setTextTranslationConfigurations(models);
}
#endif

QStringList BuiltInSettingsBackend::specificApps() const {
    return storage::GlobalShortcutSettings().specificApps();
}

bool BuiltInSettingsBackend::applySpecificApps(const QStringList& paths) {
    return storage::GlobalShortcutSettings().setSpecificApps(paths);
}

CloudUploadSettings BuiltInSettingsBackend::cloudUploadSettings() const {
    return storage::CloudUploadConfigurationSettings().settings();
}
bool BuiltInSettingsBackend::applyCloudUploadSettings(const CloudUploadSettings& values) {
    return storage::CloudUploadConfigurationSettings().setSettings(values);
}
bool BuiltInSettingsBackend::importConfigurationSnapshot(
    const QMap<QString, QJsonValue>& inputValues, int schemaVersion,
    std::shared_future<storage::StorageResult>* completion,
    const QSet<QString>* explicitlyImported) {
    if (completion)
        *completion = {};
    auto& storage = storage::ApplicationStorage::instance();
    auto& configuration = storage.configuration();
    const auto values = storage::ConfigurationSchema::migrateLegacyValues(
        inputValues, schemaVersion, configuration.defaultValue(kContextMenuModeKey).toString());
    const QString enabledKey = QStringLiteral("system/auto_start_at_boot");
    const QString elevatedKey = QStringLiteral("system/launch_as_administrator");
    const QString languageKey = QStringLiteral("interface/language");
#ifdef Q_OS_WIN
    QMap<QString, QJsonValue> menuChanges;
#endif
    const auto importedValue = [&](const QString& key) {
        const auto fallback = configuration.defaultValue(key);
        const auto normalized =
            storage::ConfigurationSchema::normalize(key, values.value(key, fallback));
        return normalized.valid ? normalized.value : fallback;
    };
    const QString requestedLanguage = importedValue(languageKey).toString();
    const bool languageAvailable =
        LanguageManager::instance().isLanguageAvailable(requestedLanguage);
    const auto previous = configuration.snapshot();
    const auto requestedEnabled = app::distribution::isStoreManaged() ? previous.value(enabledKey)
                                                                      : importedValue(enabledKey);
    const auto requestedElevated =
        app::distribution::isStoreManaged() ? QJsonValue(false) : importedValue(elevatedKey);
#ifdef Q_OS_WIN
    for (const auto& key : menuSettingKeys()) {
        if (previous.value(key) != importedValue(key))
            menuChanges.insert(key, importedValue(key));
    }
    const auto requestedPowerQoS = importedValue(kPowerQoSKey);
#endif
    // Startup preferences are committed by the native transaction. Keep its previous
    // configuration baseline intact even if querying the OS during rollback fails.
    auto staged = values;
    staged.insert(enabledKey, previous.value(enabledKey));
    staged.insert(elevatedKey, app::distribution::isStoreManaged() ? QJsonValue(false)
                                                                   : previous.value(elevatedKey));
    if (app::distribution::isStoreManaged())
        staged.insert(QStringLiteral("updates/mode"),
                      previous.value(QStringLiteral("updates/mode")));
#ifdef Q_OS_WIN
    for (const auto& key : menuSettingKeys())
        staged.insert(key, previous.value(key));
    staged.insert(kPowerQoSKey, previous.value(kPowerQoSKey));
#endif
    auto suppliedKeys = explicitlyImported ? *explicitlyImported
                                           : QSet<QString>(values.keyBegin(), values.keyEnd());
    if (!languageAvailable) {
        staged.insert(languageKey, previous.value(languageKey));
        suppliedKeys.remove(languageKey);
    }
#ifdef Q_OS_WIN
    QSet<QString> importedMenuKeys;
    for (const auto& key : menuSettingKeys()) {
        if (suppliedKeys.remove(key)) {
            importedMenuKeys.insert(key);
            menuChanges.insert(key, importedValue(key));
        }
    }
#endif
    if (!configuration.applySnapshot(staged, schemaVersion, &suppliedKeys))
        return false;
    bool accepted = languageAvailable;
    std::shared_future<platform::macos::LoginItemResult> loginCompletion;
    std::shared_future<storage::StorageResult> historyCompletion;
#ifndef Q_OS_MACOS
    const auto applyRuntimeValue = [&](const QString& key, const auto& apply) {
        const auto current = configuration.value(key);
        if (previous.value(key) == current)
            return;
        if (!apply(current)) {
            // A rejected runtime operation must not leave its stored field claiming success.
            configuration.setValue(key, previous.value(key),
                                   storage::ConfigurationWriteOrigin::Internal);
            accepted = false;
        }
    };
    applyRuntimeValue(QStringLiteral("system/application_priority"), [&](const QJsonValue& value) {
        return applySelectValue(SettingsSelectBinding::ApplicationPriority, value.toVariant());
    });
#endif
    if (!app::distribution::isStoreManaged() &&
        (previous.value(enabledKey) != requestedEnabled ||
         previous.value(elevatedKey) != requestedElevated)) {
        const auto result =
            applyStartupSettings(requestedEnabled.toBool(), requestedElevated.toBool(), false);
        accepted = accepted && result.success;
#ifdef Q_OS_MACOS
        if (result.success && !m_startupSettingsApply)
            loginCompletion = m_loginItems->completionFuture();
#endif
    }
#ifdef Q_OS_WIN
    if (previous.value(kPowerQoSKey) != requestedPowerQoS)
        accepted =
            applySelectValue(SettingsSelectBinding::PowerQoS, requestedPowerQoS.toVariant()) &&
            accepted;
    if (!menuChanges.isEmpty())
        accepted = applyContextMenuSettings(menuChanges, storage::ConfigurationWriteOrigin::Import,
                                            &importedMenuKeys) &&
                   accepted;
#endif
    bool historyChanged = false;
    for (auto it = previous.cbegin(); it != previous.cend(); ++it)
        if (it.key().startsWith(QStringLiteral("capture_history/")) &&
            configuration.value(it.key()) != it.value())
            historyChanged = true;
    if (historyChanged) {
        historyCompletion =
            storage.requestCaptureHistoryPolicyAsync(storage.captureHistoryPolicy());
        accepted = historyCompletion.valid() &&
                   (historyCompletion.wait_for(std::chrono::milliseconds(0)) !=
                        std::future_status::ready ||
                    historyCompletion.get().success) &&
                   accepted;
    }
    if (completion) {
        const QString error =
            languageAvailable ? QString()
                              : QCoreApplication::translate(
                                    "SettingsBackend", "Language %1 is unavailable on this device")
                                    .arg(requestedLanguage);
        *completion = importCompletion(this, {accepted, error}, std::move(loginCompletion),
                                       std::move(historyCompletion));
    }
    emit synchronized();
    return accepted;
}

storage::StorageStatus BuiltInSettingsBackend::storageStatus() const {
    auto status = storage::ApplicationStorage::instance().status();
    status.diagnostics.exporting = status.diagnostics.exporting || m_exportLogsBusy;
    return status;
}

storage::StorageResult BuiltInSettingsBackend::changeStorageDirectory(const QString& directory,
                                                                      bool migrate) {
    return storage::ApplicationStorage::instance().requestDirectoryChange(directory, migrate);
}

void BuiltInSettingsBackend::refreshStorageStatus() {
    diagnostics::DiagnosticsService::instance().requestMaintenance();
    storage::ApplicationStorage::instance().requestStorageUsageRefresh();
}

void BuiltInSettingsBackend::refreshStorageStatusIfStale() {
    storage::ApplicationStorage::instance().requestStorageUsageRefreshIfStale();
}

mouse::Bindings BuiltInSettingsBackend::mouseBindings() const {
    return storage::ApplicationStorage::instance().configuration().mouseBindings();
}
bool BuiltInSettingsBackend::applyMouseOperation(mouse::Action action, mouse::Binding binding) {
    return action != mouse::Action::Back && mouse::allowed(mouse::definition(action), binding) &&
           storage::ApplicationStorage::instance().configuration().setValue(
               mouse::definition(action).key(), mouse::encode(binding));
}

SettingsResetResult BuiltInSettingsBackend::resetSectionWithResults(SettingsSectionReset reset) {
#if !SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (reset == SettingsSectionReset::Translation)
        return false;
#endif
#if !SNOW_SHOT_ENABLE_API_CONFIGURATION
    if (reset == SettingsSectionReset::Server || reset == SettingsSectionReset::CustomAiModels ||
        reset == SettingsSectionReset::TextTranslationConfigurations)
        return false;
#endif
#if !SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    if (reset == SettingsSectionReset::ExtendedTranslation)
        return false;
#endif
    auto& resetConfiguration = storage::ApplicationStorage::instance().configuration();
    const auto resetValues = [&resetConfiguration](const QMap<QString, QJsonValue>& values) {
        return resetConfiguration.setValues(values, storage::ConfigurationWriteOrigin::Reset);
    };
    const auto resetKeys = [&resetConfiguration,
                            &resetValues](std::initializer_list<const char*> keys,
                                          QMap<QString, QJsonValue> values = {}) {
        for (const char* name : keys) {
            const auto key = QString::fromLatin1(name);
            if (storage::ConfigurationSchema::contains(key))
                values.insert(key, resetConfiguration.defaultValue(key));
        }
        return resetValues(values);
    };
    switch (reset) {
    case SettingsSectionReset::ScreenshotMouse:
        return resetValues(mouse::factoryValues(mouse::Category::Screenshot));
    case SettingsSectionReset::PinnedMouse:
        return resetValues(mouse::factoryValues(mouse::Category::Pinned));
    case SettingsSectionReset::WindowsContextMenuShortcuts:
        return applyContextMenuSettings(sectionDefaults(reset),
                                        storage::ConfigurationWriteOrigin::Reset);
    case SettingsSectionReset::ExportTasks: {
        auto defaults = sectionDefaults(reset);
        for (const auto& row : storage::exportTaskRows) {
            const auto scopedKey = storage::exportTaskScopedKey(row.trigger);
            if (!scopedKey.isEmpty() && defaults.contains(row.key.toString()))
                defaults.insert(scopedKey, resetConfiguration.defaultValue(scopedKey));
        }
        return resetValues(defaults);
    }
    case SettingsSectionReset::ScreenshotOutput:
    case SettingsSectionReset::Translation:
    case SettingsSectionReset::Tray:
    case SettingsSectionReset::ScreenRecordingInteraction:
    case SettingsSectionReset::ScreenRecordingOutput:
    case SettingsSectionReset::Server:
    case SettingsSectionReset::TextTranslationConfigurations:
    case SettingsSectionReset::CustomAiModels:
    case SettingsSectionReset::ExtendedTranslation:
    case SettingsSectionReset::ScreenshotCaptureBehavior:
    case SettingsSectionReset::ScreenshotCaptureCompatibility:
    case SettingsSectionReset::ScreenRecordingVideo:
    case SettingsSectionReset::ScreenRecordingAnimation:
    case SettingsSectionReset::ScreenRecordingEncoding:
    case SettingsSectionReset::ImageEditingActionToolbar:
    case SettingsSectionReset::PinToScreenToolbar:
    case SettingsSectionReset::ScreenshotActionToolbar:
        return resetValues(sectionDefaults(reset));
    case SettingsSectionReset::ScreenRecordingActionToolbar: {
        auto defaults = sectionDefaults(reset);
        for (const auto* key :
             {"screen_recording/record_number_keys", "screen_recording/record_letters_and_symbols",
              "screen_recording/record_control_keys",
              "screen_recording/preserve_keyboard_shortcuts",
              "screen_recording/merge_consecutive_text",
              "screen_recording/follow_mouse_smooth_movement",
              "screen_recording/follow_mouse_reduce_jitter",
              "screen_recording/follow_mouse_optimize_full_screen"}) {
            const auto configurationKey = QString::fromLatin1(key);
            defaults.insert(configurationKey,
                            storage::ConfigurationSchema::defaultValue(configurationKey));
        }
        return resetValues(defaults);
    }
    case SettingsSectionReset::GeneralShortcuts:
    case SettingsSectionReset::ScreenshotEditorShortcuts:
    case SettingsSectionReset::ImageRecognitionShortcuts:
    case SettingsSectionReset::AnnotationShortcuts:
    case SettingsSectionReset::ScreenRecordingShortcuts:
    case SettingsSectionReset::PinToScreenShortcuts:
        return storage::setLocalShortcutValuesAtomic(sectionDefaults(reset),
                                                     storage::ConfigurationWriteOrigin::Reset);
    case SettingsSectionReset::Skin: {
        QMap<QString, QJsonValue> defaults;
        for (const auto* key :
             {"interface/skin_path", "interface/skin_position", "interface/toolbar_skin_path",
              "interface/toolbar_skin_position", "interface/tray_menu_skin_path",
              "interface/tray_menu_skin_position", "interface/skin_display_mode",
              "interface/skin_opacity", "interface/skin_blur_level",
              "interface/skin_mask_opacity"}) {
            const QString configurationKey = QString::fromLatin1(key);
            defaults.insert(configurationKey,
                            storage::ConfigurationSchema::defaultValue(configurationKey));
        }
        return resetValues(defaults);
    }
    case SettingsSectionReset::ScreenshotShortcuts:
        return resetKeys(
            {"global_shortcuts/screenshot", "global_shortcuts/screenshot_delay",
             "global_shortcuts/screenshot_fixed", "global_shortcuts/screenshot_ocr",
             "global_shortcuts/screenshot_ocr_copy", "global_shortcuts/screenshot_translation",
             "global_shortcuts/screenshot_scrolling", "global_shortcuts/screenshot_copy",
             "global_shortcuts/screenshot_save", "global_shortcuts/screenshot_quick_save",
             "global_shortcuts/screenshot_pin_window_to_screen",
             "global_shortcuts/screenshot_full_screen",
             "global_shortcuts/screenshot_focused_window",
             "global_shortcuts/screenshot_repeat_last_capture",
             "global_shortcuts/open_capture_history", "screenshot/delay_seconds"});
    case SettingsSectionReset::GlobalMouse: {
        QMap<QString, QJsonValue> values;
        for (const auto& setting : globalMouseActionSettings) {
            const QString key(setting.key);
            if (storage::ConfigurationSchema::contains(key))
                values.insert(key, storage::ConfigurationSchema::defaultValue(key));
        }
        return resetValues(values);
    }
    case SettingsSectionReset::OtherShortcuts:
        return resetKeys(
            {"global_shortcuts/radial_menu", "global_shortcuts/global_canvas",
             "global_shortcuts/stitch_selected_images", "global_shortcuts/split_selected_images",
             "global_shortcuts/edit_selected_images", "global_shortcuts/compress_selected_images",
             "global_shortcuts/translate_selected_text",
             "global_shortcuts/toggle_window_under_cursor_always_on_top",
             "global_shortcuts/toggle_global_hotkeys", "global_shortcuts/toggle_global_mouse",
             "global_shortcuts/toggle_disable_on_focused_fullscreen_window"});
    case SettingsSectionReset::GlobalPinToScreenShortcuts:
        return resetKeys({"global_shortcuts/pin_clipboard_content",
                          "global_shortcuts/restore_last_closed_windows",
                          "global_shortcuts/hide_show_all_windows",
                          "global_shortcuts/pin_selected_files",
                          "global_shortcuts/switch_window_group",
                          "global_shortcuts/open_pin_to_screen_management"});
    case SettingsSectionReset::GeneralSettings:
        return resetKeys({"interface/theme_mode", "interface/theme_primary_color",
                          "interface/app_font", "interface/app_font_size"});
    case SettingsSectionReset::Language:
        return resetKeys({"interface/language"});
    case SettingsSectionReset::HistoryPolicy:
        return storage::ApplicationStorage::instance().requestCaptureHistoryPolicy(
                   defaultHistoryPolicy()) &&
               storage::ApplicationStorage::instance().configuration().setValue(
                   QStringLiteral("capture_history/compression_level"),
                   storage::ConfigurationSchema::defaultValue(
                       QStringLiteral("capture_history/compression_level")));
    case SettingsSectionReset::PinnedHistoryPolicy:
        return storage::ApplicationStorage::instance().requestPinnedWindowPolicy(
                   storage::PinnedWindowPolicy{}) &&
               storage::ApplicationStorage::instance().configuration().setValue(
                   QStringLiteral("pinned_history/compression_level"),
                   storage::ConfigurationSchema::defaultValue(
                       QStringLiteral("pinned_history/compression_level")));
    case SettingsSectionReset::ScreenshotSettings:
        return storage::ApplicationStorage::instance().requestSmartSelectionMode(
                   smartSelectionModeFromId(
                       storage::ConfigurationSchema::defaultValue(
                           QStringLiteral("screenshot_selection/smart_selection"))
                           .toString()),
                   storage::ConfigurationWriteOrigin::Reset) &&
               resetAvailableConfigurationValues({
                   {QStringLiteral("screenshot/keep_annotations_editable_after_pinning_to_screen"),
                    storage::ConfigurationSchema::defaultValue(QStringLiteral(
                        "screenshot/keep_annotations_editable_after_pinning_to_screen"))},
                   {QStringLiteral("screenshot/shutter_sound_notification"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/shutter_sound_notification"))},
                   {QStringLiteral("screenshot/play_shutter_sound_on_export"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/play_shutter_sound_on_export"))},
                   {QStringLiteral("screenshot/auto_recognize_qr_code"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/auto_recognize_qr_code"))},
                   {QStringLiteral("screenshot/confirm_before_exiting_via_shortcut"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/confirm_before_exiting_via_shortcut"))},
                   {QStringLiteral("screenshot/auto_execute_after_text_recognition"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/auto_execute_after_text_recognition"))},
                   {QStringLiteral("screenshot/quick_selection_modification"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/quick_selection_modification"))},
                   {QStringLiteral("screenshot/hidpi_image_scaling"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/hidpi_image_scaling"))},
                   {QStringLiteral("screenshot/selection_resize_mode"),
                    storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("screenshot/selection_resize_mode"))},
               });
    case SettingsSectionReset::ScreenshotInterfaceSettings:
        return resetValues({
            {QStringLiteral("screenshot_ui/selection_transition_animation"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/selection_transition_animation"))},
            {QStringLiteral("screenshot_ui/color_picker_display_mode"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/color_picker_display_mode"))},
            {QStringLiteral("screenshot_ui/selection_border_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/selection_border_color"))},
            {QStringLiteral("screenshot_ui/selection_mask_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/selection_mask_color"))},
            {QStringLiteral("screenshot_ui/shortcut_hint_opacity"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/shortcut_hint_opacity"))},
            {QStringLiteral("screenshot_ui/area_type_hint_enabled"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/area_type_hint_enabled"))},
            {QStringLiteral("screenshot_ui/show_guides_by_default"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/show_guides_by_default"))},
            {QStringLiteral("screenshot_ui/adaptive_guide_colors"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/adaptive_guide_colors"))},
            {QStringLiteral("screenshot_ui/cursor_guide_line_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/cursor_guide_line_color"))},
            {QStringLiteral("screenshot_ui/selection_center_guide_line_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/selection_center_guide_line_color"))},
            {QStringLiteral("screenshot_ui/selection_grid_guide_line_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/selection_grid_guide_line_color"))},
            {QStringLiteral("screenshot_ui/monitor_center_guide_line_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/monitor_center_guide_line_color"))},
            {QStringLiteral("screenshot_ui/color_picker_center_guide_line_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/color_picker_center_guide_line_color"))},
            {QStringLiteral("screenshot_ui/show_edit_selection_toolbar"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_ui/show_edit_selection_toolbar"))},
        });
    case SettingsSectionReset::TextRecognitionBehavior:
        return resetValues({
            {QStringLiteral("text_recognition/show_original_image_preview"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/show_original_image_preview"))},
            {QStringLiteral("text_recognition/save_recognition_result_as_image"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/save_recognition_result_as_image"))},
            {QStringLiteral("text_recognition/default_formatting"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/default_formatting"))},
            {QStringLiteral("text_recognition/default_punctuation"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/default_punctuation"))},
        });
    case SettingsSectionReset::TextRecognitionInterfaceSettings:
        return resetValues({
            {QStringLiteral("text_recognition/fill_style"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/fill_style"))},
            {QStringLiteral("text_recognition/show_text_highlighting"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/show_text_highlighting"))},
        });
    case SettingsSectionReset::Toolbar:
        return resetKeys({"screenshot_ui/toolbar_size", "screenshot_ui/toolbar_tooltip_delay"});
    case SettingsSectionReset::DrawingToolbar:
        return resetValues({
            {QStringLiteral("screenshot_toolbar/layout"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screenshot_toolbar/layout"))},
        });
    case SettingsSectionReset::DrawingQuickSelection:
        return storage::setDrawingStyleValues(
            {
                {QStringLiteral("drawing/sync_tool_colors"), false},
                {QStringLiteral("drawing/shared_tool_color"), QString()},
                {QStringLiteral("screenshot/stroke_color_presets"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("screenshot/stroke_color_presets"))},
                {QStringLiteral("screenshot/fill_color_presets"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("screenshot/fill_color_presets"))},
                {QStringLiteral("screenshot/highlight_color_presets"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("screenshot/highlight_color_presets"))},
                {QStringLiteral("drawing/automatically_select_newly_created_elements"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/automatically_select_newly_created_elements"))},
                {QStringLiteral("drawing/automatic_selection_excluded_tools"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/automatic_selection_excluded_tools"))},
                {QStringLiteral("drawing/quick_selection_disabled_tools"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/quick_selection_disabled_tools"))},
                {QStringLiteral("drawing/delete_text_after_cursor"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/delete_text_after_cursor"))},
                {QStringLiteral("drawing/cursor_stroke_preview"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/cursor_stroke_preview"))},
                {QStringLiteral("drawing/remember_last_used_tool"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/remember_last_used_tool"))},
                {QStringLiteral("drawing/always_show_first_toolbar_group_button"),
                 storage::ConfigurationSchema::defaultValue(
                     QStringLiteral("drawing/always_show_first_toolbar_group_button"))},
            },
            storage::ConfigurationWriteOrigin::Reset);
    case SettingsSectionReset::PinTextStyle:
    case SettingsSectionReset::PinImageRendering:
        return resetValues(sectionDefaults(reset));
    case SettingsSectionReset::PinToScreen:
        return resetValues({
            {QStringLiteral("pin_to_screen/border_width"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/border_width"))},
            {QStringLiteral("pin_to_screen/show_border_by_default"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/show_border_by_default"))},
            {QStringLiteral("pin_to_screen/show_shadow_by_default"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/show_shadow_by_default"))},
            {QStringLiteral("pin_to_screen/shadow_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/shadow_color"))},
            {QStringLiteral("pin_to_screen/shadow_active_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/shadow_active_color"))},
            {QStringLiteral("pin_to_screen/locked_shadow_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/locked_shadow_color"))},
            {QStringLiteral("pin_to_screen/border_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/border_color"))},
            {QStringLiteral("pin_to_screen/border_active_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/border_active_color"))},
            {QStringLiteral("pin_to_screen/locked_border_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/locked_border_color"))},
        });
    case SettingsSectionReset::PinToScreenBehavior:
        return resetValues({
            {QStringLiteral("pin_to_screen/shake_window_to_hide_others"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/shake_window_to_hide_others"))},
            {QStringLiteral("pin_to_screen/mouse_wheel_opacity_step"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/mouse_wheel_opacity_step"))},
            {QStringLiteral("pin_to_screen/mouse_wheel_zoom_step"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/mouse_wheel_zoom_step"))},
            {QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/exit_annotation_mode_before_closing"))},
            {QStringLiteral("pin_to_screen/confirm_before_closing_window"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/confirm_before_closing_window"))},
            {QStringLiteral("pin_to_screen/confirm_before_destroying_window"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/confirm_before_destroying_window"))},
            {QStringLiteral("pin_to_screen/show_window_buttons"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/show_window_buttons"))},
            {QStringLiteral("pin_to_screen/duplicate_content_action"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/duplicate_content_action"))},
            {QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode"))},
            {QStringLiteral("pin_to_screen/text_selection_on_recognition_results"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/text_selection_on_recognition_results"))},
            {QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"))},
            {QStringLiteral("pin_to_screen/automatic_text_recognition"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/automatic_text_recognition"))},
            {QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"))},
            {QStringLiteral("pin_to_screen/auto_resize_window"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/auto_resize_window"))},
            {QStringLiteral("pin_to_screen/ignore_image_processing_on_export"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("pin_to_screen/ignore_image_processing_on_export"))},
        });
    case SettingsSectionReset::FloatingToolbar:
        return resetValues({
            {QStringLiteral("floating_toolbar/enabled"), false},
            {QStringLiteral("floating_toolbar/mode"),
             resetConfiguration.defaultValue(QStringLiteral("floating_toolbar/mode"))},
            {QStringLiteral("floating_toolbar/drop_behavior"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("floating_toolbar/drop_behavior"))},
            {QStringLiteral("floating_toolbar/hide_in_fullscreen"), true},
            {QStringLiteral("floating_toolbar/hide_during_capture"), true},
            {QStringLiteral("floating_toolbar/layout"),
             storage::ConfigurationSchema::defaultValue(QStringLiteral("floating_toolbar/layout"))},
            {QStringLiteral("floating_toolbar/opacity"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("floating_toolbar/opacity"))},
        });
    case SettingsSectionReset::RadialMenu:
        return resetValues({
            {storage::radialMenuLayoutKey(),
             storage::ConfigurationSchema::defaultValue(storage::radialMenuLayoutKey())},
            {storage::radialMenuButtonSizeKey(),
             storage::ConfigurationSchema::defaultValue(storage::radialMenuButtonSizeKey())},
        });
    case SettingsSectionReset::ScreenRecording:
        return resetValues({
            {QStringLiteral("screen_recording/microphone_gain_db"), 0},
            {QStringLiteral("screen_recording/system_audio_gain_db"), 0},
            {QStringLiteral("screen_recording/post_processing_enabled"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/post_processing_enabled"))},
            {QStringLiteral("screen_recording/post_processing_effect"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/post_processing_effect"))},
            {QStringLiteral("screen_recording/progress_bar_size"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/progress_bar_size"))},
            {QStringLiteral("screen_recording/progress_bar_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/progress_bar_color"))},
            {QStringLiteral("screen_recording/clarity"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/clarity"))},
            {QStringLiteral("screen_recording/frame_rate"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/frame_rate"))},
            {QStringLiteral("screen_recording/animated_image_clarity"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/animated_image_clarity"))},
            {QStringLiteral("screen_recording/animated_image_frame_rate"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/animated_image_frame_rate"))},
            {QStringLiteral("screen_recording/loop_animated_images"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/loop_animated_images"))},
            {QStringLiteral("screen_recording/separate_audio_tracks"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/separate_audio_tracks"))},
            {QStringLiteral("screen_recording/output_format"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/output_format"))},
            {QStringLiteral("screen_recording/last_trim_export_format"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/last_trim_export_format"))},
            {QStringLiteral("screen_recording/mouse_trail_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_trail_color"))},
            {QStringLiteral("screen_recording/mouse_click_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_click_color"))},
            {QStringLiteral("screen_recording/mouse_trail_duration_ms"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_trail_duration_ms"))},
            {QStringLiteral("screen_recording/enable_webcam"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/enable_webcam"))},
            {QStringLiteral("screen_recording/follow_mouse"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/follow_mouse"))},
            {QStringLiteral("screen_recording/follow_mouse_smooth_movement"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/follow_mouse_smooth_movement"))},
            {QStringLiteral("screen_recording/follow_mouse_reduce_jitter"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/follow_mouse_reduce_jitter"))},
            {QStringLiteral("screen_recording/follow_mouse_optimize_full_screen"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/follow_mouse_optimize_full_screen"))},
            {QStringLiteral("screen_recording/webcam_size"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_size"))},
            {QStringLiteral("screen_recording/webcam_frame_rate"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_frame_rate"))},
            {QStringLiteral("screen_recording/webcam_orientation"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_orientation"))},
            {QStringLiteral("screen_recording/webcam_offset_left"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_offset_left"))},
            {QStringLiteral("screen_recording/webcam_offset_bottom"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_offset_bottom"))},
            {QStringLiteral("screen_recording/webcam_shape"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/webcam_shape"))},
            {QStringLiteral("screen_recording/keyboard_size"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/keyboard_size"))},
            {QStringLiteral("screen_recording/keyboard_background_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/keyboard_background_color"))},
            {QStringLiteral("screen_recording/keyboard_foreground_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/keyboard_foreground_color"))},
            {QStringLiteral("screen_recording/record_number_keys"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/record_number_keys"))},
            {QStringLiteral("screen_recording/record_letters_and_symbols"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/record_letters_and_symbols"))},
            {QStringLiteral("screen_recording/record_control_keys"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/record_control_keys"))},
            {QStringLiteral("screen_recording/preserve_keyboard_shortcuts"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/preserve_keyboard_shortcuts"))},
            {QStringLiteral("screen_recording/merge_consecutive_text"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/merge_consecutive_text"))},
            {QStringLiteral("screen_recording/show_keyboard"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/show_keyboard"))},
            {QStringLiteral("screen_recording/mouse_highlight_enabled"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_highlight_enabled"))},
            {QStringLiteral("screen_recording/record_mouse_clicks"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/record_mouse_clicks"))},
            {QStringLiteral("screen_recording/record_mouse_scrolling"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/record_mouse_scrolling"))},
            {QStringLiteral("screen_recording/mouse_highlight_color"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_highlight_color"))},
            {QStringLiteral("screen_recording/mouse_highlight_radius"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_highlight_radius"))},
            {QStringLiteral("screen_recording/show_cursor"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/show_cursor"))},
            {QStringLiteral("screen_recording/encoder"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/encoder"))},
            {QStringLiteral("screen_recording/encoding_preset"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/encoding_preset"))},
            {QStringLiteral("screen_recording/export_encoding_preset"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/export_encoding_preset"))},
            {QStringLiteral("screen_recording/microphone_device_id"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/microphone_device_id"))},
            {QStringLiteral("screen_recording/microphone_noise_reduction"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/microphone_noise_reduction"))},
            {QStringLiteral("screen_recording/audio_quality"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/audio_quality"))},
            {QStringLiteral("screen_recording/video_quality"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/video_quality"))},
            {QStringLiteral("screen_recording/mouse_effects_frame_rate"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("screen_recording/mouse_effects_frame_rate"))},
        });
    case SettingsSectionReset::SilentExecution:
    case SettingsSectionReset::GlobalShortcuts:
        return resetAvailableConfigurationValues(sectionDefaults(reset));
    case SettingsSectionReset::SystemGeneral: {
        const auto& configuration = storage::ApplicationStorage::instance().configuration();
        SettingsResetResult resetResult(true);
#ifdef Q_OS_WIN
        const bool menuReset = applyContextMenuSettings(
            {{kContextMenuModeKey, configuration.defaultValue(kContextMenuModeKey)},
             {kContextMenuOptionsKey, configuration.defaultValue(kContextMenuOptionsKey)},
             {kContextMenuMergeKey, configuration.defaultValue(kContextMenuMergeKey)}},
            storage::ConfigurationWriteOrigin::Reset);
        resetResult.fields.insert(QStringLiteral("system.context-menu-merge"), {menuReset, {}});
        resetResult.fields.insert(QStringLiteral("system.context-menu-options"), {menuReset, {}});
        resetResult.fields.insert(QStringLiteral("system.context-menu-mode"), {menuReset, {}});
#endif
        if (app::distribution::isStoreManaged()) {
            return resetResult;
        }
        emit synchronized();
        const auto result = applyStartupSettings(
            configuration.defaultValue(QStringLiteral("system/auto_start_at_boot")).toBool(),
            false);
        resetResult.fields.insert(QStringLiteral("system.auto-start-at-boot"),
                                  {result.success, result.error});
#ifdef Q_OS_MACOS
        if (result.success && m_loginItems->pending())
            resetResult.fields[QStringLiteral("system.auto-start-at-boot")].pendingValue =
                configuration.defaultValue(QStringLiteral("system/auto_start_at_boot")).toBool();
#endif
#ifdef Q_OS_WIN
        resetResult.fields.insert(QStringLiteral("system.launch-as-administrator"),
                                  {result.success, result.error});
#endif
        if (!result.success)
            emit operationMessage(result.error, false);
        emit synchronized();
        resetResult.fields.insert(
            QStringLiteral("updates.mode"),
            {applySelectValue(
                 SettingsSelectBinding::UpdateMode,
                 configuration.defaultValue(QStringLiteral("updates/mode")).toVariant()),
             {}});
        return resetResult;
    }
    // Capture API choices have a schema-level reset even on macOS, which omits
    // the selectors. Only reset UI inclusion preferences exposed by this device.
    case SettingsSectionReset::ScreenRecordingCapture:
        return resetKeys({"screen_recording/api_mode"}, sectionDefaults(reset));
    case SettingsSectionReset::ScreenshotCapture:
        return resetKeys({"screenshot/api_mode", "screenshot/window_element_api",
                          "screenshot/restore_original_screen_colors"},
                         sectionDefaults(SettingsSectionReset::ScreenshotCaptureBehavior));
    case SettingsSectionReset::Network:
        return resetValues({
            {QStringLiteral("network/proxy"),
             storage::ConfigurationSchema::defaultValue(QStringLiteral("network/proxy"))},
            {QStringLiteral("network/http_proxy"),
             storage::ConfigurationSchema::defaultValue(QStringLiteral("network/http_proxy"))},
        });
    case SettingsSectionReset::SystemSettings: {
#ifdef Q_OS_MACOS
        return resetValues({
            {QStringLiteral("system/application_qos"),
             storage::ConfigurationSchema::defaultValue(QStringLiteral("system/application_qos"))},
            {QStringLiteral("system/memory_optimization_policy"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("system/memory_optimization_policy"))},
        });
#else
        auto& storage = storage::ApplicationStorage::instance();
        if (!storage.isInitialized()) {
            static_cast<void>(storage.initialize());
        }
        const auto previous =
            applicationPriorityForValue(storage.configuration()
                                            .value(QStringLiteral("system/application_priority"))
                                            .toString());
        const auto priority =
            applicationPriorityForValue(storage::ConfigurationSchema::defaultValue(
                                            QStringLiteral("system/application_priority"))
                                            .toString());
        QMap<QString, QJsonValue> defaults{
            {QStringLiteral("system/application_priority"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("system/application_priority"))},
        };
        const bool priorityApplied = priority.has_value() && applyApplicationPriority(*priority);
        bool runtimeAccepted = priorityApplied;
#ifdef Q_OS_WIN
        defaults.insert(QStringLiteral("system/memory_optimization_policy"),
                        storage::ConfigurationSchema::defaultValue(
                            QStringLiteral("system/memory_optimization_policy")));
        const auto defaultPowerQoS = storage::ConfigurationSchema::defaultValue(kPowerQoSKey);
        defaults.insert(kPowerQoSKey, defaultPowerQoS);
        const QString previousPowerQoS = storage.configuration().value(kPowerQoSKey).toString();
        const bool changePowerQoS = previousPowerQoS != defaultPowerQoS.toString();
        if (priorityApplied && changePowerQoS)
            runtimeAccepted = platform::windows::applyProcessPowerQoS(defaultPowerQoS.toString());
#endif
        const bool accepted = runtimeAccepted && resetValues(defaults);
        if (accepted) {
            emit synchronized();
        } else {
#ifdef Q_OS_WIN
            if (runtimeAccepted && changePowerQoS)
                static_cast<void>(platform::windows::applyProcessPowerQoS(previousPowerQoS));
#endif
            if (previous.has_value())
                static_cast<void>(applyApplicationPriority(*previous));
        }
        return accepted;
#endif
    }
    case SettingsSectionReset::TextRecognition: {
        const bool accepted = resetValues({
            {QStringLiteral("text_recognition/resident_process"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/resident_process"))},
            {QStringLiteral("text_recognition/model_hot_start"), false},
            {QStringLiteral("text_recognition/hardware_acceleration"), false},
            {QStringLiteral("text_recognition/model_type"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/model_type"))},
            {QStringLiteral("text_recognition/text_detection_processing"),
             storage::ConfigurationSchema::defaultValue(
                 QStringLiteral("text_recognition/text_detection_processing"))},
        });
        if (accepted) {
            emit synchronized();
        }
        return accepted;
    }
    case SettingsSectionReset::None:
        return true;
    }
    return false;
}

} // namespace snow_shot::presentation::settings
