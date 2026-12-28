// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/shortcutmigration.h"

#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QJsonArray>
#include <utility>

namespace snow_shot::storage::shortcutMigration {
namespace {
const auto pinPrefix = QStringLiteral("pin_to_screen_shortcuts/");
const auto screenshotPrefix = QStringLiteral("screenshot_shortcuts/");

bool intact(const ConfigurationNormalization& normalized, const QJsonValue& original) {
    return normalized.valid && normalized.value.toArray().size() == original.toArray().size();
}

Values compatiblePromotions(const Values& current, Values candidates) {
    if (localShortcutChangesValid(current, candidates))
        return candidates;

    // Release all proposed defaults together so a swap still works when one side
    // also has a conflicting alternative. Keep the original order and key positions.
    while (!candidates.isEmpty()) {
        auto available = current;
        for (const auto& key : candidates.keys())
            available.remove(key);

        Values accepted;
        for (const auto& [key, value] : std::as_const(candidates).asKeyValueRange()) {
            QJsonArray bindings;
            for (const auto& binding : value.toArray()) {
                bindings.append(binding);
                if (!localShortcutChangesValid(available, {{key, bindings}}))
                    bindings.removeLast();
            }
            if (bindings.isEmpty() || bindings == current.value(key))
                continue;
            available.insert(key, bindings);
            accepted.insert(key, bindings);
        }
        if (accepted.size() == candidates.size())
            return accepted;
        // A rejected action retains its default, which can block another proposal.
        // Each retry restores at least one action, bounding the number of passes.
        candidates = std::move(accepted);
    }
    return {};
}
} // namespace

bool retiredPinKey(QStringView key) {
    return key.startsWith(pinPrefix) &&
           std::ranges::find(retiredPinIds, key.sliced(pinPrefix.size())) !=
               std::end(retiredPinIds);
}

const QMap<QString, QString>& retiredPinSources() {
    static const auto sources = [] {
        QMap<QString, QString> result;
        for (const auto id : retiredPinIds)
            result.insert(screenshotPrefix + id, pinPrefix + id);
        return result;
    }();
    return sources;
}

QJsonValue removeBuiltIns(const QString& key, const QJsonValue& value) {
    const bool screenshot = key.startsWith(screenshotPrefix);
    if ((!screenshot && !key.startsWith(pinPrefix)) || !value.isArray())
        return value;
    // Keep the original objects, including physical positions. Corrupt or unsupported
    // entries still go through the caller's usual validation and recovery policy.
    auto array = value.toArray();
    for (auto i = array.size(); i > 0; --i) {
        const auto binding =
            shortcuts::shortcutBindingFromJson(array.at(i - 1), screenshot, nullptr, nullptr, false,
                                               shortcuts::ShortcutPolicy::Application);
        if (binding.portableText.isEmpty())
            continue;
        if (screenshot ? ScreenshotShortcutSettings::isBuiltInShortcut(
                             QStringView(key).sliced(screenshotPrefix.size()), binding)
                       : PinToScreenShortcutSettings::isReservedShortcut(binding))
            array.removeAt(i - 1);
    }
    return array;
}

bool canInheritPinShortcut(const QString& key, const QJsonValue& stored) {
    // v13 materialized every default, including unassigned actions. Clearing an
    // assigned default is still a screenshot customization.
    if (stored.isUndefined())
        return true;
    const auto cleaned = removeBuiltIns(key, stored);
    const auto configured = ConfigurationSchema::normalize(key, cleaned);
    return intact(configured, cleaned) &&
           configured.value == ConfigurationSchema::defaultValue(key);
}

Values pinPromotions(const Values& values) {
    Values candidates;
    for (const auto& [key, old] : retiredPinSources().asKeyValueRange()) {
        // A key allowed on v13 pins (notably Enter) can be built in on screenshots.
        const auto legacy = removeBuiltIns(key, values.value(old));
        if (!legacy.isArray() || legacy.toArray().isEmpty() ||
            !canInheritPinShortcut(key, values.value(key, QJsonValue::Undefined)))
            continue;
        const auto proposed = ConfigurationSchema::normalize(key, legacy);
        if (intact(proposed, legacy) && proposed.value != ConfigurationSchema::defaultValue(key))
            candidates.insert(key, proposed.value);
    }
    if (candidates.isEmpty())
        return {};

    Values effective;
    for (const auto& entry : ConfigurationSchema::entries()) {
        if (!entry.key.startsWith(screenshotPrefix) && !entry.key.startsWith(pinPrefix))
            continue;
        const auto stored = ConfigurationSchema::normalize(entry.key, values.value(entry.key));
        effective.insert(entry.key, stored.valid ? stored.value : entry.defaultValue);
    }
    return compatiblePromotions(effective, std::move(candidates));
}

Values pinRepairs(const Values& values) {
    using namespace shortcuts;
    struct Assignment {
        ResolvedShortcut shortcut;
        PinModes modes;
    };
    QList<Assignment> assigned;
    for (const auto& action : sharedShortcuts) {
        if (!action.pinModes)
            continue;
        const auto key = screenshotPrefix + action.id;
        const auto bindings = ConfigurationSchema::shortcutBindings(key, values.value(key));
        for (const auto& shortcut : resolveShortcuts(bindings))
            assigned.append({shortcut, action.pinModes});
    }
    Values repairs;
    if (assigned.isEmpty())
        return repairs;
    for (auto it = values.lowerBound(pinPrefix);
         it != values.cend() && it.key().startsWith(pinPrefix); ++it) {
        auto bindings = ConfigurationSchema::shortcutBindings(it.key(), it.value());
        if (bindings.isEmpty())
            continue;
        const auto modes = pinnedShortcutModes(QStringView(it.key()).sliced(pinPrefix.size()));
        if (bindings.removeIf([&](const auto& binding) {
                const auto shortcut = resolveShortcut(binding);
                return shortcut.valid() && std::ranges::any_of(assigned, [&](const auto& other) {
                           return other.shortcut == shortcut && other.modes.testAnyFlags(modes);
                       });
            }))
            repairs.insert(it.key(), shortcutBindingsToJson(bindings));
    }
    return repairs;
}

Values migrate(Values& values, QSet<QString>* explicitlyMigrated) {
    // Only intact lists are safe to journal as an explicit import. File recovery can
    // additionally salvage individual entries from malformed or foreign lists.
    const auto record = [&](const QString& key, const QJsonValue& supplied) {
        if (explicitlyMigrated && intact(ConfigurationSchema::normalize(key, supplied), supplied))
            explicitlyMigrated->insert(key);
    };
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!it.key().startsWith(screenshotPrefix) && !it.key().startsWith(pinPrefix))
            continue;
        const auto cleaned = removeBuiltIns(it.key(), it.value());
        if (it.value() != cleaned) {
            it.value() = cleaned;
            record(it.key(), cleaned);
        }
    }
    const auto promotions = pinPromotions(values);
    for (const auto& old : retiredPinSources())
        values.remove(old);
    for (auto it = promotions.cbegin(); it != promotions.cend(); ++it) {
        values.insert(it.key(), it.value());
        record(it.key(), it.value());
    }
    const auto repairs = pinRepairs(values);
    for (auto it = repairs.cbegin(); it != repairs.cend(); ++it) {
        record(it.key(), values.value(it.key()));
        values.insert(it.key(), it.value());
    }
    return promotions;
}
} // namespace snow_shot::storage::shortcutMigration
