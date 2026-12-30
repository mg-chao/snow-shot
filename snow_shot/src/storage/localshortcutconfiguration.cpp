// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/localshortcutconfiguration.h"

#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/storage/configurationschema.h"

#include <QJsonArray>
#include <algorithm>
#include <utility>

namespace snow_shot::storage {
namespace {
using Failure = LocalShortcutValidation::Failure;
using Values = QMap<QString, QJsonValue>;
using Action = shortcuts::LocalShortcut;
using Actions = shortcuts::LocalShortcutActions;
using Owners = QHash<shortcuts::ResolvedShortcut, Actions>;
using Bindings = shortcuts::ShortcutBindingList;
using Removed = QHash<QString, QSet<shortcuts::ResolvedShortcut>>;
using Transfers = QHash<shortcuts::ResolvedShortcut, shortcuts::LocalShortcutTransfer>;

shortcuts::ResolvedShortcutList chordsFor(const QString& key, const QJsonValue& aliases) {
    return shortcuts::resolveShortcuts(ConfigurationSchema::shortcutBindings(key, aliases));
}

Transfers shortcutTransfers(const Values& current, const Values& changes) {
    Transfers transfers;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        const auto* action = shortcuts::localShortcut(it.key());
        if (!action || action->targetsWindow(shortcuts::ShortcutTarget::WindowsContextMenu))
            continue;
        const auto before = chordsFor(it.key(), current.value(it.key()));
        const auto after = chordsFor(it.key(), it.value());
        // A release can expose a tie just as an acquisition can create one.
        for (const auto& chord : before)
            if (!after.contains(chord))
                transfers[chord].released.append(action);
        for (const auto& chord : after)
            if (!before.contains(chord))
                transfers[chord].acquired.append(action);
    }
    if (transfers.isEmpty())
        return {};
    // An unchanged owner can mask a tie or lose its last winning context.
    // Include it even when its command is absent from the edit batch.
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        const auto* action = shortcuts::localShortcut(it.key());
        if (!action || action->targetsWindow(shortcuts::ShortcutTarget::WindowsContextMenu))
            continue;
        for (const auto& chord : chordsFor(it.key(), it.value())) {
            auto transfer = transfers.find(chord);
            if (transfer != transfers.end() && !transfer->released.contains(action))
                transfer->retained.append(action);
        }
    }
    return transfers;
}

struct MissingBindings {
    const Action* action;
    Bindings retained;
    Bindings defaults;
    qsizetype missing;
};

enum class DefaultPolicy { Cloud, Snapshot };

struct RecoveryContext {
    DefaultPolicy policy;
    Transfers transfers;
    QSet<shortcuts::ResolvedShortcut> deferred;

    [[nodiscard]] bool canResolve(shortcuts::ResolvedShortcut chord) const {
        return chord.valid() && !deferred.contains(chord);
    }
};

LocalShortcutValidation validateBinding(const shortcuts::LocalShortcut& action,
                                        const shortcuts::ShortcutBinding& binding,
                                        shortcuts::ResolvedShortcut chord) {
    using Target = shortcuts::ShortcutTarget;
    if (!chord.valid()) {
        // A foreign position may be unavailable on this keyboard.
        if (binding.physicalKeys.isEmpty() && !action.targetsWindow(Target::WindowsContextMenu))
            return {Failure::Invalid, {}};
        return {};
    }
    const bool canvas = action.targets.testAnyFlags(Target::Screenshot | Target::Canvas);
    if (shortcuts::alwaysReserved(action, chord) ||
        (canvas && !shortcuts::canvasShortcutAllowed(action.configurationKey, chord)))
        return {Failure::Invalid, {}};
    if (shortcuts::reservesPaste(action) && shortcuts::pasteShortcuts().contains(chord))
        return {canvas ? Failure::Invalid : Failure::AlreadyInUse, {}};
    return {};
}

// Omitting a factory command can expose a tie between two saved commands
// that each win in a different window. Reserve the missing owner before
// discarding either alias. Cloud repairs include all compatible alternatives.
// A snapshot fills the remaining defaults after reconciling explicit owners.
Values reserveRequiredDefaults(Owners& owners, const QSet<QString>& available,
                               const RecoveryContext& context) {
    Values required;
    if (available.isEmpty())
        return required;
    QSet<shortcuts::ResolvedShortcut> tied;
    for (auto it = owners.cbegin(); it != owners.cend(); ++it) {
        if (it->size() > 1 && shortcuts::resolveLocalShortcutOwners(it.key(), *it).conflict)
            tied.insert(it.key());
    }
    if (tied.isEmpty())
        return required;

    for (const auto& entry : ConfigurationSchema::entries()) {
        const auto& key = entry.key;
        if (!available.contains(key))
            continue;
        const auto* action = shortcuts::localShortcut(key);
        if (!action || action->targetsWindow(shortcuts::ShortcutTarget::WindowsContextMenu))
            continue;
        Bindings compatible;
        bool resolvesTie = false;
        for (const auto& binding : ConfigurationSchema::shortcutBindings(key, entry.defaultValue)) {
            const auto chord = shortcuts::resolveShortcut(binding);
            if (!context.canResolve(chord))
                continue;
            const bool needed = tied.contains(chord);
            if (!needed && context.policy == DefaultPolicy::Snapshot)
                continue;
            auto candidates = owners.value(chord);
            if (!candidates.isEmpty()) {
                candidates.append(action);
                if (!shortcuts::resolveLocalShortcutOwners(chord, std::move(candidates)).valid())
                    continue;
            }
            compatible.append(binding);
            resolvesTie |= needed;
        }
        // A free alternative alone is no reason to create a server record.
        if (!resolvesTie)
            continue;
        if (context.policy == DefaultPolicy::Cloud)
            required.insert(key, shortcuts::shortcutBindingsToJson(compatible));
        for (const auto& chord : shortcuts::resolveShortcuts(compatible)) {
            owners[chord].append(action);
            tied.remove(chord);
        }
        if (tied.isEmpty())
            break;
    }
    return required;
}

bool pinOnly(const Action* action) {
    return action->isPinWindowCommand() &&
           !action->targetsWindow(shortcuts::ShortcutTarget::Screenshot);
}

// A transfer may retire a legacy pin command only if a shared command
// independently displaces that specific alias.
bool displacedPin(const Action* action, shortcuts::ResolvedShortcut chord, const Actions& owners) {
    return pinOnly(action) && std::ranges::any_of(owners, [&](const Action* owner) {
               return owner->displacesPinShortcut() &&
                      shortcuts::resolveLocalShortcutOwners(chord, {owner, action})
                          .ineffective.contains(action);
           });
}

// Repair policy is separate from dispatch. Respect the higher-ranked command
// for exclusive collisions and use stable configuration keys only for ties.
const Action* repairLoser(const shortcuts::LocalShortcutConflict& conflict) {
    if (conflict.reason == shortcuts::LocalShortcutConflict::Reason::Exclusive)
        return conflict.second;
    return conflict.first->configurationKey < conflict.second->configurationKey ? conflict.second
                                                                                : conflict.first;
}

// Removing a conflicting alias can expose another tie. Resolve all ties
// before checking whether each surviving command is reachable.
Actions conflictingAliases(shortcuts::ResolvedShortcut chord, Actions actions) {
    Actions removed;
    while (actions.size() > 1) {
        const auto result = shortcuts::resolveLocalShortcutOwners(chord, actions);
        if (!result.conflict) {
            removed.append(result.ineffective);
            break;
        }
        const auto* loser = repairLoser(*result.conflict);
        actions.removeAll(loser);
        removed.append(loser);
    }
    return removed;
}

void reconcileOwners(Owners& owners, Removed& removed, const Transfers& transfers) {
    for (auto it = owners.begin(); it != owners.end(); ++it) {
        const auto chord = it.key();
        auto& actions = it.value();
        auto losers = conflictingAliases(chord, actions);
        if (losers.isEmpty())
            continue;

        const auto transfer = transfers.constFind(chord);
        if (transfer != transfers.cend()) {
            // A transfer can expose a new conflict or fix a legacy one. Only repair
            // aliases that lose in both snapshots, plus obsolete pin assignments.
            // New conflicts go through the server's atomic binding rejection.
            const auto legacy = conflictingAliases(chord, transfer->retained + transfer->released);
            losers.removeIf([&](const Action* action) {
                return !legacy.contains(action) && !displacedPin(action, chord, actions);
            });
        }
        for (const auto* action : std::as_const(losers)) {
            actions.removeAll(action);
            removed[action->key()].insert(chord);
        }
    }
}

bool restoreDefault(const Action* action, shortcuts::ResolvedShortcut chord, Actions& owners,
                    Removed& removed) {
    if (owners.contains(action))
        return false;
    if (owners.isEmpty()) {
        owners.append(action);
        return true;
    }
    auto proposed = owners;
    proposed.append(action);
    const auto result = shortcuts::resolveLocalShortcutOwners(chord, proposed);
    if (result.conflict)
        return false;
    // A shared default may displace an obsolete pin-only alternative.
    // Every other saved command must retain a context where it wins.
    if (!result.ineffective.isEmpty()) {
        if (!action->displacesPinShortcut() || !std::ranges::all_of(result.ineffective, pinOnly))
            return false;
        for (const auto* other : result.ineffective) {
            proposed.removeAll(other);
            removed[other->key()].insert(chord);
        }
    }
    owners = std::move(proposed);
    return true;
}

Values recover(const Values& values, QSet<QString> defaultedKeys, const RecoveryContext& context) {
    const bool snapshot = context.policy == DefaultPolicy::Snapshot;
    Owners owners;
    Removed removed;
    QList<MissingBindings> missing;
    for (const auto& entry : ConfigurationSchema::entries()) {
        const auto& key = entry.key;
        const auto* action = shortcuts::localShortcut(key);
        if (!action)
            continue;
        const bool application =
            !action->targetsWindow(shortcuts::ShortcutTarget::WindowsContextMenu);
        const auto supplied = values.constFind(key);
        if (application && supplied == values.cend() && snapshot)
            defaultedKeys.insert(key);
        if (application && defaultedKeys.contains(key)) {
            // A missing shared command participates in pin migration only after
            // saved commands have had the first choice of every chord.
            if (snapshot || action->displacesPinShortcut()) {
                auto bindings = ConfigurationSchema::shortcutBindings(
                    key, supplied == values.cend() ? entry.defaultValue : supplied.value());
                const auto count = bindings.size();
                if (count)
                    missing.append({action, {}, std::move(bindings), count});
            }
            continue;
        }
        if (supplied == values.cend())
            continue;
        auto bindings = ConfigurationSchema::shortcutBindings(key, supplied.value());
        if (snapshot && application) {
            // Unknown foreign positions remain portable. Only legacy names
            // without a physical position can be replaced on this device.
            const auto count = bindings.removeIf(shortcuts::isUnmappedPortableShortcut);
            if (count)
                missing.append({action, bindings,
                                ConfigurationSchema::shortcutBindings(key, entry.defaultValue),
                                count});
        }
        // Only legal assignments can compete for a chord. In particular,
        // a reserved canvas key must never evict its owner during tie-breaking.
        for (const auto& binding : std::as_const(bindings)) {
            const auto chord = shortcuts::resolveShortcut(binding);
            if (!context.canResolve(chord))
                continue;
            if (validateBinding(*action, binding, chord).valid())
                owners[chord].append(action);
            else
                removed[key].insert(chord);
        }
    }

    auto patch = reserveRequiredDefaults(owners, defaultedKeys, context);
    reconcileOwners(owners, removed, context.transfers);
    for (auto& item : missing) {
        const auto key = item.action->key();
        // A required cloud command already has its complete, safe alias list.
        if (patch.contains(key))
            continue;
        for (const auto& binding : std::as_const(item.defaults)) {
            if (!item.missing)
                break;
            const auto chord = shortcuts::resolveShortcut(binding);
            if (!context.canResolve(chord))
                continue;
            const bool reserved =
                defaultedKeys.contains(key) && owners[chord].contains(item.action);
            if (!reserved && !restoreDefault(item.action, chord, owners[chord], removed))
                continue;
            item.retained.append(binding);
            --item.missing;
        }
        if (!values.contains(key))
            continue;
        const auto value = shortcuts::shortcutBindingsToJson(item.retained);
        if (value != values.value(key))
            patch.insert(key, value);
    }

    // Preserve the original JSON of every unaffected alternative.
    for (auto it = removed.cbegin(); it != removed.cend(); ++it) {
        const auto& key = it.key();
        if (!values.contains(key))
            continue;
        auto aliases = patch.value(key, values.value(key)).toArray();
        for (auto i = aliases.size(); i > 0; --i) {
            const auto binding =
                ConfigurationSchema::shortcutBindings(key, QJsonArray{aliases.at(i - 1)});
            if (!binding.isEmpty() && it->contains(shortcuts::resolveShortcut(binding.first())))
                aliases.removeAt(i - 1);
        }
        patch.insert(key, aliases);
    }
    return patch;
}

LocalShortcutValidation ownershipConflict(const Actions& actions) {
    QStringList keys;
    for (const auto* action : actions)
        keys.append(action->key());
    return {Failure::AlreadyInUse, keys};
}

} // namespace

QMap<QString, QSet<QString>> localShortcutDependencies(const Values& current,
                                                       const Values& changes) {
    if (changes.size() < 2)
        return {};
    const auto transfers = shortcutTransfers(current, changes);
    QMap<QString, QSet<QString>> dependencies;
    for (auto it = transfers.cbegin(); it != transfers.cend(); ++it) {
        for (const auto& group : it->dependencies(it.key())) {
            QSet<QString> members;
            for (const auto* action : group)
                members.insert(action->key());
            for (const auto& key : members)
                dependencies[key].unite(members);
        }
    }
    return dependencies;
}

QMap<QString, QJsonValue> cloudShortcutRepairs(const CloudShortcutAssignments& assignments) {
    auto values = assignments.confirmed;
    values.insert(assignments.pending);
    RecoveryContext context{
        DefaultPolicy::Cloud, shortcutTransfers(assignments.confirmed, assignments.pending), {}};
    // A partially understood list can both mask a tie and appear to displace
    // another command. Defer decisions on its chords until the whole list is
    // understood. Parse each alias separately in case the list exceeds our limit.
    for (auto it = assignments.unsupported.cbegin(); it != assignments.unsupported.cend(); ++it) {
        for (const auto alias : it->toArray()) {
            for (const auto& chord : chordsFor(it.key(), QJsonArray{alias}))
                context.deferred.insert(chord);
        }
    }
    return recover(values, assignments.availableDefaults, context);
}

QMap<QString, QJsonValue> snapshotShortcutRepairs(const QMap<QString, QJsonValue>& values,
                                                  const QSet<QString>& defaultedKeys) {
    return recover(values, defaultedKeys, {DefaultPolicy::Snapshot, {}, {}});
}

LocalShortcutValidation validateLocalShortcutCandidate(const shortcuts::LocalShortcutIndex& current,
                                                       const QString& key,
                                                       const shortcuts::ShortcutBinding& binding) {
    const auto* action = shortcuts::localShortcut(key);
    if (!action || !ConfigurationSchema::contains(key))
        return {Failure::Invalid, {}};
    const auto chord = shortcuts::resolveShortcut(binding);
    const auto validation = validateBinding(*action, binding, chord);
    if (!validation.valid() || !chord.valid())
        return validation;
    const auto releases =
        shortcuts::shortcutReleasesFor(chord, current.actionsForChord(chord), *action);
    if (!releases)
        return {Failure::AlreadyInUse, {}};
    return releases->isEmpty() ? LocalShortcutValidation{} : ownershipConflict(*releases);
}

LocalShortcutValidation validateLocalShortcutChanges(const shortcuts::LocalShortcutIndex& current,
                                                     const QMap<QString, QJsonValue>& changes) {
    // Resolve only affected chords. Removing a winner can uncover a tie
    // between two unchanged commands, even across settings categories.
    Owners additions;
    QSet<shortcuts::ResolvedShortcut> touched;
    QSet<const Action*> edited;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        const auto& key = it.key();
        const auto* action = shortcuts::localShortcut(key);
        if (!action || !ConfigurationSchema::contains(key) || !it->isArray())
            return {Failure::Invalid, {}};
        edited.insert(action);
        for (const auto& chord : shortcuts::resolveShortcuts(current.bindings(*action)))
            touched.insert(chord);

        const auto bindings = ConfigurationSchema::shortcutBindings(key, it.value());
        if (bindings.size() != it->toArray().size())
            return {Failure::Invalid, {}};
        for (const auto& binding : bindings) {
            const auto chord = shortcuts::resolveShortcut(binding);
            const auto validation = validateBinding(*action, binding, chord);
            if (!validation.valid())
                return validation;
            if (!chord.valid())
                continue;
            auto& actions = additions[chord];
            if (actions.contains(action))
                return {Failure::AlreadyInUse, {key}};
            actions.append(action);
            touched.insert(chord);
        }
    }

    for (const auto& chord : std::as_const(touched)) {
        auto actions = current.actionsForChord(chord);
        actions.removeIf([&](const auto* action) { return edited.contains(action); });
        actions.append(additions.value(chord));
        if (actions.size() > 1 && !shortcuts::resolveLocalShortcutOwners(chord, actions).valid())
            return ownershipConflict(actions);
    }
    return {};
}

LocalShortcutValidation validateLocalShortcutChanges(const QMap<QString, QJsonValue>& current,
                                                     const QMap<QString, QJsonValue>& changes) {
    shortcuts::LocalShortcutIndex::Assignments assignments;
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        if (const auto* action = shortcuts::localShortcut(it.key()))
            assignments.insert(action, ConfigurationSchema::shortcutBindings(it.key(), it.value()));
    }
    return validateLocalShortcutChanges(shortcuts::LocalShortcutIndex(std::move(assignments)),
                                        changes);
}

} // namespace snow_shot::storage
