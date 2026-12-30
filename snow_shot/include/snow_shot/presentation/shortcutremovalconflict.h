// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/shortcutdisplaytext.h"
#include "snow_shot/presentation/translatabletext.h"

#include <QCoreApplication>

namespace snow_shot::presentation {

// Keep the original titles and binding so an open editor follows language and layout changes.
struct ShortcutRemovalConflict {
    settings::TranslatableText firstAction;
    settings::TranslatableText secondAction;
    shortcuts::ShortcutBinding binding;

    [[nodiscard]] QString message() const {
        return QCoreApplication::translate("SettingsCatalog",
                                           "Change the shortcut for %1 or %2 before removing %3")
            .arg(firstAction.translated(), secondAction.translated(),
                 presentation::formatShortcutDisplayText(binding));
    }
};

} // namespace snow_shot::presentation
