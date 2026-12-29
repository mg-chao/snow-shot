// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/globalactioncatalog.h"

namespace snow_shot::presentation {
[[nodiscard]] inline bool auxiliaryToolAvailable(const QString& id, AuxiliaryToolSurface surface,
                                                 bool translationPageEnabled) {
    const char* translationId =
        auxiliaryGlobalToolId(GlobalShortcutAction::TranslateSelectedText, surface);
    return translationPageEnabled || !translationId || id != QLatin1String(translationId);
}

[[nodiscard]] inline std::optional<GlobalShortcutAction>
auxiliaryGlobalToolAction(const QString& id, AuxiliaryToolSurface surface) {
    if (id.isEmpty())
        return std::nullopt;
    for (const auto& traits : globalActionTraitsCatalog) {
        const char* toolId = auxiliaryGlobalToolId(traits.action, surface);
        if (toolId && id == QLatin1String(toolId))
            return traits.action;
    }
    return std::nullopt;
}
} // namespace snow_shot::presentation
