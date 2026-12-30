#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/presentation/windowshortcutmanager.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QHash>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QAbstractSpinBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSet>
#include <QSinglePointEvent>
#include <QTextEdit>
#include <QVarLengthArray>
#include <QWidget>
#include <QWindow>
#include <QtGui/private/qguiapplication_p.h>

#include <algorithm>
#include <optional>
#include <utility>
#ifdef Q_OS_WIN
#include "../../platform/windows/windowshortcutinput_p.h"
#elif defined(Q_OS_MACOS)
#include "../../platform/macos/windowshortcutinput_p.h"
#endif

namespace snow_shot::presentation {
using shortcuts::PhysicalKey;

WindowShortcutManager::Binding::ActivationTrigger
WindowShortcutManager::Binding::triggerFor(PhysicalKey key) const {
    // Resolve per alternative. Shift and F7 can invoke the same command, and
    // Shift+F7 must never run the standalone Shift action first.
    if (activationTrigger == ActivationTrigger::Press || release || autoRepeat)
        return ActivationTrigger::Press;
    if (key == PhysicalKey::Shift || key == PhysicalKey::Alt || key == PhysicalKey::Control)
        return ActivationTrigger::Tap;
    return activationTrigger == ActivationTrigger::Command ? ActivationTrigger::Press
                                                           : activationTrigger;
}

struct WindowShortcutManager::Impl {
    // Qt's pressed-key bookkeeping outlives individual windows. Keep missed
    // releases and their owners for exactly the same application lifetime.
    struct ApplicationKeyState final : QObject {
        explicit ApplicationKeyState(QObject* parent) : QObject(parent) {}
        QSet<PhysicalKey> keys;
        QHash<PhysicalKey, quint64> revisions;
        QHash<PhysicalKey, QPointer<WindowShortcutManager>> releaseOwners;
#ifdef Q_OS_WIN
        struct PendingRelease {
            QPointer<WindowShortcutManager> owner;
            QPointer<QWidget> receiver;
            quint32 scan;
            quint64 revision;
        };
        QHash<PhysicalKey, PendingRelease> pending;
        platform::windows::WindowShortcutInput observer{
            [this](quint32 scan) { observeRelease(scan); }};

        void observeRelease(quint32 scan) {
            // A layout switch can change the virtual key while a key is held.
            // Qt can then omit the release. Let normal Qt delivery win first.
            const QKeyEvent event(QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, scan, 0, 0);
            const auto key = shortcuts::resolveKeyEvent(event).key;
            const auto owner = releaseOwners.value(key);
            if (!owner)
                return;
            QWidget* receiver = QWidget::keyboardGrabber();
            if (!receiver)
                receiver = QApplication::focusWidget();
            if (!receiver)
                receiver = QApplication::activeWindow();
            const auto revision = revisions.value(key);
            pending.insert(key, {owner, receiver, scan, revision});
            QMetaObject::invokeMethod(
                this,
                [this, key, revision] {
                    const auto it = pending.constFind(key);
                    if (it != pending.cend() && it->revision == revision)
                        finishRelease(key);
                },
                Qt::QueuedConnection);
        }

        void finishRelease(PhysicalKey key) {
            const auto release = pending.take(key);
            if (!release.owner || !release.receiver || release.revision != revisions.value(key) ||
                releaseOwners.value(key) != release.owner)
                return;
            QKeyEvent missed(QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, release.scan, 0,
                             0);
            release.owner->eventFilter(release.receiver, &missed);
        }
#endif
    };

    static ApplicationKeyState& applicationKeyState() {
        static QPointer<ApplicationKeyState> state;
        if (!state)
            state = new ApplicationKeyState(QCoreApplication::instance());
        return *state;
    }

    struct RegisteredScope {
        QPointer<QWidget> window;
        QMetaObject::Connection destroyedConnection;
    };

    struct PendingActivation {
        BindingHandle handle = 0;
        QPointer<QWidget> scope;
        Binding::ActivationTrigger trigger = Binding::ActivationTrigger::Release;
        shortcuts::ResolvedShortcut input;
    };

    struct RegisteredBinding {
        QPointer<QObject> owner;
        Binding binding;
        const shortcuts::LocalShortcut* localAction;
        QSet<PhysicalKey> held;
        QMetaObject::Connection destroyedConnection;
    };

    // Snapshot handles only. A callback can unregister any binding, including itself.
    using Candidates = QVarLengthArray<BindingHandle, 4>;

    explicit Impl(WindowShortcutManager& manager)
        : q(manager), m_unreleasedKeys(applicationKeyState().keys),
          m_keyStateRevisions(applicationKeyState().revisions) {
#ifdef Q_OS_MACOS
        m_nativeInput = platform::macos::makeWindowShortcutInputFilter(
            [this](QWidget* receiver, QKeyEvent& event) {
                return q.eventFilter(receiver, &event);
            });
#endif
    }

    // Physical keys whose press was observed through this filter without a
    // matching release, and keys that were still held when keyboard input last
    // became unreachable for the scope windows. When the capture UI closes
    // while a completion key is still held, the key release is delivered to
    // whichever window regains the foreground and never reaches this process;
    // Qt's Windows key mapper then keeps the key recorded as pressed and labels
    // the NEXT physical press of it as an auto-repeat. Tracking the observed
    // press state lets the manager recognize such mislabeled presses and
    // dispatch them as the fresh presses they physically are.
    [[nodiscard]] bool isStaleAutoRepeat(PhysicalKey key, bool repeat) const {
        return repeat && !m_heldKeys.contains(key) && m_unreleasedKeys.contains(key);
    }

    void noteKeyPress(PhysicalKey key) {
        ++m_keyStateRevisions[key];
        m_heldKeys.insert(key);
        m_unreleasedKeys.remove(key);
    }

    void noteKeyRelease(PhysicalKey key) {
        ++m_keyStateRevisions[key];
        m_heldKeys.remove(key);
        m_localPressOwners.remove(key);
        m_unreleasedKeys.remove(key);
    }

    // While no scope window can receive keyboard input, releases of keys the
    // user is still holding are routed to other applications and never reach
    // this process. From that point on the release state of every held key is
    // unknown: move it to the unreleased set so a later auto-repeat-labeled
    // press of the same key is recognized as a fresh press.
    void noteScopeInputUnreachable(QObject* object, QEvent::Type type) {
        auto* widget = qobject_cast<QWidget*>(object);
        if (widget == nullptr || !widget->isWindow()) {
            return;
        }
        QWidget* eventWindow = widget->window();
        const bool isScopeWindow = std::any_of(
            m_scopeWindows.cbegin(), m_scopeWindows.cend(),
            [eventWindow](const RegisteredScope& scope) { return scope.window == eventWindow; });
        // Every manager observes application-wide key presses, including those
        // handled by another window. That window can lose the release when it
        // closes, so invalidate inactive scopes even when the event is outside
        // this manager. Hiding an ordinary child must not end a held key.
        if (type == QEvent::Hide && isScopeWindow) {
            for (const RegisteredScope& scope : m_scopeWindows) {
                if (scope.window != nullptr && scope.window->isVisible()) {
                    return;
                }
            }
        } else {
            for (const RegisteredScope& scope : m_scopeWindows) {
                if (scope.window != nullptr && scope.window->isActiveWindow()) {
                    return;
                }
            }
        }
        invalidateHeldKeys();
        cancelHeldBindings(false);
        // WindowDeactivate precedes activation of the next toolbar/tool window.
        // Resolve the destination after Qt has completed that focus transition.
        QMetaObject::invokeMethod(
            &q,
            [this] {
                if (scopeForReceiver(QApplication::activeWindow()) == nullptr) {
                    cancelReleaseActivations();
                }
            },
            Qt::QueuedConnection);
    }

    void removeScopes(QWidget* root = nullptr) {
        m_scopeWindows.erase(std::remove_if(m_scopeWindows.begin(), m_scopeWindows.end(),
                                            [root](const RegisteredScope& scope) {
                                                if (scope.window.isNull() || scope.window == root) {
                                                    QObject::disconnect(scope.destroyedConnection);
                                                    return true;
                                                }
                                                return false;
                                            }),
                             m_scopeWindows.end());
    }

    [[nodiscard]] QWidget* scopeForReceiver(QObject* receiver) {
        removeScopes();

        auto* widget = qobject_cast<QWidget*>(receiver);
        if (widget == nullptr) {
            return nullptr;
        }

        QWidget* receiverWindow = widget->window();
        if (receiverWindow == nullptr) {
            return nullptr;
        }

        // The common case is a child widget of the registered top-level
        // window. Keep the comparison on window() so ordinary child widgets
        // do not require a native handle.
        for (const RegisteredScope& scope : m_scopeWindows) {
            if (scope.window != nullptr && scope.window->window() == receiverWindow) {
                return scope.window.data();
            }
        }

        // QtTool popups are independent top-level widgets. Their transient
        // parent is the toolbar (and eventually the screenshot overlay), so
        // walk that native ownership chain instead of treating every tool
        // window as out of scope.
        QWindow* candidate = receiverWindow->windowHandle();
        QSet<QWindow*> visited;
        while (candidate != nullptr && !visited.contains(candidate)) {
            visited.insert(candidate);
            for (const RegisteredScope& scope : m_scopeWindows) {
                if (scope.window == nullptr) {
                    continue;
                }
                QWindow* scopeHandle = scope.window->windowHandle();
                if (scopeHandle != nullptr && scopeHandle == candidate) {
                    return scope.window.data();
                }
            }
            candidate = candidate->transientParent();
        }

        // Some platforms do not expose a QWindow transient parent until the
        // first native show. Qt still retains the QObject parent relationship
        // established by setParent(owner, Qt::Tool), so use it as a fallback.
        for (QWidget* parent = receiverWindow->parentWidget(); parent != nullptr;
             parent = parent->parentWidget()) {
            for (const RegisteredScope& scope : m_scopeWindows) {
                if (scope.window != nullptr && scope.window->window() == parent->window()) {
                    return scope.window.data();
                }
            }
        }
        return nullptr;
    }

    [[nodiscard]] static bool scopeInputBlocked(QWidget* window) {
        // Match Qt's full modal stack, including native transient ownership and
        // nested window-modal dialogs. activeModalWidget() alone cannot tell
        // whether a particular scope is blocked.
        QWindow* handle = window != nullptr ? window->windowHandle() : nullptr;
        return handle != nullptr && QGuiApplicationPrivate::instance()->isWindowBlocked(handle);
    }

    [[nodiscard]] bool inputSuspended() const {
        if (!m_inputSuspensions.isEmpty()) {
            return true;
        }
        bool hasScope = false;
        // Retained overlays and lazy tool windows can stay registered while
        // hidden. They must not make blocked visible scopes appear available.
        for (const RegisteredScope& scope : m_scopeWindows) {
            if (scope.window != nullptr && scope.window->isVisible()) {
                hasScope = true;
                if (!scopeInputBlocked(scope.window)) {
                    return false;
                }
            }
        }
        return hasScope;
    }

    void invalidateHeldKeys() {
        for (const auto key : m_heldKeys) {
            ++m_keyStateRevisions[key];
        }
        m_unreleasedKeys.unite(m_heldKeys);
        m_heldKeys.clear();
        m_localPressOwners.clear();
    }

    bool activatePress(BindingHandle handle, const ActivationContext& context, PhysicalKey keyToken,
                       bool recovered = false) {
        auto* registered = findBinding(handle);
        if (!registered || !registered->owner)
            return false;
        const auto activate = registered->binding.activate;
        auto& releaseOwners = applicationKeyState().releaseOwners;
        const quint64 pressRevision = m_keyStateRevisions.value(keyToken);
        // Arm before entering client code so a synchronous modal dialog,
        // deactivation, or physical release can end this hold immediately.
        const bool armed = registered->binding.release && !registered->held.contains(keyToken);
        if (armed) {
            registered->held.insert(keyToken);
            releaseOwners.insert(keyToken, &q);
        }
        const QPointer<WindowShortcutManager> guard(&q);
        const bool activated = activate && activate(context);
        if (!guard)
            return true;
        if (!activated) {
            registered = findBinding(handle);
            if (armed && registered != nullptr) {
                registered->held.remove(keyToken);
                releaseOwners.remove(keyToken);
            }
            // A declining handler must not consume another manager's recovery
            // evidence. Do not roll back any newer input/lifecycle transition
            // that happened reentrantly inside the callback.
            if (recovered && m_keyStateRevisions.value(keyToken) == pressRevision) {
                m_heldKeys.remove(keyToken);
                m_unreleasedKeys.insert(keyToken);
                ++m_keyStateRevisions[keyToken];
            }
        }
        return activated;
    }

    // Regular commands precede fallbacks. Monotonic handles preserve
    // registration order at equal priority, independent of hash order.
    [[nodiscard]] bool precedes(BindingHandle a, BindingHandle b) const {
        const auto& first = m_bindings.constFind(a)->binding;
        const auto& second = m_bindings.constFind(b)->binding;
        if (first.onlyIfUnbound != second.onlyIfUnbound)
            return !first.onlyIfUnbound;
        return first.priority != second.priority ? first.priority > second.priority : a < b;
    }

    void cancelHeldBindings(bool cancelRelease = true) {
        if (cancelRelease) {
            cancelReleaseActivations();
        }
        struct PendingCancellation {
            BindingHandle handle;
            QPointer<QObject> owner;
            std::function<void()> cancel;
        };
        QVector<PendingCancellation> pending;
        for (auto it = m_bindings.begin(); it != m_bindings.end(); ++it) {
            auto& registered = it.value();
            if (!registered.held.isEmpty()) {
                for (const auto key : std::as_const(registered.held))
                    applicationKeyState().releaseOwners.remove(key);
                pending.push_back({it.key(), registered.owner, registered.binding.cancel});
                registered.held.clear();
            }
        }
        // Detach every hold before calling clients: cancellation can suspend
        // again or unregister bindings. Each surviving client must still reset.
        std::ranges::sort(
            pending, [this](const auto& a, const auto& b) { return precedes(a.handle, b.handle); });
        for (const auto& item : pending) {
            if (item.owner != nullptr && item.cancel) {
                item.cancel();
            }
        }
    }

    void cancelReleaseActivations(BindingHandle handle = 0, QWidget* scope = nullptr) {
        for (auto& pending : m_releaseActivations) {
            if ((handle == 0 || pending.handle == handle) &&
                (scope == nullptr || pending.scope == scope)) {
                // Still drain this sequence if its release reaches us. A fresh
                // physical press after interruption may replace the reservation.
                pending.handle = 0;
            }
        }
    }

    void cancelPendingTaps(PhysicalKey continuingKey = PhysicalKey::Unknown) {
        for (auto it = m_releaseActivations.begin(); it != m_releaseActivations.end(); ++it) {
            if (it->handle == 0 || it.key() == continuingKey) {
                continue;
            }
            if (it->trigger == Binding::ActivationTrigger::Tap) {
                it->handle = 0;
            }
        }
    }

    [[nodiscard]] RegisteredBinding* findBinding(BindingHandle handle) {
        const auto it = m_bindings.find(handle);
        return it == m_bindings.end() ? nullptr : &it.value();
    }

    // Build once after a batch of registrations or a settings commit. Keep
    // physical positions together for gestures that tolerate extra modifiers.
    void indexShortcuts() {
        m_keyIndex.clear();
        for (auto it = m_bindings.cbegin(); it != m_bindings.cend(); ++it) {
            for (const auto& shortcut : it->binding.shortcuts) {
                auto& handles = m_keyIndex[shortcut.key];
                if (handles.isEmpty() || handles.last() != it.key())
                    handles.append(it.key());
            }
        }
        for (auto& handles : m_keyIndex)
            std::ranges::sort(handles, [this](auto a, auto b) { return precedes(a, b); });
        m_keysChanged = false;
    }

    [[nodiscard]] bool pointerBlocksTap() {
        if (QApplication::mouseButtons() != Qt::NoButton) {
            return true;
        }
        // A tablet stroke or forwarded drag can capture a widget without
        // updating the application's mouse buttons.
        QWidget* grabber = QWidget::mouseGrabber();
        return grabber != nullptr && scopeForReceiver(grabber) != nullptr;
    }

    [[nodiscard]] Candidates candidates(const shortcuts::ResolvedShortcut& input, bool repeat,
                                        bool release) {
        Candidates result;
        if (release) {
            // A shortcut may have been rebound while held.
            if (!repeat && applicationKeyState().releaseOwners.value(input.key) == &q) {
                for (auto it = m_bindings.cbegin(); it != m_bindings.cend(); ++it) {
                    if (it->owner && it->held.contains(input.key))
                        result.append(it.key());
                }
            }
            return result;
        }
        if (m_keysChanged)
            indexShortcuts();
        const auto it = m_keyIndex.constFind(input.key);
        if (it == m_keyIndex.cend())
            return result;
        for (const auto handle : *it) {
            const auto* registered = findBinding(handle);
            if (!registered || !registered->owner)
                continue;
            const auto& binding = registered->binding;
            if (repeat && !binding.autoRepeat && !registered->localAction)
                continue;
            const auto allowed = binding.additionalModifiers();
            if (std::ranges::any_of(binding.shortcuts, [&](const auto& shortcut) {
                    return shortcut.matches(input, allowed);
                }))
                result.append(handle);
        }
        return result;
    }

    [[nodiscard]] const shortcuts::LocalShortcut*
    localOwner(const Candidates& matches, const shortcuts::ResolvedShortcut& input,
               bool outsideScope = false) {
        if (!m_contextOwner || !m_context)
            return nullptr;
        QVarLengthArray<shortcuts::LocalShortcutMatch, 4> actions;
        for (const auto handle : matches) {
            const auto* registered = findBinding(handle);
            if (!registered || !registered->localAction ||
                (outsideScope && !registered->binding.canActivateOutsideScope))
                continue;
            const auto& binding = registered->binding;
            actions.append({registered->localAction, binding.shortcuts.contains(input)});
        }
        return actions.isEmpty()
                   ? nullptr
                   : shortcuts::resolveLocalShortcut(q.localShortcutContext(), input, actions)
                         .owner();
    }

    WindowShortcutManager& q;
    QPointer<QObject> m_contextOwner;
    std::function<shortcuts::LocalShortcutContext()> m_context;
    QHash<PhysicalKey, const shortcuts::LocalShortcut*> m_localPressOwners;
    QHash<BindingHandle, RegisteredBinding> m_bindings;
    QHash<PhysicalKey, QList<BindingHandle>> m_keyIndex;
    bool m_keysChanged = true;
    QList<RegisteredScope> m_scopeWindows;
    QHash<PhysicalKey, PendingActivation> m_releaseActivations;
    QSet<PhysicalKey> m_heldKeys;
    QSet<PhysicalKey>& m_unreleasedKeys;
    QHash<PhysicalKey, quint64>& m_keyStateRevisions;
    BindingHandle m_nextHandle = 1;
    InputSuspensionHandle m_nextSuspensionHandle = 1;
    QSet<InputSuspensionHandle> m_inputSuspensions;
#ifdef Q_OS_MACOS
    std::unique_ptr<QAbstractNativeEventFilter> m_nativeInput;
#endif
};

WindowShortcutManager::WindowShortcutManager(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {
    if (QCoreApplication* application = QCoreApplication::instance()) {
        application->installEventFilter(this);
    }
}

WindowShortcutManager::~WindowShortcutManager() {
    for (const auto& scope : m_impl->m_scopeWindows) {
        disconnect(scope.destroyedConnection);
    }
    for (const auto& binding : m_impl->m_bindings) {
        disconnect(binding.destroyedConnection);
    }
    auto& owners = Impl::applicationKeyState().releaseOwners;
    for (auto it = owners.begin(); it != owners.end();) {
        it = it.value() == this ? owners.erase(it) : std::next(it);
    }
    if (QCoreApplication* application = QCoreApplication::instance()) {
        application->removeEventFilter(this);
    }
}

void WindowShortcutManager::addScopeWindow(QWidget* window) {
    if (window == nullptr) {
        return;
    }
    QWidget* root = window->window();
    const bool alreadyRegistered = std::any_of(
        m_impl->m_scopeWindows.cbegin(), m_impl->m_scopeWindows.cend(),
        [root](const Impl::RegisteredScope& existing) { return existing.window == root; });
    if (alreadyRegistered) {
        return;
    }
    const auto connection = connect(root, &QObject::destroyed, this, [this]() {
        for (auto& pending : m_impl->m_releaseActivations) {
            if (!pending.scope) {
                pending.handle = 0;
            }
        }
        m_impl->removeScopes();
    });
    m_impl->m_scopeWindows.push_back({root, connection});
}

void WindowShortcutManager::removeScopeWindow(QWidget* window) {
    QWidget* root = window != nullptr ? window->window() : nullptr;
    m_impl->cancelReleaseActivations(0, root);
    m_impl->removeScopes(root);
}

WindowShortcutManager::InputSuspensionHandle WindowShortcutManager::suspendInput() {
    const InputSuspensionHandle handle = m_impl->m_nextSuspensionHandle++;
    m_impl->m_inputSuspensions.insert(handle);
    m_impl->invalidateHeldKeys();
    m_impl->cancelHeldBindings();
    // Modal interactions (for example the native save dialog) move keyboard
    // input outside the manager's visibility, so the release state of every
    // held key can no longer be tracked reliably.
    return handle;
}

void WindowShortcutManager::resumeInput(InputSuspensionHandle handle) {
    if (m_impl->m_inputSuspensions.remove(handle) && !m_impl->inputSuspended()) {
        // Presses observed inside modal interactions may lose their releases too.
        m_impl->invalidateHeldKeys();
    }
}

bool WindowShortcutManager::inputSuspended() const {
    return m_impl->inputSuspended();
}

void WindowShortcutManager::setLocalShortcutContext(
    QObject* owner, std::function<shortcuts::LocalShortcutContext()> context) {
    m_impl->m_contextOwner = owner;
    m_impl->m_context = std::move(context);
}

shortcuts::LocalShortcutContext WindowShortcutManager::localShortcutContext() const {
    return m_impl->m_contextOwner && m_impl->m_context
               ? m_impl->m_context()
               : shortcuts::LocalShortcutContext::ScreenshotSelection;
}

WindowShortcutManager::BindingHandle WindowShortcutManager::addBinding(QObject* owner,
                                                                       Binding binding) {
    return registerBinding(owner, nullptr, std::move(binding));
}

WindowShortcutManager::BindingHandle
WindowShortcutManager::addLocalBinding(QObject* owner, const shortcuts::LocalShortcut* action,
                                       Binding binding) {
    if (!action)
        return 0;
    binding.priority = StandardPriority::LocalCommand;
    return registerBinding(owner, action, std::move(binding));
}

WindowShortcutManager::BindingHandle
WindowShortcutManager::registerBinding(QObject* owner, const shortcuts::LocalShortcut* action,
                                       Binding binding) {
    if (owner == nullptr || !binding.activate ||
        ((binding.activationTrigger == Binding::ActivationTrigger::Release ||
          binding.activationTrigger == Binding::ActivationTrigger::Tap) &&
         (binding.release || binding.cancel || binding.autoRepeat)) ||
        static_cast<bool>(binding.release) != static_cast<bool>(binding.cancel)) {
        return 0;
    }
    const BindingHandle handle = m_impl->m_nextHandle++;
    const auto connection = connect(owner, &QObject::destroyed, this,
                                    [this, handle]() { static_cast<void>(removeBinding(handle)); });
    m_impl->m_bindings.insert(
        handle, Impl::RegisteredBinding{owner, std::move(binding), action, {}, connection});
    m_impl->m_keysChanged = true;
    return handle;
}

bool WindowShortcutManager::setShortcuts(BindingHandle handle,
                                         const shortcuts::ShortcutBindingList& bindings,
                                         Update update) {
    auto* binding = m_impl->findBinding(handle);
    if (!binding)
        return false;
    auto resolved = shortcuts::resolveShortcuts(bindings);
    if (update == Update::Refresh && binding->binding.shortcuts == resolved)
        return true;
    binding->binding.shortcuts = std::move(resolved);
    m_impl->m_keysChanged = true;
    m_impl->cancelReleaseActivations(handle);
    return true;
}

bool WindowShortcutManager::removeBinding(BindingHandle handle) {
    m_impl->cancelReleaseActivations(handle);
    if (const auto* registered = m_impl->findBinding(handle)) {
        for (const auto key : registered->held)
            Impl::applicationKeyState().releaseOwners.remove(key);
        disconnect(registered->destroyedConnection);
    } else {
        return false;
    }
    m_impl->m_bindings.remove(handle);
    m_impl->m_keysChanged = true;
    return true;
}

bool WindowShortcutManager::focusAcceptsTextInput(QWidget* focusWidget) {
    for (QWidget* current = focusWidget; current != nullptr; current = current->parentWidget()) {
        if (auto* spinBox = qobject_cast<QAbstractSpinBox*>(current)) {
            return !spinBox->isReadOnly();
        }
        if (auto* lineEdit = qobject_cast<QLineEdit*>(current)) {
            return !lineEdit->isReadOnly();
        }
        if (auto* textEdit = qobject_cast<QTextEdit*>(current)) {
            return !textEdit->isReadOnly();
        }
        if (auto* plainTextEdit = qobject_cast<QPlainTextEdit*>(current)) {
            return !plainTextEdit->isReadOnly();
        }
    }
    return false;
}

bool WindowShortcutManager::shortcutPreservesTextEditing(const QKeyEvent& event) {
    if (event.key() >= Qt::Key_F1 && event.key() <= Qt::Key_F35)
        return true;

    const auto modifiers = event.modifiers();
    // Leave unmodified text, input-method keys, and editor navigation keys to the editor.
    if (!(modifiers & (Qt::ControlModifier | Qt::MetaModifier)) ||
        modifiers.testFlag(Qt::GroupSwitchModifier) || event.key() <= Qt::Key_Space ||
        event.key() >= Qt::Key_Escape)
        return false;
    // AltGr can appear as Ctrl+Alt on Windows and still insert a printable character.
    if (modifiers.testFlag(Qt::AltModifier) &&
        std::ranges::any_of(event.text(), [](QChar character) { return character.isPrint(); }))
        return false;

    using enum QKeySequence::StandardKey;
    constexpr QKeySequence::StandardKey editingKeys[] = {
        Cut,
        Copy,
        Paste,
        Undo,
        Redo,
        SelectAll,
        Deselect,
        Bold,
        Italic,
        Underline,
        Backspace,
        Delete,
        DeleteStartOfWord,
        DeleteEndOfWord,
        DeleteEndOfLine,
        DeleteCompleteLine,
        MoveToNextChar,
        MoveToPreviousChar,
        MoveToNextWord,
        MoveToPreviousWord,
        MoveToNextLine,
        MoveToPreviousLine,
        MoveToNextPage,
        MoveToPreviousPage,
        MoveToStartOfLine,
        MoveToEndOfLine,
        MoveToStartOfBlock,
        MoveToEndOfBlock,
        MoveToStartOfDocument,
        MoveToEndOfDocument,
        SelectNextChar,
        SelectPreviousChar,
        SelectNextWord,
        SelectPreviousWord,
        SelectNextLine,
        SelectPreviousLine,
        SelectNextPage,
        SelectPreviousPage,
        SelectStartOfLine,
        SelectEndOfLine,
        SelectStartOfBlock,
        SelectEndOfBlock,
        SelectStartOfDocument,
        SelectEndOfDocument,
    };
    return std::ranges::none_of(editingKeys, [&event](auto key) { return event.matches(key); });
}

bool WindowShortcutManager::inputTargetsPopup(const ActivationContext& context) {
    const auto isPopup = [](const QWidget* widget) {
        for (auto* current = widget; current; current = current->parentWidget()) {
            if (current->windowType() == Qt::Popup)
                return true;
            if (!current->property("adqt.interaction.surface").toBool())
                continue;
            // Standalone non-modal windows such as the Image Editor can host popups.
            if (!(current->isWindow() && current->windowModality() == Qt::NonModal &&
                  current->property("adqt.popup.container").toBool()))
                return true;
        }
        return false;
    };
    return isPopup(qobject_cast<QWidget*>(context.receiver)) || isPopup(context.focusWidget);
}

void WindowShortcutManager::reconcileHeldBinding(BindingHandle handle, QWidget* receiver,
                                                 Qt::KeyboardModifiers modifiers,
                                                 Qt::KeyboardModifiers activationModifiers,
                                                 const HeldKeyQuery& held) {
    const auto* registered = m_impl->findBinding(handle);
    QWidget* scope = m_impl->scopeForReceiver(receiver);
    if (!scope || !registered || !registered->owner || !registered->binding.release ||
        !registered->held.isEmpty() || m_impl->inputSuspended() || m_impl->scopeInputBlocked(scope))
        return;
    const ActivationContext context{receiver, receiver, nullptr, scope};
    const QPointer<WindowShortcutManager> lifetime(this);
    const auto eligible = registered->binding.canActivate;
    if ((eligible && !eligible(context)) || !lifetime)
        return;
    registered = m_impl->findBinding(handle);
    if (!registered || !registered->owner)
        return;
    const auto bindings = registered->binding.shortcuts;
    const auto allowed = registered->binding.additionalModifiers();
    const auto localAction = registered->localAction;
    for (const auto& binding : bindings) {
        const auto required = binding.modifiers;
        const shortcuts::ResolvedShortcut input{binding.key, modifiers & ~Qt::KeypadModifier};
        if (!binding.matches(input, allowed))
            continue;
        if (localAction &&
            m_impl->localOwner(m_impl->candidates(input, false, false), input) != localAction)
            continue;
        const auto token = binding.key;
        if (Impl::applicationKeyState().releaseOwners.value(token))
            continue;
        const bool modifierKey = token == PhysicalKey::Shift || token == PhysicalKey::Alt ||
                                 token == PhysicalKey::Control;
        if (modifierKey && (required & activationModifiers) != Qt::NoModifier)
            continue;
        const bool down = modifierKey ? required != Qt::NoModifier : held && held(token);
        if (down && m_impl->activatePress(handle, context, token))
            return;
    }
}

bool WindowShortcutManager::eventFilter(QObject* watched, QEvent* event) {
    if (event == nullptr) {
        return QObject::eventFilter(watched, event);
    }
    if (event->type() == QEvent::WindowBlocked || event->type() == QEvent::WindowUnblocked) {
        if (std::any_of(m_impl->m_scopeWindows.cbegin(), m_impl->m_scopeWindows.cend(),
                        [watched](const auto& scope) { return scope.window == watched; })) {
            m_impl->invalidateHeldKeys();
            if (event->type() == QEvent::WindowBlocked) {
                m_impl->cancelHeldBindings();
            }
        }
        return false;
    }
    if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate) {
        if (event->type() == QEvent::WindowDeactivate) {
            m_impl->cancelPendingTaps();
        }
        if (event->type() == QEvent::Hide) {
            if (auto* widget = qobject_cast<QWidget*>(watched); widget && widget->isWindow()) {
                m_impl->cancelReleaseActivations(0, widget);
            }
        }
        m_impl->noteScopeInputUnreachable(watched, event->type());
        return QObject::eventFilter(watched, event);
    }
    if (event->type() == QEvent::ApplicationDeactivate) {
        m_impl->invalidateHeldKeys();
        m_impl->cancelHeldBindings();
        return false;
    }
    if (event->isSinglePointEvent() && !m_impl->m_releaseActivations.isEmpty()) {
        // Forwarded and tablet events can carry button state independently of
        // QApplication::mouseButtons(). Hover alone still permits a tap.
        const auto* pointer = static_cast<const QSinglePointEvent*>(event);
        if (pointer->button() != Qt::NoButton || pointer->buttons() != Qt::NoButton ||
            event->type() == QEvent::Wheel) {
            m_impl->cancelPendingTaps();
        }
    }
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress &&
        event->type() != QEvent::KeyRelease) {
        return QObject::eventFilter(watched, event);
    }
    // QWidgetWindow forwards native input to the focused QWidget. Consuming
    // that first delivery would bypass the scope and Qt's widget bookkeeping.
    if (qobject_cast<QWindow*>(watched)) {
        return false;
    }

    auto* keyEvent = static_cast<QKeyEvent*>(event);
    const auto input = shortcuts::resolveKeyEvent(*keyEvent);
    const auto keyToken = input.key;
    const bool keyRelease = event->type() == QEvent::KeyRelease;
    if (!input.valid()) {
        if (event->type() == QEvent::KeyPress)
            m_impl->cancelPendingTaps();
        return false;
    }
    std::optional<bool> nativeRepeat;
#ifdef Q_OS_WIN
    auto& state = Impl::applicationKeyState();
    nativeRepeat = state.observer.pressRepeat(*keyEvent);
    if (keyRelease && !keyEvent->isAutoRepeat()) {
        state.pending.remove(keyToken);
    } else if (!keyRelease && state.pending.contains(keyToken)) {
        // A new press may precede the queued recovery. Complete the old sequence
        // before it can swallow this press or invalidate the release revision.
        const QPointer<WindowShortcutManager> lifetime(this);
        const QPointer<QObject> receiver(watched);
        state.finishRelease(keyToken);
        if (!lifetime || !receiver)
            return true;
    }
#endif
    const bool repeat = nativeRepeat.value_or(keyEvent->isAutoRepeat());
    QWidget* scopeWindow = m_impl->scopeForReceiver(watched);
    if (event->type() == QEvent::KeyPress) {
        m_impl->cancelPendingTaps(keyToken);
    }
    auto& releaseOwners = Impl::applicationKeyState().releaseOwners;
    if (const auto owner = releaseOwners.value(keyToken); owner && owner != this) {
        const auto pending = owner->m_impl->m_releaseActivations.constFind(keyToken);
        if (event->type() == QEvent::KeyPress && !repeat &&
            pending != owner->m_impl->m_releaseActivations.cend() && pending->handle == 0) {
            owner->m_impl->m_releaseActivations.remove(keyToken);
            releaseOwners.remove(keyToken);
        } else {
            return false;
        }
    }
    auto pending = m_impl->m_releaseActivations.find(keyToken);
    if (pending != m_impl->m_releaseActivations.end()) {
        if (pending->handle == 0 && event->type() == QEvent::KeyPress && !repeat) {
            m_impl->m_releaseActivations.erase(pending);
            releaseOwners.remove(keyToken);
        } else {
            event->accept();
            if (!keyRelease || repeat) {
                return true;
            }
            const auto activation = *pending;
            m_impl->m_releaseActivations.erase(pending);
            releaseOwners.remove(keyToken);
            m_impl->noteKeyRelease(keyToken);
            if (activation.handle == 0) {
                return true;
            }
            auto* registered = m_impl->findBinding(activation.handle);
            if (registered == nullptr || registered->owner == nullptr || !activation.scope ||
                !activation.scope->isVisible() || m_impl->inputSuspended() ||
                m_impl->scopeInputBlocked(activation.scope) || scopeWindow == nullptr ||
                m_impl->scopeInputBlocked(scopeWindow)) {
                return true;
            }
            // Recheck the original chord (its modifiers may already be up).
            // Switching modes while held must neither trigger the old command
            // in the new mode nor transfer the release to another command.
            const auto& localAction = registered->localAction;
            if (localAction &&
                m_impl->localOwner(m_impl->candidates(activation.input, false, false),
                                   activation.input) != localAction)
                return true;
            const QPointer<WindowShortcutManager> guard(this);
            const QPointer<QObject> owner = registered->owner;
            const auto eligible = registered->binding.canActivate;
            const auto activate = registered->binding.activate;
            const ActivationContext context{watched, QApplication::focusWidget(), keyEvent,
                                            activation.scope};
            if ((!eligible || eligible(context)) && guard && owner &&
                m_impl->findBinding(activation.handle)) {
                static_cast<void>(activate(context));
            }
            // Activation may have destroyed this manager and the event receiver.
            return true;
        }
    }
    if (keyRelease && !repeat) {
        m_impl->noteKeyRelease(keyToken);
    } else if (event->type() == QEvent::KeyPress && !repeat) {
        m_impl->noteKeyPress(keyToken);
    }
    const bool recovered =
        !keyRelease && !nativeRepeat && m_impl->isStaleAutoRepeat(keyToken, repeat);
    auto candidates = m_impl->candidates(input, repeat && !recovered, keyRelease);
    bool heldRepeat = false;
    if ((!keyRelease || repeat) && releaseOwners.value(keyToken) == this) {
        const auto& bindings = m_impl->m_bindings;
        for (auto it = bindings.cbegin(); it != bindings.cend(); ++it) {
            if (it->held.contains(keyToken)) {
                if (it->binding.autoRepeat && candidates.contains(it.key())) {
                    // Only the binding that owns this hold may receive its repeats.
                    candidates.clear();
                    candidates.append(it.key());
                    heldRepeat = true;
                    break;
                }
                event->accept();
                return true;
            }
        }
    }
    if (m_impl->inputSuspended() || m_impl->scopeInputBlocked(scopeWindow)) {
        return QObject::eventFilter(watched, event);
    }

    const ActivationContext context{watched, QApplication::focusWidget(), keyEvent, scopeWindow};
    if (keyRelease) {
        if (!repeat) {
            releaseOwners.remove(keyToken);
        }
        // Once a held binding is armed, accept its physical release even if
        // focus moved to another top-level widget in the same process.
        bool handled = false;
        for (const auto handle : candidates) {
            Impl::RegisteredBinding* registered = m_impl->findBinding(handle);
            if (registered == nullptr || registered->owner == nullptr) {
                continue;
            }

            if (!registered->held.remove(keyToken))
                continue;
            if (!registered->held.isEmpty()) {
                handled = true;
                continue;
            }

            const auto release = registered->binding.release;
            const QPointer<WindowShortcutManager> guard(this);
            if (release && release(context)) {
                handled = true;
            }
            if (!guard) {
                event->accept();
                return true;
            }
        }
        if (handled) {
            event->accept();
            return true;
        }
        return QObject::eventFilter(watched, event);
    }

    // ShortcutOverride and KeyPress must ask the same eligibility questions.
    // Each callback can remove a binding or destroy the window and its manager.
    const auto localOwner = m_impl->localOwner(candidates, input, !scopeWindow);
    const bool repeating = repeat && !recovered;
    if (event->type() == QEvent::KeyPress && !repeating) {
        if (!localOwner)
            m_impl->m_localPressOwners.remove(keyToken);
        else
            m_impl->m_localPressOwners.insert(keyToken, localOwner);
    }
    bool reserved = false;
    for (const auto handle : candidates) {
        auto* registered = m_impl->findBinding(handle);
        if (!registered || !registered->owner)
            continue;
        const auto& binding = registered->binding;
        const bool fallback = binding.onlyIfUnbound;
        if (fallback && reserved)
            break;
        // A held control may tolerate extra modifiers during a drag. Outside
        // that context only its exact shortcuts block a fallback such as Close.
        if (!fallback && binding.shortcuts.contains(input))
            reserved = true;
        if (registered->localAction &&
            (registered->localAction != localOwner ||
             (repeating &&
              (!binding.autoRepeat || m_impl->m_localPressOwners.value(keyToken) != localOwner))))
            continue;
        const auto trigger = binding.triggerFor(keyToken);
        if (trigger == Binding::ActivationTrigger::Tap && m_impl->pointerBlocksTap())
            continue;
        const QPointer<WindowShortcutManager> lifetime(this);
        const QPointer<QObject> receiver(watched);
        if (!scopeWindow) {
            const auto outside = registered->binding.canActivateOutsideScope;
            const bool allowed = outside && outside(context);
            if (!lifetime || !receiver)
                return true;
            registered = m_impl->findBinding(handle);
            if (!allowed || !registered || !registered->owner)
                continue;
        }
        const auto canActivate = registered->binding.canActivate;
        const bool allowed = !canActivate || canActivate(context);
        if (!lifetime || !receiver)
            return true;
        registered = m_impl->findBinding(handle);
        if (!allowed || !registered || !registered->owner)
            continue;
        if (event->type() == QEvent::ShortcutOverride) {
            event->accept();
            return true;
        }
        // An eligible command may decline the press without invoking Close.
        if (!fallback)
            reserved = true;
        if (repeat)
            m_impl->noteKeyPress(keyToken);
        if (trigger != Binding::ActivationTrigger::Press) {
            m_impl->m_releaseActivations.insert(keyToken, {handle, scopeWindow, trigger, input});
            releaseOwners.insert(keyToken, this);
            event->accept();
            return true;
        }
        const bool activated = m_impl->activatePress(handle, context, keyToken, recovered);
        if (activated || !receiver) {
            event->accept();
            return true;
        }
    }
    if (heldRepeat) {
        event->accept();
        return true;
    }
    return QObject::eventFilter(watched, event);
}

} // namespace snow_shot::presentation
