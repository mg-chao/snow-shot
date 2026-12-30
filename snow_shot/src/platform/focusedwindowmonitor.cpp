// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/focusedwindowmonitor.h"

#include <utility>

namespace snow_shot::platform {
namespace {
constexpr int EVENT_WATCHDOG_MS = 3000;
constexpr int POLLING_INTERVAL_MS = 1000;
constexpr int WINDOW_SETTLE_MS = 80;
} // namespace

FocusedWindowMonitor::FocusedWindowMonitor(FocusedWindowObserver::Factory factory)
    : m_factory(std::move(factory)) {
    m_poll.setObjectName(QStringLiteral("focusedWindowPoll"));
    connect(&m_poll, &QTimer::timeout, this, [this] {
        refreshTarget();
        emit pollRequested();
    });
}

void FocusedWindowMonitor::updateSubscription() {
    if (!m_watchers) {
        m_poll.stop();
        m_observer.reset();
        m_targetChanged = false;
        return;
    }
    if (!m_poll.isActive() && m_factory) {
        m_observer = m_factory();
        if (m_observer) {
            connect(m_observer.get(), &FocusedWindowObserver::foregroundChanged, this, [this] {
                m_targetChanged = true;
                emit foregroundChanged();
            });
            connect(m_observer.get(), &FocusedWindowObserver::geometryChanged, this,
                    &FocusedWindowMonitor::geometryChanged);
        }
    }
    refreshTarget();
}

void FocusedWindowMonitor::refreshTarget() {
    m_targetChanged = false;
    // A failed hook or missing window/geometry notifications leave polling responsible
    // for restoring unregistered shortcuts. Preserve the one-second recovery interval.
    const bool covered = m_observer && m_observer->refreshTarget(m_geometryWatchers > 0);
    const int interval = covered ? EVENT_WATCHDOG_MS : POLLING_INTERVAL_MS;
    if (!m_poll.isActive() || m_poll.interval() != interval) {
        m_poll.setTimerType(covered ? Qt::CoarseTimer : Qt::PreciseTimer);
        m_poll.start(interval);
    }
}

FocusedWindowWatch::FocusedWindowWatch(FocusedWindowMonitor& monitor) : m_monitor(monitor) {
    m_refresh.setObjectName(QStringLiteral("focusedWindowRefresh"));
    m_refresh.setSingleShot(true);
    connect(&monitor, &FocusedWindowMonitor::foregroundChanged, this, [this] {
        if (active())
            schedule(0);
    });
    connect(&monitor, &FocusedWindowMonitor::geometryChanged, this, [this] {
        if (m_mode == Mode::Geometry)
            schedule(WINDOW_SETTLE_MS);
    });
    const auto refresh = [this] {
        if (active()) {
            consumePending();
            emit refreshRequested();
        }
    };
    connect(&monitor, &FocusedWindowMonitor::pollRequested, this, refresh);
    connect(&m_refresh, &QTimer::timeout, this, refresh);
}

FocusedWindowWatch::~FocusedWindowWatch() {
    setMode(Mode::Off);
}

void FocusedWindowWatch::setMode(Mode mode) {
    if (mode == m_mode)
        return;
    m_refresh.stop();
    if (active())
        --m_monitor.m_watchers;
    if (m_mode == Mode::Geometry)
        --m_monitor.m_geometryWatchers;
    m_mode = mode;
    if (active())
        ++m_monitor.m_watchers;
    if (m_mode == Mode::Geometry)
        ++m_monitor.m_geometryWatchers;
    m_monitor.updateSubscription();
}

void FocusedWindowWatch::consumePending() {
    m_refresh.stop();
    if (m_monitor.m_targetChanged)
        m_monitor.refreshTarget();
}

void FocusedWindowWatch::schedule(int delayMs) {
    // A pending foreground check takes priority over move/resize events.
    if (m_refresh.isActive() && m_refresh.interval() <= delayMs)
        return;
    m_refresh.start(delayMs);
    emit invalidated();
}

void FocusedWindowWatch::scheduleRetry() {
    schedule(WINDOW_SETTLE_MS);
}

} // namespace snow_shot::platform
