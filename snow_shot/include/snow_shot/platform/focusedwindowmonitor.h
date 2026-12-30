// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/focusedwindowobserver.h"

#include <QTimer>

namespace snow_shot::platform {

// One native subscription and watchdog per application, shared by independent policies.
// The monitor lives on the GUI thread and outlives its watches.
class FocusedWindowMonitor final : public QObject {
    Q_OBJECT
  public:
    explicit FocusedWindowMonitor(
        FocusedWindowObserver::Factory factory = createFocusedWindowObserver);

  signals:
    void foregroundChanged();
    void geometryChanged();
    void pollRequested();

  private:
    friend class FocusedWindowWatch;
    void updateSubscription();
    void refreshTarget();

    FocusedWindowObserver::Factory m_factory;
    std::unique_ptr<FocusedWindowObserver> m_observer;
    QTimer m_poll{this};
    int m_watchers = 0;
    int m_geometryWatchers = 0;
    bool m_targetChanged = false;
};

// Coalesce notifications independently so a synchronous input check can consume its
// pending refresh without delaying or cancelling the toolbar's own screen check.
class FocusedWindowWatch final : public QObject {
    Q_OBJECT
  public:
    enum class Mode { Off, Foreground, Geometry };
    explicit FocusedWindowWatch(FocusedWindowMonitor& monitor);
    ~FocusedWindowWatch() override;
    void setMode(Mode mode);
    [[nodiscard]] bool active() const {
        return m_mode != Mode::Off;
    }
    void consumePending();
    void scheduleRetry();

  signals:
    void invalidated();
    void refreshRequested();

  private:
    void schedule(int delayMs);
    FocusedWindowMonitor& m_monitor;
    QTimer m_refresh{this};
    Mode m_mode = Mode::Off;
};

} // namespace snow_shot::platform
