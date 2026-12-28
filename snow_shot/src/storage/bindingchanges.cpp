// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/bindingchanges.h"

#include "snow_shot/mouseoperations.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/storage/configurationschema.h"

#include <QSet>
#include <utility>

namespace snow_shot::storage::bindingChanges {
bool isBinding(const QString& key) {
    if (key.startsWith(u"global_mouse/") || mouse::isKey(key))
        return true;
    const auto* schema = ConfigurationSchema::entry(key);
    return schema && schema->valueKind == ConfigurationValueKind::ShortcutList;
}

namespace {
struct BindingChange {
    QJsonValue beforeMouse;
    QJsonValue afterMouse;
    shortcuts::ShortcutBindingList before;
    shortcuts::ShortcutBindingList after;
};

bool bindingsDependOnEachOther(const QString& first, const BindingChange& a, const QString& second,
                               const BindingChange& b) {
    if (!shortcuts::localShortcutKeysMayConflict(first, second))
        return false;
    if (mouse::isKey(first)) {
        const auto overlaps = [](const QJsonValue& a, const QJsonValue& b) {
            return mouse::conflict(mouse::decode(a).value_or(mouse::Binding{}),
                                   mouse::decode(b).value_or(mouse::Binding{}));
        };
        return overlaps(a.afterMouse, b.beforeMouse) || overlaps(b.afterMouse, a.beforeMouse);
    }
    if (first.startsWith(u"global_mouse/"))
        return (a.afterMouse == b.beforeMouse && !a.afterMouse.toObject().isEmpty()) ||
               (b.afterMouse == a.beforeMouse && !b.afterMouse.toObject().isEmpty());
    const auto policy = first.startsWith(u"global_shortcuts/")
                            ? shortcuts::ShortcutPolicy::Native
                            : shortcuts::ShortcutPolicy::Application;
    const auto overlaps = [policy](const auto& after, const auto& before) {
        for (const auto& newBinding : after) {
            for (const auto& oldBinding : before) {
                if (shortcuts::bindingsConflict(newBinding, oldBinding, policy))
                    return true;
            }
        }
        return false;
    };
    return overlaps(a.after, b.before) || overlaps(b.after, a.before);
}

} // namespace

QList<QStringList> groups(const Values& changes, const Values& before) {
    QMap<QString, BindingChange> bindings;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        if (!isBinding(it.key()))
            continue;
        BindingChange entry;
        const auto previous = before.value(it.key());
        if (it.key().startsWith(u"global_mouse/") || mouse::isKey(it.key())) {
            entry.beforeMouse = previous;
            entry.afterMouse = it.value();
        } else {
            entry.before = ConfigurationSchema::shortcutBindings(it.key(), previous);
            entry.after = ConfigurationSchema::shortcutBindings(it.key(), it.value());
        }
        bindings.insert(it.key(), std::move(entry));
    }
    QList<QStringList> result;
    QSet<QString> assigned;
    const auto keys = changes.keys();
    for (const auto& key : keys) {
        if (assigned.contains(key))
            continue;
        assigned.insert(key);
        QStringList group{key};
        for (qsizetype i = 0; i < group.size(); ++i) {
            const auto current = group.at(i);
            const auto binding = bindings.constFind(current);
            if (binding == bindings.cend())
                continue;
            for (auto other = bindings.cbegin(); other != bindings.cend(); ++other) {
                if (assigned.contains(other.key()))
                    continue;
                if (bindingsDependOnEachOther(current, *binding, other.key(), *other)) {
                    group.append(other.key());
                    assigned.insert(other.key());
                }
            }
        }
        result.append(group);
    }
    return result;
}

Values selectValid(const Values& current, const Values& candidates,
                   bool (*validate)(const Values&, const Values&)) {
    Values result;
    auto effective = current;
    for (const auto& group : groups(candidates, current)) {
        Values changes;
        for (const auto& key : group)
            changes.insert(key, candidates.value(key));
        if (isBinding(group.first()) && !validate(effective, changes))
            continue;
        effective.insert(changes);
        result.insert(changes);
    }
    return result;
}
} // namespace snow_shot::storage::bindingChanges
