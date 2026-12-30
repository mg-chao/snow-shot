#ifndef SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTMANAGER_H
#define SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTMANAGER_H

#include "snow_shot/presentation/globalshortcuttypes.h"

#include <QList>
#include <QObject>

#include <functional>
#include <memory>
#include <optional>

namespace snow_shot::presentation {
class FocusedInputController;

class GlobalShortcutBackend {
  public:
    using ActivationHandler = std::function<void(int)>;
    using AvailabilityChangedHandler = std::function<void(const QList<int>&)>;

    virtual ~GlobalShortcutBackend() = default;

    virtual void setActivationHandler(ActivationHandler handler) = 0;
    // Called on the manager's thread when native availability changes. The IDs
    // identify registrations the manager must release before reconciling; an
    // empty list still requests a retry of previously unavailable bindings.
    virtual void setAvailabilityChangedHandler(AvailabilityChangedHandler) {}
    virtual void refreshAvailability() {}
    [[nodiscard]] virtual GlobalShortcutValidationResult
    validateShortcut(const snow_shot::shortcuts::ShortcutBinding& binding) const = 0;
    // A registration pass uses one snapshot of platform reservations. Creating
    // a batch is free when reconciliation only releases or retains bindings.
    class RegistrationBatch {
      public:
        explicit RegistrationBatch(GlobalShortcutBackend& backend) : m_backend(backend) {}
        [[nodiscard]] GlobalShortcutBackendResult add(int registrationId,
                                                      const shortcuts::ShortcutBinding& binding) {
            if (!m_prepared) {
                m_backend.prepareRegistrations();
                m_prepared = true;
            }
            return m_backend.registerShortcut(registrationId, binding);
        }

      private:
        GlobalShortcutBackend& m_backend;
        bool m_prepared = false;
    };

    [[nodiscard]] RegistrationBatch registrationBatch() {
        return RegistrationBatch(*this);
    }
    virtual void unregisterShortcut(int registrationId) = 0;
    // ID zero queries Escape only, for mouse-invoked pickers.
    [[nodiscard]] virtual std::optional<GlobalShortcutInputState> inputState(int) const {
        return std::nullopt;
    }

  private:
    virtual void prepareRegistrations() {}
    [[nodiscard]] virtual GlobalShortcutBackendResult
    registerShortcut(int registrationId, const snow_shot::shortcuts::ShortcutBinding& binding) = 0;
};

class GlobalShortcutManager final : public QObject {
    Q_OBJECT

  public:
    using RegistrationSuspensionHandle = quint64;
    explicit GlobalShortcutManager(std::unique_ptr<GlobalShortcutBackend> backend = {},
                                   FocusedInputController* focus = nullptr,
                                   QObject* parent = nullptr);
    ~GlobalShortcutManager() override;

    void initialize();
    [[nodiscard]] GlobalShortcutRegistrationState state(GlobalShortcutAction action) const;
    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(GlobalShortcutAction action,
                     const snow_shot::shortcuts::ShortcutBinding& shortcut) const;
    [[nodiscard]] GlobalShortcutValidationResult validateShortcut(const QString& shortcut) const;
    bool setShortcuts(GlobalShortcutAction action,
                      const snow_shot::shortcuts::ShortcutBindingList& shortcuts);
    [[nodiscard]] RegistrationSuspensionHandle suspendRegistrations();
    void resumeRegistrations(RegistrationSuspensionHandle handle);
    void setGlobalShortcutsEnabled(bool enabled);
    void setGlobalCanvasActive(bool active);
    [[nodiscard]] bool globalShortcutsEnabled() const;
    [[nodiscard]] std::optional<GlobalShortcutInputState> inputState(int registrationId) const;

  signals:
    void activated(snow_shot::presentation::GlobalShortcutAction action);
    void bindingActivated(snow_shot::presentation::GlobalShortcutAction action, int registrationId);
    void registrationsSuspended();
    void stateChanged(snow_shot::presentation::GlobalShortcutAction action,
                      const snow_shot::presentation::GlobalShortcutRegistrationState& state);
    void globalShortcutsEnabledChanged(bool enabled);

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTMANAGER_H
