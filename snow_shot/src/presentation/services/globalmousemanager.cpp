#include "snow_shot/presentation/globalmousemanager.h"
#include "snow_shot/presentation/focusedinputcontroller.h"
#include "snow_shot/storage/applicationstorage.h"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <algorithm>
#include <optional>
#include <utility>

namespace snow_shot::presentation {
namespace {
using Kind = GlobalMouseDragEvent::Kind;

bool isCapture(const GlobalMouseDragEvent& event) {
    return event.action != settings::SettingsGlobalMouseAction::RadialMenu;
}

// Protected by the manager's mutex. Both GUI delivery and frame sampling consume
// the same ordered stream. Only a trailing movement can be replaced.
class DragEventQueue {
  public:
    void push(const GlobalMouseDragEvent& event) {
        if (event.kind == Kind::Cancel && isCapture(event)) {
            // Escape can overtake admission even after button-up. An admitted
            // gesture no longer has a Begin here and must receive its Cancel.
            for (auto i = m_events.size(); i > 0;) {
                const auto& previous = m_events[--i];
                if (previous.id != event.id)
                    break;
                if (previous.kind == Kind::Begin) {
                    m_captureEventCount -= m_events.size() - i;
                    m_events.resize(i);
                    return;
                }
            }
        }
        if (!m_events.isEmpty() && m_events.last().kind == Kind::Update &&
            m_events.last().id == event.id && event.kind != Kind::Begin) {
            m_events.last() = event;
        } else {
            m_events.push_back(event);
            if (isCapture(event))
                ++m_captureEventCount;
        }
    }

    [[nodiscard]] std::optional<Qt::EventPriority> priority() const {
        if (m_events.isEmpty() ||
            (m_moveAnnounced && m_events.size() == 1 && m_events.front().kind == Kind::Update))
            return std::nullopt;
        // A capture may bring earlier events forward but must never pass them.
        return m_captureEventCount ? Qt::HighEventPriority : Qt::NormalEventPriority;
    }

    struct Delivery {
        GlobalMouseDragEvent event;
        bool requestFrame;
    };

    Delivery next(quint64 activeId) {
        const auto& first = m_events.front();
        if (first.kind == Kind::Update && first.id == activeId && m_events.size() == 1 &&
            isCapture(first)) {
            m_moveAnnounced = true;
            return {first, true};
        }
        return {takeFirst(), false};
    }

    std::optional<GlobalMouseDragEvent> sample(quint64 id, bool active, bool includeTerminal) {
        if (m_events.isEmpty() || m_events.front().id != id)
            return std::nullopt;
        const auto kind = m_events.front().kind;
        if (kind == Kind::Begin || (!includeTerminal && kind != Kind::Update) ||
            (!active && kind != Kind::Cancel))
            return std::nullopt;
        auto event = takeFirst();
        // The hidden reveal must see Escape even if button-up arrived first.
        if (event.kind == Kind::Finish && !m_events.isEmpty() && m_events.front().id == id &&
            m_events.front().kind == Kind::Cancel)
            return takeFirst();
        return event;
    }

    void discard(const GlobalMouseDragEvent& begin) {
        m_moveAnnounced = false;
        const auto removed =
            m_events.removeIf([&](const auto& event) { return event.id == begin.id; });
        if (isCapture(begin))
            m_captureEventCount -= removed;
    }

  private:
    GlobalMouseDragEvent takeFirst() {
        m_moveAnnounced = false;
        if (isCapture(m_events.front()))
            --m_captureEventCount;
        return m_events.takeFirst();
    }

    QVector<GlobalMouseDragEvent> m_events;
    // The recognizer latches the action for each id. Replacing a move cannot
    // change priority, and checking for urgent work stays constant-time.
    qsizetype m_captureEventCount = 0;
    bool m_moveAnnounced = false;
};

struct DragDeliveryEvent final : QEvent {
    static Type eventType() {
        static const auto type = static_cast<Type>(registerEventType());
        return type;
    }

    DragDeliveryEvent(quint64 generation, Qt::EventPriority priority)
        : QEvent(eventType()), epoch(generation), priority(priority) {}
    const quint64 epoch;
    const Qt::EventPriority priority;
};
} // namespace

struct GlobalMouseManager::Impl {
    Impl(GlobalMouseManager& owner, std::unique_ptr<GlobalMouseBackend> input,
         FocusedInputController* controller)
        : q(owner), backend(input ? std::move(input) : createGlobalMouseBackend()),
          focus(controller) {
        if (focus)
            configuration.focusBlocked = focus->mouseBlocked();
    }

    void reload() {
        configuration.bindings.clear();
        auto& store = storage::ApplicationStorage::instance().configuration();
        for (const auto& [action, key] : settings::globalMouseActionSettings) {
            const auto value = store.value(QString(key)).toObject();
            const auto binding = globalMouseBinding(
                action, {value.value(QStringLiteral("activation_key")).toVariant().toStringList(),
                         value.value(QStringLiteral("mouse_button")).toString()});
            // A section reset may restore a gesture still saved in another section.
            if (binding && std::ranges::none_of(configuration.bindings, [&](const auto& active) {
                    return active.button == binding->button &&
                           active.modifiers == binding->modifiers;
                })) {
                configuration.bindings.push_back(*binding);
            }
        }
        configureBackend();
    }

    void configureBackend() {
        if (globalMouseEnabled && (!focus || !focus->mouseSuppressed())) {
            backend->configure(configuration);
        } else {
            // Preview buttons still use the availability of their own action.
            backend->configure(
                {{}, configuration.captureAvailable, configuration.radialMenuAvailable});
        }
    }

    bool& wakeQueued(Qt::EventPriority priority) {
        return priority == Qt::HighEventPriority ? highWakeQueued : normalWakeQueued;
    }

    // Reserve at most one wake per priority under the lock, then release it
    // before calling Qt. Stale wakes recheck the queue before consuming it.
    void scheduleDelivery(QMutexLocker<QMutex> lock) {
        if (delivering)
            return;
        const auto priority = pending.priority();
        if (!priority || std::exchange(wakeQueued(*priority), true))
            return;
        const auto epoch = generation;
        lock.unlock();
        QCoreApplication::postEvent(&q, new DragDeliveryEvent(epoch, *priority), *priority);
    }

    void post(const GlobalMouseDragEvent& event, quint64 epoch) {
        QMutexLocker lock(&mutex);
        if (epoch != generation)
            return;
        pending.push(event);
        scheduleDelivery(std::move(lock));
    }

    void deliver(const DragDeliveryEvent& wake) {
        QMutexLocker lock(&mutex);
        if (wake.epoch != generation || !started)
            return;
        wakeQueued(wake.priority) = false;
        if (delivering)
            return;
        delivering = true;
        while (pending.priority() == wake.priority) {
            const auto [event, requestFrame] = pending.next(activeId);
            if (requestFrame) {
                delivering = false;
                lock.unlock();
                emit q.dragUpdatePending(event.id, event.position);
                return;
            }
            if (event.kind == Kind::Begin && !event.fromSettingsButton && focus) {
                // Native delivery can precede a focus hint. Do not admit a queued
                // gesture until the current window has been checked on the GUI thread.
                lock.unlock();
                const QPointer<GlobalMouseManager> lifetime(&q);
                const bool allowed = focus->allowsMouseActivation();
                if (!lifetime)
                    return;
                if (!allowed)
                    backend->cancel(event.id);
                lock.relock();
                if (wake.epoch != generation || !started)
                    return;
                if (!allowed) {
                    pending.discard(event);
                    continue;
                }
            }
            if (event.kind == Kind::Begin) {
                activeId = pendingCaptureId = event.id;
                pendingCaptureEvent = event;
            } else if (event.kind == Kind::Cancel && pendingCaptureId == event.id) {
                activeId = pendingCaptureId = 0;
            } else if (event.id != activeId) {
                continue;
            } else if (event.kind == Kind::Finish) {
                activeId = 0;
            }
            lock.unlock();
            const QPointer<GlobalMouseManager> lifetime(&q);
            emit q.dragEvent(event);
            if (!lifetime)
                return;
            lock.relock();
            if (wake.epoch != generation || !started)
                return;
        }
        delivering = false;
        scheduleDelivery(std::move(lock));
    }

    GlobalMouseManager& q;
    std::unique_ptr<GlobalMouseBackend> backend;
    FocusedInputController* const focus;
    GlobalMouseConfiguration configuration;
    GlobalMousePermissionState permission;
    QMetaObject::Connection configurationConnection;
    QMutex mutex;
    DragEventQueue pending;
    quint64 generation = 0;
    quint64 activeId = 0;
    // Release stops frame pacing, but capture preparation may still need cancellation.
    quint64 pendingCaptureId = 0;
    GlobalMouseDragEvent pendingCaptureEvent;
    bool highWakeQueued = false;
    bool normalWakeQueued = false;
    bool delivering = false;
    bool started = false;
    bool globalMouseEnabled = true;
};

GlobalMouseManager::GlobalMouseManager(std::unique_ptr<GlobalMouseBackend> backend,
                                       FocusedInputController* focus, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(backend), focus)) {}
GlobalMouseManager::~GlobalMouseManager() {
    disconnect(this, nullptr, nullptr, nullptr);
    shutdown();
}

void GlobalMouseManager::customEvent(QEvent* event) {
    if (event->type() == DragDeliveryEvent::eventType()) {
        m_impl->deliver(*static_cast<DragDeliveryEvent*>(event));
        return;
    }
    QObject::customEvent(event);
}

void GlobalMouseManager::initialize() {
    auto& impl = *m_impl;
    if (impl.started) {
        return;
    }
    impl.started = true;
    const quint64 epoch = impl.generation;
    impl.configurationConnection =
        observeGlobalInputs(impl.focus, this, [this](const GlobalInputUpdate& update) {
            if (update.mouseBindingsChanged)
                m_impl->reload();
            else if (update.mouseSuppressionChanged)
                m_impl->configureBackend();
        });
    impl.reload();
    impl.backend->setPermissionRefreshHandler([this, epoch] {
        QMetaObject::invokeMethod(
            this,
            [this, epoch] {
                if (m_impl->started && epoch == m_impl->generation)
                    emit permissionRefreshRequested();
            },
            Qt::QueuedConnection);
    });
    impl.backend->setStateHandler([this, epoch](GlobalMousePermissionState state) {
        QMetaObject::invokeMethod(
            this,
            [this, epoch, state] {
                if (!m_impl->started || epoch != m_impl->generation || m_impl->permission == state)
                    return;
                m_impl->permission = state;
                emit permissionStateChanged(state);
                using Status = GlobalMousePermissionState::Status;
                if (state.status == Status::ListenRequired ||
                    state.status == Status::AccessibilityRequired ||
                    state.status == Status::Unavailable)
                    emit operationFailed(globalMousePermissionMessage(state));
            },
            Qt::QueuedConnection);
    });
    impl.permission = impl.backend->permissionState();
    emit permissionStateChanged(impl.permission);
    impl.backend->start(
        [this, epoch](GlobalMouseDragEvent event) { m_impl->post(event, epoch); },
        [this, epoch](quint32 code) {
            QMetaObject::invokeMethod(
                this,
                [this, code, epoch]() {
                    if (m_impl->started && epoch == m_impl->generation) {
                        qWarning("Global mouse input initialization failed: %u", code);
                        emit operationFailed(
                            tr("Global mouse input is unavailable (error %1)").arg(code));
                    }
                },
                Qt::QueuedConnection);
        });
}

Qt::KeyboardModifiers GlobalMouseManager::heldActivationModifiers() const {
    const auto held = m_impl->backend->heldActivationModifiers();
    Qt::KeyboardModifiers modifiers;
    modifiers.setFlag(Qt::ShiftModifier, held.testFlag(GlobalMouseModifier::Shift));
    modifiers.setFlag(Qt::AltModifier, held.testFlag(GlobalMouseModifier::Alt));
#ifdef Q_OS_MACOS
    modifiers.setFlag(Qt::ControlModifier, held.testFlag(GlobalMouseModifier::Command));
    modifiers.setFlag(Qt::MetaModifier, held.testFlag(GlobalMouseModifier::Control));
#else
    modifiers.setFlag(Qt::ControlModifier, held.testFlag(GlobalMouseModifier::Control));
    modifiers.setFlag(Qt::MetaModifier, held.testFlag(GlobalMouseModifier::Super));
#endif
    return modifiers;
}

bool GlobalMouseManager::shortcutKeyDown(shortcuts::PhysicalKey key) const {
    return m_impl->backend->shortcutKeyDown(static_cast<quint32>(key));
}

void GlobalMouseManager::deliverPendingDrag(quint64 id, bool includeTerminal) {
    std::optional<GlobalMouseDragEvent> event;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (!id || id != m_impl->pendingCaptureId)
            return;
        event = m_impl->pending.sample(id, id == m_impl->activeId, includeTerminal);
        if (!event)
            return;
        if (event->kind != Kind::Update)
            m_impl->activeId = 0;
        if (event->kind == Kind::Cancel)
            m_impl->pendingCaptureId = 0;
        m_impl->scheduleDelivery(std::move(lock));
    }
    emit dragEvent(*event);
}

void GlobalMouseManager::beginButtonDrag(settings::SettingsGlobalMouseAction action) {
    if (m_impl->started && m_impl->configuration.allows(action)) {
        m_impl->backend->beginButtonDrag(action);
    }
}

GlobalMousePermissionState GlobalMouseManager::permissionState() const {
    return m_impl->permission;
}

void GlobalMouseManager::usePermissionSnapshot(bool listen, bool accessibility) {
    m_impl->backend->usePermissionSnapshot(listen, accessibility);
}
void GlobalMouseManager::refreshPermission() {
    m_impl->backend->refreshPermission();
}

void GlobalMouseManager::requestPermission() {
    m_impl->backend->requestPermission();
    refreshPermission();
}

void GlobalMouseManager::openPermissionSettings() {
    m_impl->backend->openPermissionSettings();
}

void GlobalMouseManager::shutdown() {
    if (!m_impl->started) {
        return;
    }
    const auto pendingId = m_impl->pendingCaptureId;
    auto cancellation = m_impl->pendingCaptureEvent;
    cancellation.kind = GlobalMouseDragEvent::Kind::Cancel;
    m_impl->started = false;
    disconnect(m_impl->configurationConnection);
    m_impl->backend->stop();
    {
        QMutexLocker lock(&m_impl->mutex);
        ++m_impl->generation;
        m_impl->activeId = 0;
        m_impl->pendingCaptureId = 0;
        m_impl->highWakeQueued = false;
        m_impl->normalWakeQueued = false;
        m_impl->delivering = false;
        m_impl->pending = {};
    }
    m_impl->permission = {};
    emit permissionStateChanged(m_impl->permission);
    // Complete teardown before invoking subscribers, which may restart the manager.
    if (pendingId != 0)
        emit dragEvent(cancellation);
}

bool GlobalMouseManager::globalMouseEnabled() const {
    return m_impl->globalMouseEnabled;
}

void GlobalMouseManager::setGlobalMouseEnabled(bool enabled) {
    if (m_impl->globalMouseEnabled == enabled)
        return;
    m_impl->globalMouseEnabled = enabled;
    m_impl->configureBackend();
    emit globalMouseEnabledChanged(enabled);
}

void GlobalMouseManager::setCaptureAvailable(bool available) {
    m_impl->configuration.captureAvailable = available;
    m_impl->configureBackend();
}

void GlobalMouseManager::setRadialMenuAvailable(bool available) {
    m_impl->configuration.radialMenuAvailable = available;
    m_impl->configureBackend();
}

void GlobalMouseManager::cancelGesture(quint64 id) {
    if (m_impl->pendingCaptureId == id) {
        m_impl->pendingCaptureId = 0;
        m_impl->activeId = 0;
        QMutexLocker lock(&m_impl->mutex);
        m_impl->pending.discard(m_impl->pendingCaptureEvent);
        m_impl->scheduleDelivery(std::move(lock));
    }
    m_impl->backend->cancel(id);
}
QString globalMousePermissionMessage(const GlobalMousePermissionState& state) {
    using Status = GlobalMousePermissionState::Status;
    switch (state.status) {
    case Status::Ready:
        return GlobalMouseManager::tr("Global mouse gestures are ready");
    case Status::ListenRequired:
        return GlobalMouseManager::tr("Allow Snow Shot in System Settings > Privacy & Security > "
                                      "Input Monitoring to use global mouse gestures");
    case Status::AccessibilityRequired:
        return GlobalMouseManager::tr("Allow Snow Shot in System Settings > Privacy & Security > "
                                      "Accessibility to use global mouse gestures");
    case Status::Unavailable:
        return GlobalMouseManager::tr(
            "Global mouse input is unavailable. Check permissions and retry");
    case Status::Suspended:
        return GlobalMouseManager::tr(
            "Global mouse gestures are paused while this session is inactive");
    case Status::Unknown:
        return GlobalMouseManager::tr("Checking global mouse permissions...");
    }
    return {};
}
} // namespace snow_shot::presentation
