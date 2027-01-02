// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QStringList>
#include <optional>

namespace snow_shot::app {

// Check the shape before Qt consumes process options. Parse the Unicode URI separately.
enum class ScreenClipOperands { Unrelated, Invalid, Capture };
[[nodiscard]] ScreenClipOperands classifyScreenClipOperands(int argc, const char* const* argv);

[[nodiscard]] ScreenClipOperands classifyScreenClipOperands(const QStringList& arguments);

enum class CaptureLaunch { Screenshot, ScreenRecord };
[[nodiscard]] std::optional<CaptureLaunch> parseScreenClipUri(const QString& uri);
// Never send caller-supplied options or callback URLs through the instance channel.
[[nodiscard]] QStringList screenClipArguments(CaptureLaunch action);
} // namespace snow_shot::app
