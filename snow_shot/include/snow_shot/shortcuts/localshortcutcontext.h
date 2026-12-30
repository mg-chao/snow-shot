// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"

#include <QHash>
#include <optional>

namespace snow_shot::shortcuts {

struct LocalShortcutMatch {
    const LocalShortcut* action;
    bool exact = true;
};

// Multiple gesture handlers for the same action count as one contender.
// An unavailable owner still reserves its key. A tie has no owner.
struct LocalShortcutDecision {
    const LocalShortcut* first = nullptr;
    const LocalShortcut* tied = nullptr;

    [[nodiscard]] const LocalShortcut* owner() const {
        return tied ? nullptr : first;
    }
};

[[nodiscard]] LocalShortcutDecision
resolveLocalShortcut(LocalShortcutContext context, ResolvedShortcut chord,
                     std::span<const LocalShortcutMatch> matches);

// Select current screen owns the platform Select All bindings only while
// editing an area. Other hosts and modes can still use the same chord.
[[nodiscard]] const ResolvedShortcutList& selectCurrentScreenShortcuts();
[[nodiscard]] bool alwaysReserved(const LocalShortcut& action, ResolvedShortcut chord);

using LocalShortcutActions = QList<const LocalShortcut*>;

// Both commands are reported for the editor. Only recovery chooses which
// alias to remove. Live dispatch never breaks an equal-rank tie.
struct LocalShortcutConflict {
    enum class Reason { Tie, Exclusive };
    const LocalShortcut* first;
    const LocalShortcut* second;
    Reason reason;
};

struct LocalShortcutResolution {
    QMap<LocalShortcutContext, const LocalShortcut*> winners;
    LocalShortcutActions ineffective;
    std::optional<LocalShortcutConflict> conflict;

    [[nodiscard]] bool valid() const {
        return !conflict && ineffective.isEmpty();
    }
};

[[nodiscard]] LocalShortcutResolution resolveLocalShortcutOwners(ResolvedShortcut chord,
                                                                 LocalShortcutActions actions);

// Find the smallest set of current owners to release for a new assignment.
// The remaining owners must still win in at least one context each.
[[nodiscard]] std::optional<LocalShortcutActions> shortcutReleasesFor(ResolvedShortcut chord,
                                                                      LocalShortcutActions owners,
                                                                      const LocalShortcut& target);

// Each returned set must change atomically. Sets can overlap within a chord
// and across the different aliases of one command.
struct LocalShortcutTransfer {
    LocalShortcutActions retained;
    LocalShortcutActions released;
    LocalShortcutActions acquired;

    [[nodiscard]] QList<LocalShortcutActions> dependencies(ResolvedShortcut chord) const;
};

[[nodiscard]] bool canvasShortcutAllowed(QStringView configurationKey, ResolvedShortcut shortcut);
[[nodiscard]] bool isReservedPaste(QStringView key, const ShortcutBinding& binding);
[[nodiscard]] bool reservesPaste(const LocalShortcut& action);
[[nodiscard]] const ResolvedShortcutList& pasteShortcuts();

// Immutable, implicitly shared snapshot. The same index works for committed
// bindings in a window and for the current drafts in a settings session.
class LocalShortcutIndex final {
  public:
    using Assignments = QHash<const LocalShortcut*, ShortcutBindingList>;

    explicit LocalShortcutIndex(Assignments assignments);
    [[nodiscard]] ShortcutBindingList bindings(const LocalShortcut& action) const;
    [[nodiscard]] LocalShortcutActions actionsForChord(ResolvedShortcut chord) const;
    [[nodiscard]] ShortcutBindingMap screenshotBindings() const;
    [[nodiscard]] ShortcutBindingMap visible(LocalShortcutContext context) const;

  private:
    void addImplicitEnter(ShortcutBindingMap& result) const;

    Assignments m_assignments;
    QHash<ResolvedShortcut, QList<LocalShortcutMatch>> m_matches;
};

inline bool isCanvasShortcut(QStringView key) {
    const auto* action = localShortcut(key);
    return action && action->targetsWindow(ShortcutTarget::Canvas);
}

} // namespace snow_shot::shortcuts
