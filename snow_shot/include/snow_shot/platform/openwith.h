// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFuture>
#include <QString>
#include <functional>

namespace snow_shot::platform {
// Accepted means the platform accepted the open request. Dismissal makes no change
// to the source document. The outcome can arrive after its window has gone away.
enum class OpenWithResult { Accepted, Dismissed, Failed };
using OpenWithLauncher = std::function<QFuture<OpenWithResult>(const QString&)>;
[[nodiscard]] QFuture<OpenWithResult> showOpenWith(const QString& path);
} // namespace snow_shot::platform
