// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "snow_shot/shortcuts/shortcutbinding.h"

namespace snow_shot::shortcuts::keyboard {

#ifdef Q_OS_MACOS
inline constexpr auto platform = ShortcutPlatform::MacOS;
#else
inline constexpr auto platform = ShortcutPlatform::Windows;
#endif

[[nodiscard]] bool validCode(ShortcutPlatform system, quint32 code);
[[nodiscard]] quint32 normalizeCode(ShortcutPlatform system, quint32 code, ShortcutPolicy policy);
[[nodiscard]] std::optional<quint32> eventCode(const QKeyEvent& event, ShortcutPolicy policy);
[[nodiscard]] std::optional<quint32> bindingCode(const ShortcutBinding& binding,
                                                 QKeyCombination combination,
                                                 ShortcutPlatform system, ShortcutPolicy policy);
[[nodiscard]] Qt::Key keyForCode(quint32 code);
[[nodiscard]] bool isKeypad(quint32 code);

} // namespace snow_shot::shortcuts::keyboard
