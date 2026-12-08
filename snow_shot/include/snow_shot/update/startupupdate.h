#pragma once

#include "snow_shot/update/updateservice.h"

#include <chrono>
#include <functional>
#include <optional>

namespace snow_shot::update {

[[nodiscard]] UpdateService::Options defaultUpdateServiceOptions();

#ifndef Q_OS_MACOS
[[nodiscard]] std::optional<bool> updateTransactionPending(const QString& helperPath,
                                                           const QString& root);
#endif

// Internal updater relaunches skip the startup gate once, including after rollback.
[[nodiscard]] bool isStartupUpdateRelaunch(const QStringList& arguments);
// Explicit file opens keep background updates but do not wait for the startup gate.
[[nodiscard]] bool startupUpdateMayDelayLaunch(const QStringList& arguments);
[[nodiscard]] QStringList normalStartupArguments(QStringList arguments);
// Automatic updates return to the tray unless a new launch requests the main window.
[[nodiscard]] QStringList startupUpdateShellArguments(bool foregroundRequested,
                                                      const QStringList& fileArguments);
[[nodiscard]] QStringList startupUpdateRelaunchArguments(bool foregroundRequested = false,
                                                         const QStringList& imagePaths = {});

enum class StartupUpdateResult { ContinueStartup, ExitForUpdate };

// Keep Qt and single-instance IPC responsive while the updater prepares its handoff.
// Only a committed handoff ends startup; errors and cancellation continue normally.
[[nodiscard]] StartupUpdateResult
runStartupUpdate(UpdateService& service, const std::function<bool()>& flush,
                 const std::function<bool()>& foregroundRequested = {},
                 std::chrono::milliseconds timeout = std::chrono::seconds(210),
                 const std::function<QStringList()>& relaunchArguments = {});

} // namespace snow_shot::update
