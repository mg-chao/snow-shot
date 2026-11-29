// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/components/settingscustomwidget.h"

namespace snow_shot::presentation {
[[nodiscard]] SettingsCustomWidget*
createRadialMenuEditor(const settings::SettingsItemDefinition& definition,
                       settings::SettingsRuntimeSession& session, QWidget* parent);
} // namespace snow_shot::presentation
