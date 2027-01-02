#ifndef SNOW_SHOT_APP_APPLICATIONCONTROLLER_H
#define SNOW_SHOT_APP_APPLICATIONCONTROLLER_H

#include <QObject>
#include "snow_shot/app/shelllaunchcoordinator.h"

#include <memory>
#include <functional>

class QApplication;

namespace snow_shot::app {
class ApplicationController final : public QObject {
    Q_OBJECT

  public:
    using Launch = ShellLaunchCoordinator::Request;
    // The initial request determines which services are needed before the first frame.
    explicit ApplicationController(QApplication& application, Launch initial = {},
                                   QObject* parent = nullptr);
    ~ApplicationController() override;

    struct StartupTasks {
        // Install the live handler and dispatch requests accepted during startup.
        std::function<void()> startLaunchDelivery;
        std::function<void()> maintenance;
    };
    // Present the initial request and drain queued launches before idle maintenance.
    void start(StartupTasks tasks = {});
    void showMainWindow();
    // Ordinary IPC is classified on delivery. Only updater handoff needs a
    // prospective capacity check before acknowledging a transport receipt.
    [[nodiscard]] bool acceptsLaunchRequest(const QStringList& arguments) const;
    void handleLaunchRequest(const Launch& request,
                             std::function<void()> firstPresentationFinished = {});
    void restorePinnedWindows();

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace snow_shot::app

#endif // SNOW_SHOT_APP_APPLICATIONCONTROLLER_H
