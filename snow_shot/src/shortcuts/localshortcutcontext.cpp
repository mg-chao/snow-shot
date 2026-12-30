// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/shortcuts/localshortcutcontext.h"

#include <QGuiApplication>
#include <QVarLengthArray>
#include <algorithm>
#include <optional>
#include <utility>

namespace snow_shot::shortcuts {
namespace {
template <Qt::Key Key> PhysicalKey position() {
    static const auto key = resolveShortcut(QKeyCombination(Key)).key;
    return key;
}

bool reservedForScreenSelection(LocalShortcutContext context, ResolvedShortcut chord) {
    using Context = LocalShortcutContext;
    switch (context.mode) {
    case Context::ScreenshotSelection:
    case Context::ScreenshotMoving:
    case Context::ScreenshotMultiRegion:
    case Context::RecordingArea:
        return selectCurrentScreenShortcuts().contains(chord);
    default:
        return false;
    }
}

bool isExclusiveCanvasShortcut(ResolvedShortcut shortcut) {
    const auto [key, modifiers] = shortcut;
    if (key == position<Qt::Key_F4>())
        return modifiers != Qt::NoModifier && modifiers != Qt::AltModifier;
    if (key == position<Qt::Key_Z>())
        return modifiers.testFlag(Qt::ControlModifier) && modifiers != Qt::ControlModifier;
    return key == position<Qt::Key_C>() && modifiers == (Qt::ControlModifier | Qt::ShiftModifier);
}

// Modified canvas commands are exclusive inside the editors. Recording
// controls can preempt the canvas while active, and an ordinary pin command
// can still use the same chord outside annotation.
bool exclusivePair(const LocalShortcut& a, const LocalShortcut& b) {
    const auto yields = [](const LocalShortcut& command, const LocalShortcut& other) {
        return other.targetsWindow(ShortcutTarget::Canvas) &&
               (command.targetsWindow(ShortcutTarget::Recording) ||
                (command.role == ShortcutRole::Window &&
                 command.targetsWindow(ShortcutTarget::PinnedWindow)));
    };
    return !yields(a, b) && !yields(b, a);
}
} // namespace

const ResolvedShortcutList& selectCurrentScreenShortcuts() {
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        static const auto bindings = standardShortcuts(QKeySequence::SelectAll);
        return bindings;
    }
    // Configuration migration may run without a platform theme.
    static const ResolvedShortcutList headless{resolveShortcut(Qt::CTRL | Qt::Key_A)};
    return headless;
}

bool alwaysReserved(const LocalShortcut& action, ResolvedShortcut chord) {
    if (!selectCurrentScreenShortcuts().contains(chord))
        return false;
    return std::ranges::none_of(localShortcutContexts(), [&](LocalShortcutContext context) {
        return action.priority(context) && !reservedForScreenSelection(context, chord);
    });
}

bool reservesPaste(const LocalShortcut& action) {
    // Pasting into an image editor or a non-live pin replaces its content.
    using Target = ShortcutTarget;
    return action.targets.testAnyFlags(Target::ImageEditor | Target::PinnedWindow |
                                       Target::PinnedPlayback | Target::PinnedEditor |
                                       Target::Canvas);
}

const ResolvedShortcutList& pasteShortcuts() {
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        static const auto bindings = standardShortcuts(QKeySequence::Paste);
        return bindings;
    }
    // Schema tools and migration tests may run without a platform theme.
    static const ResolvedShortcutList headless{
        resolveShortcut(Qt::CTRL | Qt::Key_V),
#ifdef Q_OS_MACOS
        resolveShortcut(Qt::META | Qt::Key_Y),
#else
        resolveShortcut(Qt::SHIFT | Qt::Key_Insert),
#endif
    };
    return headless;
}

bool isReservedPaste(QStringView key, const ShortcutBinding& binding) {
    const auto* action = localShortcut(key);
    if (!action || !reservesPaste(*action))
        return false;
    const auto chord = resolveShortcut(binding);
    return chord.valid() ? pasteShortcuts().contains(chord)
                         : binding.portableText == u"Paste" && binding.physicalKeys.isEmpty();
}

bool canvasShortcutAllowed(QStringView key, ResolvedShortcut shortcut) {
    const auto [positionKey, modifiers] = shortcut;
    if (positionKey == position<Qt::Key_Escape>())
        return key == u"screenshot_shortcuts/cancel_screenshot";
    if (positionKey == position<Qt::Key_Backspace>() || positionKey == position<Qt::Key_Delete>())
        return false;
    if (positionKey == position<Qt::Key_F4>())
        return isExclusiveCanvasShortcut(shortcut);
    if (modifiers == Qt::NoModifier &&
        (positionKey == position<Qt::Key_Comma>() || positionKey == position<Qt::Key_Period>()))
        return key == u"screenshot_shortcuts/previous_screenshot_history" ||
               key == u"screenshot_shortcuts/next_screenshot_history";
    if (modifiers == Qt::ControlModifier) {
        if (positionKey == position<Qt::Key_C>())
            return key == u"screenshot_shortcuts/copy_to_clipboard";
        if (positionKey == position<Qt::Key_Z>())
            return key == u"screenshot_shortcuts/undo";
    }
    return key != u"screenshot_shortcuts/text_recognition_copy" ||
           !selectCurrentScreenShortcuts().contains(shortcut);
}

LocalShortcutDecision resolveLocalShortcut(LocalShortcutContext context, ResolvedShortcut chord,
                                           std::span<const LocalShortcutMatch> matches) {
    if (reservedForScreenSelection(context, chord))
        return {};
    LocalShortcutDecision result;
    std::pair<bool, int> best{};
    for (const auto& [action, exact] : matches) {
        const int priority = action->priority(context);
        if (!priority)
            continue;
        const auto rank = std::pair{exact, priority};
        if (rank > best) {
            best = rank;
            result = {action, nullptr};
        } else if (rank == best && result.first != action) {
            result.tied = action;
        }
    }
    return result;
}

LocalShortcutResolution resolveLocalShortcutOwners(ResolvedShortcut chord,
                                                   LocalShortcutActions actions) {
    // Keep reports stable across registration order, locale and hash seeds.
    std::ranges::sort(actions, {}, &LocalShortcut::configurationKey);
    actions.erase(std::unique(actions.begin(), actions.end()), actions.end());
    QVarLengthArray<LocalShortcutMatch, 4> matches;
    for (const auto* action : std::as_const(actions))
        matches.append({action});

    LocalShortcutResolution result;
    result.ineffective = std::move(actions);
    const bool exclusive = isExclusiveCanvasShortcut(chord);
    using Reason = LocalShortcutConflict::Reason;
    for (const auto context : localShortcutContexts()) {
        const auto decision = resolveLocalShortcut(context, chord, matches);
        if (!decision.first)
            continue;
        if (const auto* owner = decision.owner()) {
            result.winners.insert(context, owner);
            result.ineffective.removeAll(owner);
        }
        if (result.conflict)
            continue;
        if (decision.tied) {
            result.conflict = LocalShortcutConflict{decision.first, decision.tied, Reason::Tie};
        } else if (exclusive) {
            for (const auto& match : matches) {
                if (match.action != decision.first && match.action->priority(context) &&
                    exclusivePair(*decision.first, *match.action)) {
                    result.conflict =
                        LocalShortcutConflict{decision.first, match.action, Reason::Exclusive};
                    break;
                }
            }
        }
    }
    return result;
}

std::optional<LocalShortcutActions> shortcutReleasesFor(ResolvedShortcut chord,
                                                        LocalShortcutActions owners,
                                                        const LocalShortcut& target) {
    owners.removeAll(&target);
    const auto proposed = resolveLocalShortcutOwners(chord, owners + LocalShortcutActions{&target});
    if (proposed.valid())
        return LocalShortcutActions{};

    // Only plan transfers from a valid snapshot. Each incumbent must win a
    // distinct context, so the search is confined to a single small chord.
    if (!resolveLocalShortcutOwners(chord, owners).valid())
        return std::nullopt;
    // Given equally small transfers, prefer releasing a command the target
    // would disable over changing an unrelated winner in another window.
    std::ranges::sort(owners, {}, [&](const auto* owner) {
        return std::pair{!proposed.ineffective.contains(owner), owner->configurationKey};
    });
    // A release can expose a previously masked tie. Check complete proposals
    // in order of increasing releases, breaking equal choices by stable key.
    for (qsizetype count = 1; count <= owners.size(); ++count) {
        QList<bool> release(owners.size(), false);
        std::fill_n(release.begin(), count, true);
        do {
            LocalShortcutActions retained{&target};
            LocalShortcutActions removed;
            for (qsizetype i = 0; i < owners.size(); ++i)
                (release.at(i) ? removed : retained).append(owners.at(i));
            if (resolveLocalShortcutOwners(chord, std::move(retained)).valid())
                return removed;
        } while (std::prev_permutation(release.begin(), release.end()));
    }
    return std::nullopt;
}

namespace {
// Protect one context where the action wins. Choose the one that needs the
// fewest edits on the opposite side of the transfer to remain reachable.
LocalShortcutActions fewestBlockingEdits(const LocalShortcut* action,
                                         const LocalShortcutResolution& endpoint,
                                         const LocalShortcutActions& competitors) {
    std::optional<LocalShortcutActions> best;
    for (auto it = endpoint.winners.cbegin(); it != endpoint.winners.cend(); ++it) {
        if (*it != action)
            continue;
        const int priority = action->priority(it.key());
        LocalShortcutActions blockers;
        for (const auto* other : competitors)
            if (other->priority(it.key()) >= priority)
                blockers.append(other);
        if (blockers.isEmpty())
            return {};
        if (!best || blockers.size() < best->size())
            best = std::move(blockers);
    }
    return best.value_or(LocalShortcutActions{});
}
} // namespace

QList<LocalShortcutActions> LocalShortcutTransfer::dependencies(ResolvedShortcut chord) const {
    if (released.size() + acquired.size() < 2)
        return {};
    const auto changed = released + acquired;
    const auto before = resolveLocalShortcutOwners(chord, retained + released);
    // No edit on an invalid chord can safely precede the repair itself.
    if (!before.valid())
        return {changed};
    const auto after = resolveLocalShortcutOwners(chord, retained + acquired);
    const auto all = retained + changed;
    QList<LocalShortcutActions> groups;
    const auto requireTogether = [&](LocalShortcutActions actions) {
        actions.removeIf([&](const auto* action) { return !changed.contains(action); });
        if (actions.size() > 1 && !groups.contains(actions))
            groups.append(std::move(actions));
    };

    // A partial transfer can expose a tie or an exclusive pair. A retained
    // higher-priority command masks the pair in every possible order.
    const bool exclusive = isExclusiveCanvasShortcut(chord);
    for (const auto context : localShortcutContexts()) {
        if (reservedForScreenSelection(context, chord))
            continue;
        int retainedPriority = 0;
        for (const auto* action : retained)
            retainedPriority = std::max(retainedPriority, action->priority(context));
        for (qsizetype i = 0; i < all.size(); ++i) {
            const auto* first = all.at(i);
            const int left = first->priority(context);
            if (!left)
                continue;
            for (qsizetype j = i + 1; j < all.size(); ++j) {
                const auto* second = all.at(j);
                const int right = second->priority(context);
                if (!right || std::max(left, right) < retainedPriority)
                    continue;
                if (left != right && !(exclusive && exclusivePair(*first, *second)))
                    continue;
                LocalShortcutActions group{first, second};
                // If both commands coexist at an endpoint, include the winner
                // that makes their coexistence safe at that endpoint.
                if (!acquired.contains(first) && !acquired.contains(second))
                    group.append(before.winners.value(context));
                if (!released.contains(first) && !released.contains(second))
                    group.append(after.winners.value(context));
                requireTogether(std::move(group));
            }
        }
    }

    // A command that still wins against all competitors needs no dependencies.
    const auto combined = resolveLocalShortcutOwners(chord, all);
    for (const auto* action : combined.ineffective)
        requireTogether(LocalShortcutActions{action} +
                        fewestBlockingEdits(action, before, acquired) +
                        fewestBlockingEdits(action, after, released));
    return groups;
}

LocalShortcutIndex::LocalShortcutIndex(Assignments assignments)
    : m_assignments(std::move(assignments)) {
    for (auto it = m_assignments.cbegin(); it != m_assignments.cend(); ++it) {
        for (const auto& chord : resolveShortcuts(it.value()))
            m_matches[chord].append(LocalShortcutMatch{it.key()});
    }
}

ShortcutBindingList LocalShortcutIndex::bindings(const LocalShortcut& action) const {
    return m_assignments.value(&action);
}

LocalShortcutActions LocalShortcutIndex::actionsForChord(ResolvedShortcut chord) const {
    LocalShortcutActions actions;
    for (const auto& match : m_matches.value(chord))
        actions.append(match.action);
    return actions;
}

void LocalShortcutIndex::addImplicitEnter(ShortcutBindingMap& result) const {
    // This fallback belongs to screenshots only. Even an unavailable command
    // reserves Enter, so consult the entire host before filtering by mode.
    const auto enter = resolveShortcut(QKeyCombination(Qt::Key_Return));
    for (const auto& match : m_matches.value(enter)) {
        if (match.action->targets.testAnyFlags(ShortcutTarget::Screenshot | ShortcutTarget::Canvas))
            return;
    }
    const auto copy = result.find(QStringLiteral("copy_to_clipboard"));
    if (copy != result.end())
        copy->append(ShortcutBinding{QStringLiteral("Enter")});
}

ShortcutBindingMap LocalShortcutIndex::screenshotBindings() const {
    ShortcutBindingMap result;
    for (const auto& action : screenshotShortcuts()) {
        const auto it = m_assignments.constFind(&action);
        if (it != m_assignments.cend())
            result.insert(action.id.toString(), it.value());
    }
    addImplicitEnter(result);
    return result;
}

ShortcutBindingMap LocalShortcutIndex::visible(LocalShortcutContext context) const {
    ShortcutBindingMap result;
    for (auto it = m_assignments.cbegin(); it != m_assignments.cend(); ++it) {
        if (it.key()->priority(context))
            result.insert(it.key()->id.toString(), it.value());
    }
    for (auto it = m_matches.cbegin(); it != m_matches.cend(); ++it) {
        if (it->size() < 2 && !reservedForScreenSelection(context, it.key()))
            continue;
        const auto* owner = resolveLocalShortcut(context, it.key(), it.value()).owner();
        for (const auto& match : it.value()) {
            if (match.action != owner && match.action->priority(context)) {
                result[match.action->id.toString()].removeIf(
                    [&](const auto& alias) { return resolveShortcut(alias) == it.key(); });
            }
        }
    }
    if (isScreenshotContext(context))
        addImplicitEnter(result);
    return result;
}

} // namespace snow_shot::shortcuts
