// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/update/startupupdate.h"

namespace snow_shot::app {
class SingleInstanceCoordinator;

[[nodiscard]] update::StartupUpdateResult
runUpdateWithLaunchRequests(SingleInstanceCoordinator& instance, update::UpdateService& service,
                            bool foreground, const std::function<bool()>& flush,
                            std::chrono::milliseconds timeout = std::chrono::seconds(210));
} // namespace snow_shot::app
