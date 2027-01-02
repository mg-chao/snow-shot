#pragma once

#include "snow_shot/update/updateservice.h"

#include <chrono>
#include <functional>
#include <optional>
#include <stop_token>

class QIODevice;

namespace snow_shot::update {

[[nodiscard]] UpdateService::Options defaultUpdateServiceOptions();

#ifndef Q_OS_MACOS
[[nodiscard]] std::optional<bool> updateTransactionPending(const QString& helperPath,
                                                           const QString& root,
                                                           int timeoutMilliseconds = 10000);
[[nodiscard]] bool startUpdateRecovery(const QString& helperPath, const QStringList& arguments,
                                       qint64* pid);
// Empty on success. Failure stages are stable diagnostic identifiers.
[[nodiscard]] QString exchangeRecoveryHandoff(QIODevice* channel);
#endif

// Internal updater relaunches skip the startup gate once, including after rollback.
[[nodiscard]] bool isStartupUpdateRelaunch(const QStringList& arguments);
[[nodiscard]] QStringList normalStartupArguments(QStringList arguments);
enum class StartupUpdateResult { ContinueStartup, ExitForUpdate };

struct StartupUpdateOptions {
    std::chrono::milliseconds timeout = std::chrono::seconds(210);
    std::function<QStringList()> relaunchArguments{};
    // Request interruption only on the event loop thread before handoff.
    std::stop_token interruption{};
};

// Keep Qt and single-instance IPC responsive while the updater prepares its handoff.
// Only a committed handoff ends startup; errors and cancellation continue normally.
[[nodiscard]] StartupUpdateResult runStartupUpdate(UpdateService& service,
                                                   const std::function<bool()>& flush,
                                                   const StartupUpdateOptions& options = {});

} // namespace snow_shot::update
