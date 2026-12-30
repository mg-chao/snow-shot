#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/globalshortcutmanager.h"

#include "globalshortcutbackend_p.h"

#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/presentation/focusedinputcontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QHash>
#include <QJsonDocument>
#include <QSet>

#include "snow_shot/presentation/globalactiontraits.h"
#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace snow_shot::presentation {
namespace {

constexpr int MAX_SHORTCUTS_PER_ACTION = 2;
constexpr int FIRST_REGISTRATION_ID = 0x2200;
constexpr int LAST_REGISTRATION_ID = 0xBFFF;
// Conflict winners depend on this order. State arrays use the catalog index.
constexpr std::array ALL_ACTIONS = {
    GlobalShortcutAction::Screenshot,
    GlobalShortcutAction::ScreenshotDelay,
    GlobalShortcutAction::ScreenshotPinToScreen,
    GlobalShortcutAction::ScreenshotOcr,
    GlobalShortcutAction::ScreenshotOcrCopy,
    GlobalShortcutAction::ScreenshotTranslation,
    GlobalShortcutAction::ScreenshotScrolling,
    GlobalShortcutAction::ScreenshotCopy,
    GlobalShortcutAction::ScreenshotSave,
    GlobalShortcutAction::ScreenshotQuickSave,
    GlobalShortcutAction::ScreenshotPinWindowToScreen,
    GlobalShortcutAction::ScreenshotFullScreen,
    GlobalShortcutAction::ScreenshotFocusedWindow,
    GlobalShortcutAction::ScreenshotRepeatLastCapture,
    GlobalShortcutAction::ScreenRecord,
    GlobalShortcutAction::ScreenRecordCopy,
    GlobalShortcutAction::OpenScreenRecordingFolder,
    GlobalShortcutAction::OpenCaptureHistory,
    GlobalShortcutAction::OpenPinToScreenManagement,
    GlobalShortcutAction::RadialMenu,
    GlobalShortcutAction::GlobalCanvas,
    GlobalShortcutAction::StitchSelectedImages,
    GlobalShortcutAction::SplitSelectedImages,
    GlobalShortcutAction::EditSelectedImages,
    GlobalShortcutAction::CompressSelectedImages,
    GlobalShortcutAction::SwitchWindowGroup,
    GlobalShortcutAction::OpenSettings,
    GlobalShortcutAction::PinClipboardContent,
    GlobalShortcutAction::TranslateSelectedText,
    GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop,
    GlobalShortcutAction::PinSelectedFiles,
    GlobalShortcutAction::RestoreLastClosedWindows,
    GlobalShortcutAction::HideShowAllWindows,
    GlobalShortcutAction::ToggleGlobalShortcuts,
    GlobalShortcutAction::ToggleGlobalMouse,
    GlobalShortcutAction::ToggleFocusedWindowRules,
};

static_assert(
    [] {
        std::array<bool, globalActionTraitsCatalog.size()> seen{};
        for (const auto action : ALL_ACTIONS) {
            const auto index = static_cast<std::size_t>(action);
            if (index >= seen.size() || seen[index])
                return false;
            seen[index] = true;
        }
        return ALL_ACTIONS.size() == seen.size();
    }(),
    "Every global action must have exactly one conflict priority");

constexpr std::size_t actionIndex(GlobalShortcutAction action) {
    return static_cast<std::size_t>(action);
}

shortcuts::ShortcutBindingList canonicalBindings(const shortcuts::ShortcutBindingList& bindings) {
    shortcuts::ShortcutBindingList result;
    for (const auto& binding : bindings) {
        const auto canonical = shortcuts::canonicalBinding(binding);
        const bool duplicate =
            std::any_of(result.cbegin(), result.cend(), [&canonical](const auto& existing) {
                return shortcuts::bindingsConflict(existing, canonical,
                                                   shortcuts::ShortcutPolicy::Native);
            });
        if (canonical.portableText.isEmpty() || duplicate) {
            continue;
        }
        result.push_back(canonical);
        if (result.size() >= MAX_SHORTCUTS_PER_ACTION) {
            break;
        }
    }
    return result;
}

QString runtimeIdentityKey(const shortcuts::ShortcutBinding& binding) {
    const shortcuts::ShortcutIdentity identity =
        shortcuts::effectiveIdentity(binding, shortcuts::ShortcutPolicy::Native);
    const QString key = identity.physicalKey.has_value()
                            ? QStringLiteral("p:%1").arg(*identity.physicalKey)
                            : QStringLiteral("q:%1").arg(static_cast<int>(identity.key));
    return key + QStringLiteral(":m:%1").arg(static_cast<int>(identity.modifiers));
}

QString ownerKey(GlobalShortcutAction action, const shortcuts::ShortcutBinding& binding) {
    const QByteArray serialized =
        QJsonDocument(shortcuts::shortcutBindingToJson(binding)).toJson(QJsonDocument::Compact);
    return QString::number(actionIndex(action)) + QChar(0x1F) + QString::fromUtf8(serialized);
}

bool bindingResultsEqual(const GlobalShortcutBindingResult& first,
                         const GlobalShortcutBindingResult& second) {
    return first.binding == second.binding && first.shortcut == second.shortcut &&
           first.registered == second.registered && first.failureReason == second.failureReason &&
           first.nativeErrorCode == second.nativeErrorCode &&
           first.conflictingAction == second.conflictingAction;
}

bool statesEqual(const GlobalShortcutRegistrationState& first,
                 const GlobalShortcutRegistrationState& second) {
    if (first.action != second.action || first.shortcuts != second.shortcuts ||
        first.status != second.status || first.bindings.size() != second.bindings.size()) {
        return false;
    }
    for (int index = 0; index < first.bindings.size(); ++index) {
        if (!bindingResultsEqual(first.bindings[index], second.bindings[index])) {
            return false;
        }
    }
    return true;
}

GlobalShortcutStatus aggregateStatus(const QVector<GlobalShortcutBindingResult>& bindings) {
    if (bindings.isEmpty()) {
        return GlobalShortcutStatus::Unset;
    }
    const int registered = static_cast<int>(std::count_if(
        bindings.cbegin(), bindings.cend(), [](const auto& item) { return item.registered; }));
    if (registered == bindings.size()) {
        return GlobalShortcutStatus::Registered;
    }
    return registered > 0 ? GlobalShortcutStatus::PartiallyRegistered
                          : GlobalShortcutStatus::Failed;
}

GlobalShortcutValidationResult invalidValidation(const shortcuts::ShortcutBinding& binding,
                                                 GlobalShortcutFailureReason reason) {
    GlobalShortcutValidationResult result;
    result.binding = binding;
    result.shortcut = binding.portableText;
    result.supported = false;
    result.failureReason = reason;
    return result;
}

} // namespace

class GlobalShortcutManager::Impl {
  public:
    struct ActiveRegistration {
        GlobalShortcutAction action = GlobalShortcutAction::Screenshot;
        shortcuts::ShortcutBinding binding;
        int registrationId = 0;
    };

    Impl(GlobalShortcutManager& owner, std::unique_ptr<GlobalShortcutBackend> backend,
         FocusedInputController* focus)
        : q(owner), m_backend(backend != nullptr ? std::move(backend)
                                                 : createPlatformGlobalShortcutBackend()),
          m_focus(focus) {
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            m_states[actionIndex(action)].action = action;
        }
        m_backend->setActivationHandler([this](int registrationId) {
            const auto key = m_registrationKeysById.value(registrationId);
            const auto active = m_activeRegistrations.constFind(key);
            if (active == m_activeRegistrations.cend())
                return;
            const auto action = active->action;
            if (m_focus && ownershipDependsOnFocus(*active) && !m_focus->refreshShortcutFocus())
                return;
            // Refreshing can release this ID or transfer the binding to another action.
            if (m_registrationKeysById.value(registrationId) != key ||
                !registrationEligible(action, focusSuppressed()))
                return;
            emit q.bindingActivated(action, registrationId);
            emit q.activated(action);
        });
        m_backend->setAvailabilityChangedHandler([this](const QList<int>& invalidatedIds) {
            for (int id : invalidatedIds) {
                const auto entry = m_registrationKeysById.find(id);
                if (entry == m_registrationKeysById.end()) {
                    continue;
                }
                m_activeRegistrations.remove(*entry);
                m_registrationKeysById.erase(entry);
                m_backend->unregisterShortcut(id);
            }
            reconcile();
        });
    }

    ~Impl() {
        m_backend->setAvailabilityChangedHandler({});
        unregisterAll();
        m_backend->setActivationHandler({});
    }

    void reloadBinding(GlobalShortcutAction action) {
        m_shortcuts[actionIndex(action)] =
            canonicalBindings(storage::GlobalShortcutSettings().bindings(action));
    }

    void applyUpdate(const GlobalInputUpdate& update) {
        for (const auto action : update.shortcutActions)
            reloadBinding(action);
        if (update.shortcutEligibilityChanged || !update.shortcutActions.isEmpty())
            reconcile();
    }

    void initialize() {
        if (m_initialized) {
            return;
        }
        observeGlobalInputs(m_focus, &q, [this](const auto& update) { applyUpdate(update); });
        for (const auto action : ALL_ACTIONS)
            reloadBinding(action);
        m_initialized = true;
        reconcile();
    }

    bool setShortcuts(GlobalShortcutAction action, const shortcuts::ShortcutBindingList& bindings) {
        if (!m_initialized) {
            initialize();
        }
        return storage::GlobalShortcutSettings().setBindings(action, canonicalBindings(bindings));
    }

    GlobalShortcutValidationResult
    validateShortcut(std::optional<GlobalShortcutAction> owner,
                     const shortcuts::ShortcutBinding& requested) const {
        const auto binding = shortcuts::canonicalBinding(requested);
        if (binding.portableText.isEmpty()) {
            return invalidValidation(binding, GlobalShortcutFailureReason::InvalidShortcut);
        }
        GlobalShortcutValidationResult validation = m_backend->validateShortcut(binding);
        validation.binding = binding;
        validation.shortcut = binding.portableText;
        if (!validation.supported || !owner) {
            return validation;
        }
        const auto registered = conflictingAction(*owner, binding);
        if (!registered)
            return validation;

        auto conflict = invalidValidation(binding, GlobalShortcutFailureReason::AlreadyInUse);
        // The registration popup acts on the current winner alone. A transfer
        // must also release saved contenders that would claim the key next.
        conflict.conflictOwners.append(*registered);
        for (const auto action : ALL_ACTIONS) {
            if (action == *owner || action == *registered || !globalActionSupportedInBuild(action))
                continue;
            if (std::ranges::any_of(m_shortcuts[actionIndex(action)], [&](const auto& other) {
                    return shortcuts::bindingsConflict(other, binding,
                                                       shortcuts::ShortcutPolicy::Native);
                }))
                conflict.conflictOwners.append(action);
        }
        return conflict;
    }

    std::optional<GlobalShortcutAction>
    conflictingAction(GlobalShortcutAction requester,
                      const shortcuts::ShortcutBinding& binding) const {
        bool removedRegisteredBinding = false;
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            const auto& state = m_states[actionIndex(action)];
            const auto& desired = m_shortcuts[actionIndex(action)];
            for (const auto& existing : state.bindings) {
                if (!existing.registered ||
                    !shortcuts::bindingsConflict(existing.binding, binding,
                                                 shortcuts::ShortcutPolicy::Native)) {
                    continue;
                }
                if (desired.contains(existing.binding)) {
                    if (action != requester) {
                        return action;
                    }
                } else {
                    removedRegisteredBinding = true;
                }
            }
        }

        // Suspension retains the last native results. Once a registered binding is removed,
        // a previously blocked assignment can claim its identity at the next reconciliation.
        if (m_suspensions.isEmpty() || !removedRegisteredBinding) {
            return std::nullopt;
        }
        const auto winner = priorityOwner(binding, focusSuppressed());
        return winner == requester ? std::nullopt : winner;
    }

    std::optional<GlobalShortcutAction> priorityOwner(const shortcuts::ShortcutBinding& binding,
                                                      bool suppressed) const {
        const auto identity = runtimeIdentityKey(binding);
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            const auto& desired = m_shortcuts[actionIndex(action)];
            if (registrationEligible(action, suppressed) &&
                std::ranges::any_of(desired, [&identity](const auto& candidate) {
                    return runtimeIdentityKey(candidate) == identity;
                })) {
                return action;
            }
        }
        return std::nullopt;
    }

    GlobalShortcutRegistrationState state(GlobalShortcutAction action) const {
        if (!globalActionTraits(action))
            return {};
        auto result = m_states[actionIndex(action)];
        if (!m_initialized && storage::ApplicationStorage::instance().isInitialized()) {
            // The settings service can read and write before native registration starts.
            result.shortcuts =
                canonicalBindings(storage::GlobalShortcutSettings().bindings(action));
        } else if (!m_suspensions.isEmpty()) {
            const auto& desired = m_shortcuts[actionIndex(action)];
            if (result.shortcuts != desired) {
                result.shortcuts = desired;
                result.bindings.removeIf(
                    [&desired](const auto& binding) { return !desired.contains(binding.binding); });
                if (desired.isEmpty()) {
                    result.status = GlobalShortcutStatus::Unset;
                } else if (result.status != GlobalShortcutStatus::Disabled &&
                           result.bindings.size() == desired.size()) {
                    result.status = aggregateStatus(result.bindings);
                }
            }
        }
        return result;
    }

    RegistrationSuspensionHandle suspendRegistrations() {
        const RegistrationSuspensionHandle handle = m_nextSuspensionHandle++;
        const bool firstSuspension = m_suspensions.isEmpty();
        m_suspensions.insert(handle);
        if (firstSuspension) {
            unregisterAll();
            emit q.registrationsSuspended();
        }
        return handle;
    }

    void resumeRegistrations(RegistrationSuspensionHandle handle) {
        if (!m_suspensions.remove(handle) || !m_suspensions.isEmpty()) {
            return;
        }
        reconcile();
    }

    int allocateRegistrationId() {
        const int capacity = LAST_REGISTRATION_ID - FIRST_REGISTRATION_ID + 1;
        for (int attempt = 0; attempt < capacity; ++attempt) {
            const int candidate = m_nextRegistrationId++;
            if (m_nextRegistrationId > LAST_REGISTRATION_ID) {
                m_nextRegistrationId = FIRST_REGISTRATION_ID;
            }
            if (!m_registrationKeysById.contains(candidate)) {
                return candidate;
            }
        }
        return 0;
    }

    void unregisterAll() {
        for (const auto& registration : std::as_const(m_activeRegistrations)) {
            m_backend->unregisterShortcut(registration.registrationId);
        }
        m_activeRegistrations.clear();
        m_registrationKeysById.clear();
    }

    bool actionAvailable(GlobalShortcutAction action) const {
        if (!globalActionSupportedInBuild(action))
            return false;
        if (action != GlobalShortcutAction::TranslateSelectedText) {
            return true;
        }
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
        return storage::ExtendedFeaturesSettings().translationPageEnabled();
#else
        return false;
#endif
    }

    bool bypassesFocus(GlobalShortcutAction action) const {
        return controlsGlobalShortcutGates(action) ||
               (action == GlobalShortcutAction::GlobalCanvas && m_globalCanvasActive);
    }

    bool focusSuppressed() const {
        return m_focus && m_focus->shortcutsSuppressed();
    }

    bool registrationEligible(GlobalShortcutAction action, bool suppressed) const {
        // Gate controls can undo manual disablement. An active canvas also remains
        // dismissible while an external window is suppressing ordinary shortcuts.
        return actionAvailable(action) &&
               (controlsGlobalShortcutGates(action) ||
                (m_globalShortcutsEnabled && (!suppressed || bypassesFocus(action))));
    }

    bool ownershipDependsOnFocus(const ActiveRegistration& active) const {
        if (!bypassesFocus(active.action))
            return true;
        // An exempt action can temporarily own a suppressed higher-priority binding.
        // Independent controls must remain usable even while focus is unstable.
        return m_globalShortcutsEnabled && focusSuppressed() &&
               priorityOwner(active.binding, false) != active.action;
    }

    void reconcile() {
        if (!m_initialized)
            return;
        if (!m_suspensions.isEmpty()) {
            return;
        }
        const bool suppressed = focusSuppressed();
        QHash<QString, GlobalShortcutAction> winnerByIdentity;
        QSet<QString> desiredOwnerKeys;
        QSet<QString> duplicateOwnerKeys;
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            if (!registrationEligible(action, suppressed)) {
                continue;
            }
            for (const auto& binding : m_shortcuts[actionIndex(action)]) {
                const QString activeOwner = ownerKey(action, binding);
                const QString identity = runtimeIdentityKey(binding);
                if (winnerByIdentity.contains(identity)) {
                    duplicateOwnerKeys.insert(activeOwner);
                } else {
                    winnerByIdentity.insert(identity, action);
                    desiredOwnerKeys.insert(activeOwner);
                }
            }
        }

        const QList<QString> activeKeys = m_activeRegistrations.keys();
        for (const QString& key : activeKeys) {
            if (!desiredOwnerKeys.contains(key)) {
                const ActiveRegistration registration = m_activeRegistrations.take(key);
                m_registrationKeysById.remove(registration.registrationId);
                m_backend->unregisterShortcut(registration.registrationId);
            }
        }

        auto registrations = m_backend->registrationBatch();
        std::array<GlobalShortcutRegistrationState, ALL_ACTIONS.size()> nextStates;
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            auto& state = nextStates[actionIndex(action)];
            state.action = action;
            state.shortcuts = m_shortcuts[actionIndex(action)];
            if (!actionAvailable(action)) {
                state.status = GlobalShortcutStatus::Unset;
                continue;
            }
            const bool eligible = registrationEligible(action, suppressed);
            for (const auto& bindingValue : state.shortcuts) {
                GlobalShortcutBindingResult binding;
                binding.binding = bindingValue;
                binding.shortcut = bindingValue.portableText;
                if (!eligible) {
                    state.bindings.push_back(binding);
                    continue;
                }
                const QString activeOwner = ownerKey(action, bindingValue);
                if (duplicateOwnerKeys.contains(activeOwner)) {
                    binding.failureReason = GlobalShortcutFailureReason::AlreadyInUse;
                    const auto winner = winnerByIdentity.value(runtimeIdentityKey(bindingValue));
                    const auto& winningBindings = nextStates[actionIndex(winner)].bindings;
                    if (std::any_of(winningBindings.cbegin(), winningBindings.cend(),
                                    [&bindingValue](const auto& existing) {
                                        return existing.registered &&
                                               shortcuts::bindingsConflict(
                                                   existing.binding, bindingValue,
                                                   shortcuts::ShortcutPolicy::Native);
                                    })) {
                        binding.conflictingAction = winner;
                    }
                    state.bindings.push_back(binding);
                    continue;
                }
                if (m_activeRegistrations.contains(activeOwner)) {
                    binding.registered = true;
                    state.bindings.push_back(binding);
                    continue;
                }
                const int registrationId = allocateRegistrationId();
                if (registrationId == 0) {
                    binding.failureReason = GlobalShortcutFailureReason::SystemError;
                    state.bindings.push_back(binding);
                    continue;
                }
                const auto result = registrations.add(registrationId, bindingValue);
                binding.registered = result.registered;
                binding.failureReason = result.failureReason;
                binding.nativeErrorCode = result.nativeErrorCode;
                diagnostics::logEvent(
                    QStringLiteral("snow_shot.shortcuts"), QStringLiteral("shortcut.registration"),
                    {{QStringLiteral("operation"), QString::number(registrationId)},
                     {QStringLiteral("code"), result.nativeErrorCode},
                     {QStringLiteral("outcome"),
                      result.registered ? QStringLiteral("registered") : QStringLiteral("failed")}},
                    result.registered ? QtInfoMsg : QtWarningMsg);
                state.bindings.push_back(binding);
                if (result.registered) {
                    m_activeRegistrations.insert(
                        activeOwner, ActiveRegistration{action, bindingValue, registrationId});
                    m_registrationKeysById.insert(registrationId, activeOwner);
                }
            }
            state.status = !eligible && !state.bindings.isEmpty() ? GlobalShortcutStatus::Disabled
                                                                  : aggregateStatus(state.bindings);
        }

        // Observers can query other actions synchronously during a binding swap.
        const auto previous = std::exchange(m_states, std::move(nextStates));
        for (GlobalShortcutAction action : ALL_ACTIONS) {
            const auto index = actionIndex(action);
            if (!statesEqual(previous[index], m_states[index]))
                emit q.stateChanged(action, m_states[index]);
        }
    }

    GlobalShortcutManager& q;
    std::unique_ptr<GlobalShortcutBackend> m_backend;
    FocusedInputController* const m_focus;
    std::array<shortcuts::ShortcutBindingList, ALL_ACTIONS.size()> m_shortcuts;
    std::array<GlobalShortcutRegistrationState, ALL_ACTIONS.size()> m_states;
    QHash<QString, ActiveRegistration> m_activeRegistrations;
    QHash<int, QString> m_registrationKeysById;
    QSet<RegistrationSuspensionHandle> m_suspensions;
    int m_nextRegistrationId = FIRST_REGISTRATION_ID;
    RegistrationSuspensionHandle m_nextSuspensionHandle = 1;
    bool m_initialized = false;
    bool m_globalShortcutsEnabled = true;
    bool m_globalCanvasActive = false;
};

GlobalShortcutManager::GlobalShortcutManager(std::unique_ptr<GlobalShortcutBackend> backend,
                                             FocusedInputController* focus, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(backend), focus)) {}

GlobalShortcutManager::~GlobalShortcutManager() = default;

void GlobalShortcutManager::initialize() {
    m_impl->initialize();
}

GlobalShortcutRegistrationState GlobalShortcutManager::state(GlobalShortcutAction action) const {
    return m_impl->state(action);
}

GlobalShortcutValidationResult
GlobalShortcutManager::validateShortcut(GlobalShortcutAction action,
                                        const shortcuts::ShortcutBinding& shortcut) const {
    return m_impl->validateShortcut(action, shortcut);
}

GlobalShortcutValidationResult
GlobalShortcutManager::validateShortcut(const QString& shortcut) const {
    return m_impl->validateShortcut(std::nullopt, shortcuts::ShortcutBinding{shortcut});
}

bool GlobalShortcutManager::setShortcuts(GlobalShortcutAction action,
                                         const shortcuts::ShortcutBindingList& bindings) {
    return m_impl->setShortcuts(action, bindings);
}

GlobalShortcutManager::RegistrationSuspensionHandle GlobalShortcutManager::suspendRegistrations() {
    return m_impl->suspendRegistrations();
}

void GlobalShortcutManager::resumeRegistrations(RegistrationSuspensionHandle handle) {
    m_impl->resumeRegistrations(handle);
}

void GlobalShortcutManager::setGlobalCanvasActive(bool active) {
    if (m_impl->m_globalCanvasActive == active) {
        return;
    }
    m_impl->m_globalCanvasActive = active;
    m_impl->reconcile();
}

void GlobalShortcutManager::setGlobalShortcutsEnabled(bool enabled) {
    if (m_impl->m_globalShortcutsEnabled == enabled) {
        return;
    }
    m_impl->m_globalShortcutsEnabled = enabled;
    m_impl->reconcile();
    emit globalShortcutsEnabledChanged(enabled);
}

std::optional<GlobalShortcutInputState>
GlobalShortcutManager::inputState(int registrationId) const {
    if (registrationId != 0 && (!m_impl->m_globalShortcutsEnabled ||
                                !m_impl->m_registrationKeysById.contains(registrationId))) {
        return std::nullopt;
    }
    return m_impl->m_backend->inputState(registrationId);
}

bool GlobalShortcutManager::globalShortcutsEnabled() const {
    return m_impl->m_globalShortcutsEnabled;
}

} // namespace snow_shot::presentation
