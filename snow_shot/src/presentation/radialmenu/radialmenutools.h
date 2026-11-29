// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/presentation/settings/settingscatalog.h"
#include "snow_shot/storage/radialmenusettings.h"

namespace snow_shot::presentation::radial {
[[nodiscard]] inline const settings::ShortcutToolPresentation* toolPresentation(const QString& id) {
    if (id == storage::radialMenuMainWindowId()) {
        static const auto mainWindow = [] {
            for (const auto& group : settings::builtInTrayCommandManifest().groups) {
                for (const auto& option : group.options) {
                    if (option.kind == settings::SettingsTrayMenuOptionKind::ShowMainWindow)
                        return settings::ShortcutToolPresentation{option.label, option.iconFactory};
                }
            }
            Q_UNREACHABLE();
        }();
        return &mainWindow;
    }
    const auto action = auxiliaryGlobalToolAction(id, AuxiliaryToolSurface::WheelMenu);
    return action ? settings::builtInShortcutTool(*action) : nullptr;
}
} // namespace snow_shot::presentation::radial
