// SPDX-License-Identifier: GPL-3.0-or-later
#include "startuplaunch.h"

#include "snow_shot/app/shelllaunchcoordinator.h"
#include "snow_shot/app/singleinstancecoordinator.h"

#include <QScopeGuard>

namespace snow_shot::app {

update::StartupUpdateResult runUpdateWithLaunchRequests(SingleInstanceCoordinator& instance,
                                                        update::UpdateService& service,
                                                        bool foreground,
                                                        const std::function<bool()>& flush,
                                                        std::chrono::milliseconds timeout) {
    // Receipts issued before installing this gate already belong to the current process.
    if (instance.hasPendingLaunchRequests())
        return update::StartupUpdateResult::ContinueStartup;

    using Launch = ShellLaunchCoordinator;
    Launch launches;
    if (foreground)
        launches.retainUpdate(Launch::Activation::Foreground);
    std::stop_source interruption;
    instance.setLaunchRequestAdmission([&](const QStringList& arguments) {
        const auto request = Launch::parse(arguments);
        if (!service.handoffPending())
            return !std::holds_alternative<Launch::Invalid>(request);
        return launches.acceptsUpdate(request, [&](const QStringList& candidate) {
            return service.acceptsRelaunchArguments(candidate);
        });
    });
    const auto received =
        QObject::connect(&instance, &SingleInstanceCoordinator::launchRequestReceived, &service,
                         [&](const QStringList& arguments) {
                             const auto request = Launch::parse(arguments);
                             if (std::holds_alternative<CaptureLaunch>(request)) {
                                 // The instance queue delivers the capture exactly once on normal
                                 // startup.
                                 interruption.request_stop();
                                 return;
                             }
                             launches.retainUpdate(request);
                             if (service.handoffPending())
                                 service.setRelaunchArguments(launches.updateArguments());
                         });
    const auto cleanup = qScopeGuard([&] {
        QObject::disconnect(received);
        instance.setLaunchRequestAdmission({});
    });
    return update::runStartupUpdate(
        service, flush,
        {.timeout = timeout,
         .relaunchArguments = [&] { return launches.updateArguments(); },
         .interruption = interruption.get_token()});
}

} // namespace snow_shot::app
