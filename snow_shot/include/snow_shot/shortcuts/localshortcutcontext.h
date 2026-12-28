// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"

#include <QMultiHash>

namespace snow_shot::shortcuts {

// A pair of commands can be independent, compete for every common chord, or
// support contextual fallback except for chords with a single canvas owner.
enum class ShortcutOverlap { None, ExclusiveOnly, Always };

[[nodiscard]] ShortcutOverlap localShortcutOverlap(QStringView first, QStringView second);
[[nodiscard]] bool conflictsOn(ShortcutOverlap overlap, ResolvedShortcut shortcut);
[[nodiscard]] bool isExclusiveCanvasShortcut(ResolvedShortcut shortcut);
[[nodiscard]] bool canvasShortcutAllowed(QStringView configurationKey, ResolvedShortcut shortcut);

// During recovery and registration an explicit or higher-priority binding can
// own a chord before we consider the remaining defaults or aliases.
class LocalShortcutOwners final {
  public:
    void add(const QString& key, ResolvedShortcut shortcut);
    [[nodiscard]] bool conflicts(QStringView key, ResolvedShortcut shortcut) const;
    void removeConflicts(QStringView key, ShortcutBindingList& bindings) const;

  private:
    QMultiHash<ResolvedShortcut, QString> m_owners;
};

inline bool isCanvasHistoryShortcut(QStringView key) {
    const auto* command = screenshotShortcutForKey(key);
    return command && command->targetsWindow(ShortcutTarget::Canvas);
}

inline bool isCanvasShortcut(QStringView key) {
    return key.startsWith(u"drawing_shortcuts/") || isCanvasHistoryShortcut(key);
}

} // namespace snow_shot::shortcuts
