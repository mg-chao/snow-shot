#ifndef SNOW_SHOT_PRESENTATION_WINDOWSHORTCUTMANAGER_H
#define SNOW_SHOT_PRESENTATION_WINDOWSHORTCUTMANAGER_H

#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/shortcuts/shortcutresolver.h"

#include <QKeyCombination>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class QKeyEvent;
class QWidget;

namespace snow_shot::presentation {

class WindowShortcutManager final : public QObject {
  public:
    using BindingHandle = quint64;
    using InputSuspensionHandle = quint64;

    struct StandardPriority {
        static constexpr int ContextualFallback = 100;
        static constexpr int LocalCommand = 300;
        static constexpr int WindowCommand = 400;
    };

    struct ActivationContext {
        QObject* receiver = nullptr;
        QWidget* focusWidget = nullptr;
        const QKeyEvent* event = nullptr;
        // The registered scope root reached from the event receiver. This is
        // populated for direct scope children and owned/transient tool windows.
        QWidget* scopeWindow = nullptr;
    };

    struct Binding {
        // Commands fire on press except for standalone modifiers, which must be tapped.
        // Press is for controls that need the physical press even for a modifier.
        enum class ActivationTrigger { Command, Press, Release, Tap };

        QString id;
        shortcuts::ResolvedShortcutList shortcuts;
        int priority = 0;
        // Exact assignments always reserve the chord. A match through extra
        // modifiers reserves it only while that contextual action is eligible.
        bool onlyIfUnbound = false;
        bool autoRepeat = false;
        // Release and Tap run on physical key release. A tap can start only when
        // all mouse buttons are up and no widget in scope has captured the pointer.
        // Another key press, click, drag, or wheel event cancels a pending tap.
        // Neither can define held-control callbacks.
        ActivationTrigger activationTrigger = ActivationTrigger::Command;
        [[nodiscard]] ActivationTrigger triggerFor(shortcuts::PhysicalKey key) const;
        // Held contextual shortcuts may tolerate a narrowly scoped extra
        // modifier (for example Shift followed by Space during a resize).
        Qt::KeyboardModifiers allowedAdditionalModifiers = Qt::NoModifier;
        // Read-only gesture state, sampled during matching before ownership is
        // resolved. Availability checks still run only for the selected owner.
        std::function<Qt::KeyboardModifiers()> gestureModifiers;
        [[nodiscard]] Qt::KeyboardModifiers additionalModifiers() const {
            return gestureModifiers ? allowedAdditionalModifiers | gestureModifiers()
                                    : allowedAdditionalModifiers;
        }
        std::function<bool(const ActivationContext&)> canActivate = [](const ActivationContext&) {
            return true;
        };
        std::function<bool(const ActivationContext&)> activate;
        // Optional key-release action. It is used by held local modifiers
        // whose state must end before the mouse gesture is released.
        std::function<bool(const ActivationContext&)> release;
        // Required together with release. Ends a held action when input is
        // interrupted, without performing physical-release-only actions.
        std::function<void()> cancel;
        // Modal interactions may receive keys through a transient tool window
        // that is not part of the owner's normal shortcut scope.
        std::function<bool(const ActivationContext&)> canActivateOutsideScope;
    };

    explicit WindowShortcutManager(QObject* parent = nullptr);
    ~WindowShortcutManager() override;

    void setLocalShortcutContext(QObject* owner,
                                 std::function<shortcuts::LocalShortcutContext()> context);
    [[nodiscard]] shortcuts::LocalShortcutContext localShortcutContext() const;

    void addScopeWindow(QWidget* window);
    void removeScopeWindow(QWidget* window);

    // Temporarily prevents this manager from dispatching shortcut presses.
    // Suspension is tokenized so nested modal interactions cannot resume one
    // another accidentally.
    [[nodiscard]] InputSuspensionHandle suspendInput();
    void resumeInput(InputSuspensionHandle handle);
    // Also true while Qt modals block every visible registered scope. Commands invoked
    // without a key event must respect the same modal suspension.
    [[nodiscard]] bool inputSuspended() const;

    [[nodiscard]] BindingHandle addBinding(QObject* owner, Binding binding);
    // An unresolved catalog entry must never install an unrestricted window command.
    [[nodiscard]] BindingHandle
    addLocalBinding(QObject* owner, const shortcuts::LocalShortcut* action, Binding binding);
    // An explicit replacement interrupts an in-flight gesture. Settings refreshes
    // keep it when the effective shortcuts have not changed.
    enum class Update { Replace, Refresh };
    [[nodiscard]] bool setShortcuts(BindingHandle handle,
                                    const shortcuts::ShortcutBindingList& shortcuts,
                                    Update update = Update::Replace);
    [[nodiscard]] bool removeBinding(BindingHandle handle);
    using HeldKeyQuery = std::function<bool(shortcuts::PhysicalKey)>;
    // Adopt only this held action when focus arrives after its physical press.
    void reconcileHeldBinding(BindingHandle handle, QWidget* receiver,
                              Qt::KeyboardModifiers modifiers,
                              Qt::KeyboardModifiers activationModifiers,
                              const HeldKeyQuery& held = {});

    // Returns whether keyboard focus belongs to an editable text control.
    // Read-only text surfaces remain eligible for window command shortcuts.
    [[nodiscard]] static bool focusAcceptsTextInput(QWidget* focusWidget);
    [[nodiscard]] static bool shortcutPreservesTextEditing(const QKeyEvent& event);
    [[nodiscard]] static bool inputTargetsPopup(const ActivationContext& context);

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    BindingHandle registerBinding(QObject* owner, const shortcuts::LocalShortcut* action,
                                  Binding binding);
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_WINDOWSHORTCUTMANAGER_H
