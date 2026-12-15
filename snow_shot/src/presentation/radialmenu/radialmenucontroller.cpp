// SPDX-License-Identifier: GPL-3.0-or-later
#include "radialmenucontroller.h"

#include "radialmenupopup.h"
#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/radialmenusettings.h"
#include "snow_shot/storage/settingsadapters.h"
#ifdef Q_OS_WIN
#include "snow_shot/platform/windows/monitorgeometry.h"
#include <qt_windows.h>
#endif
#include <QApplication>
#include <QCursor>
#include <QScreen>
#include <QtMath>
#include <utility>

namespace snow_shot::presentation {
namespace {
const auto kTranslationPageEnabled = QStringLiteral("extended_features/translation_page_enabled");

QScreen* screenAt(QPointF point) {
    return QGuiApplication::screenAt({qFloor(point.x()), qFloor(point.y())});
}

std::optional<QPoint> physicalPoint(QPointF logical, const QScreen* screen) {
#ifdef Q_OS_WIN
    if (screen) {
        const auto native = platform::windows::nativeMonitorRect(*screen);
        if (!native.isEmpty()) {
            const auto local = logical - screen->geometry().topLeft();
            return native.topLeft() + (local * screen->devicePixelRatio()).toPoint();
        }
    }
#else
    Q_UNUSED(logical);
    Q_UNUSED(screen);
#endif
    return std::nullopt;
}
} // namespace

RadialMenuController::RadialMenuController(GlobalShortcutManager& shortcuts, QObject* parent,
                                           std::function<QPointF()> pointer)
    : QObject(parent), m_shortcuts(shortcuts), m_pointer(std::move(pointer)) {
    m_timer.setInterval(8);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &RadialMenuController::pollInput);
    connect(&shortcuts, &GlobalShortcutManager::registrationsSuspended, this, [this] {
        if (m_mode == Mode::Shortcut)
            cancel();
        m_heldBindings.clear();
        m_timer.stop();
    });
    connect(&shortcuts, &GlobalShortcutManager::stateChanged, this,
            [this](GlobalShortcutAction action) {
                if (action == GlobalShortcutAction::RadialMenu && m_timer.isActive())
                    pollInput();
            });
    connect(qApp, &QGuiApplication::screenRemoved, this, [this](QScreen* removed) {
        if (!m_screen || m_screen == removed)
            cancel();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        m_heldBindings.clear();
        cancel();
        m_timer.stop();
    });
}
RadialMenuController::~RadialMenuController() = default;

QPointF RadialMenuController::pointerPosition() const {
    return m_pointer ? m_pointer() : QCursor::pos();
}

storage::RadialMenuLayout RadialMenuController::availableTools(bool translationPageEnabled) const {
    auto tools = m_tools;
    for (auto& id : tools) {
        if (!auxiliaryToolAvailable(id, AuxiliaryToolSurface::WheelMenu, translationPageEnabled))
            id.clear();
    }
    return tools;
}

void RadialMenuController::begin(Mode mode, QPointF position, QScreen* screen) {
    const auto& configuration = storage::ApplicationStorage::instance().configuration();
    if (!m_popup) {
        m_popup = std::make_unique<RadialMenuPopup>();
        connect(m_popup.get(), &RadialMenuPopup::clicked, this,
                [this](int target, QPointF globalPosition) {
                    if (m_mode == Mode::Click || m_mode == Mode::Shortcut)
                        finish(target, physicalPoint(globalPosition, m_screen));
                });
        connect(&configuration, &storage::ConfigurationStore::valueChanged, this,
                [this](const QString& key, const QJsonValue& value) {
                    if (key == QStringLiteral("screenshot/delay_seconds"))
                        m_popup->setDelaySeconds(value.toInt());
                    else if (key == kTranslationPageEnabled && m_mode != Mode::Closed)
                        m_popup->setTools(availableTools(value.toBool()));
                });
    }
    m_mode = mode;
    m_screen = screen;
    const storage::RadialMenuSettings preferences;
    m_tools = preferences.layout();
    m_popup->openAt(
        position, *screen, availableTools(configuration.value(kTranslationPageEnabled).toBool()),
        storage::ScreenshotSettings().delaySeconds(), mode == Mode::Drag, preferences.buttonSize());
}

void RadialMenuController::openPicker() {
    if (m_mode != Mode::Closed)
        return;
    const auto pos = pointerPosition();
    if (auto* screen = screenAt(pos))
        begin(Mode::Click, pos, screen);
}

void RadialMenuController::activateShortcut(int registrationId) {
    if (m_mode != Mode::Closed || !m_heldBindings.isEmpty()) {
        // Remember overlapping activations until their physical keys have drained.
        if (m_timer.isActive())
            m_heldBindings.insert(registrationId);
        return;
    }
    const auto state = m_shortcuts.inputState(registrationId);
    const auto pos = pointerPosition();
    auto* screen = screenAt(pos);
    if (!state || !state->anyShortcutKeyDown || !screen)
        return;
    m_trigger = registrationId;
    m_escapeDown = state->escapeDown;
    m_heldBindings.insert(registrationId);
    m_timer.start();
    begin(Mode::Shortcut, pos, screen);
}

void RadialMenuController::pollInput() {
    std::optional<GlobalShortcutInputState> triggerState;
    bool escapeIsShortcutKey = false;
    for (auto it = m_heldBindings.begin(); it != m_heldBindings.end();) {
        const auto state = m_shortcuts.inputState(*it);
        if (*it == m_trigger)
            triggerState = state;
        if (state)
            escapeIsShortcutKey |= state->escapeIsShortcutKey;
        if (!state || !state->anyShortcutKeyDown)
            it = m_heldBindings.erase(it);
        else
            ++it;
    }
    if (m_heldBindings.isEmpty())
        m_timer.stop();
    if (m_mode != Mode::Shortcut)
        return;
    if (!triggerState) {
        cancel();
        return;
    }
    const bool wasEscapeDown = std::exchange(m_escapeDown, triggerState->escapeDown);
    if (m_escapeDown && !wasEscapeDown && !escapeIsShortcutKey) {
        cancel();
        return;
    }
    if (triggerState->anyShortcutKeyDown) {
        m_popup->trackPointer(pointerPosition());
        return;
    }
#ifdef Q_OS_WIN
    if (!m_pointer && m_screen && QGuiApplication::platformName() == QStringLiteral("windows")) {
        const QRect monitor = platform::windows::nativeMonitorRect(*m_screen);
        POINT cursor{};
        if (!monitor.isEmpty() && GetPhysicalCursorPos(&cursor)) {
            const QPoint position(cursor.x, cursor.y);
            if (!monitor.contains(position)) {
                cancel();
                return;
            }
            const auto local = QPointF(position - monitor.topLeft()) / m_screen->devicePixelRatio();
            m_popup->trackPointer(m_screen->geometry().topLeft() + local);
            finish(m_popup->highlighted(), position);
            return;
        }
    }
#endif
    m_popup->trackPointer(pointerPosition());
    finish(m_popup->highlighted());
}

void RadialMenuController::handleGesture(const GlobalMouseDragEvent& event) {
    using Kind = GlobalMouseDragEvent::Kind;
    if (event.kind == Kind::Begin) {
        if (!event.id || m_mode != Mode::Closed) {
            if (event.id && event.id != m_gesture)
                emit gestureEnded(event.id);
            return;
        }
        QScreen* screen = nullptr;
        m_toLogical.reset();
        if (event.coordinateSpace == GlobalMouseCoordinateSpace::DesktopPoints) {
            screen = screenAt(event.position);
        }
#ifdef Q_OS_WIN
        else {
            // Cache the press monitor transform. Motion beyond that monitor is also
            // beyond the menu, including across mixed-DPI seams in Qt's desktop.
            for (auto* candidate : QGuiApplication::screens()) {
                const QRect native = platform::windows::nativeMonitorRect(*candidate);
                if (!native.contains(event.position.toPoint()))
                    continue;
                screen = candidate;
                const QRect logical = screen->geometry();
                m_toLogical.translate(logical.x(), logical.y());
                m_toLogical.scale(1.0 / screen->devicePixelRatio(),
                                  1.0 / screen->devicePixelRatio());
                m_toLogical.translate(-native.x(), -native.y());
                break;
            }
        }
#endif
        if (!screen) {
            emit gestureEnded(event.id);
            return;
        }
        m_gesture = event.id;
        begin(Mode::Drag, m_toLogical.map(event.position), screen);
        return;
    }
    if (m_mode != Mode::Drag || event.id != m_gesture)
        return;
    if (event.kind == Kind::Cancel) {
        cancel();
        return;
    }
    const auto logical = m_toLogical.map(event.position);
    m_popup->trackPointer(logical);
    if (event.kind == Kind::Finish) {
        const auto position = event.coordinateSpace == GlobalMouseCoordinateSpace::PhysicalPixels
                                  ? std::optional(event.position.toPoint())
                                  : physicalPoint(logical, m_screen);
        finish(m_popup->highlighted(), position);
    }
}

void RadialMenuController::cancel() {
    finish(radial::outside);
}

void RadialMenuController::finish(int target, std::optional<QPoint> physicalPosition) {
    if (m_mode == Mode::Closed)
        return;
    const auto id = m_popup->toolAt(target);
    const auto action = auxiliaryGlobalToolAction(id, AuxiliaryToolSurface::WheelMenu);
#ifdef Q_OS_WIN
    const WId wheelWindow = m_popup->internalWinId();
#else
    Q_UNUSED(physicalPosition);
#endif
    m_mode = Mode::Closed;
    m_trigger = 0;
    m_screen.clear();
    const auto gesture = std::exchange(m_gesture, 0);
    const QPointer<RadialMenuController> lifetime(this);
    m_popup->dismiss();
    if (lifetime && gesture)
        emit gestureEnded(gesture);
    if (!lifetime)
        return;
#ifdef Q_OS_WIN
    if (action == GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop) {
        if (physicalPosition && wheelWindow)
            emit toggleWindowAlwaysOnTopRequested(*physicalPosition, wheelWindow);
        return;
    }
#endif
    if (action)
        emit actionRequested(*action);
    else if (id == storage::radialMenuMainWindowId())
        emit showMainWindowRequested();
}
} // namespace snow_shot::presentation
