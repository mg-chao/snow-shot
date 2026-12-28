// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonValue>
#include <QMap>
#include <QStringList>

namespace snow_shot::storage::bindingChanges {
using Values = QMap<QString, QJsonValue>;

[[nodiscard]] bool isBinding(const QString& key);
// Changes consuming a binding another action releases must move together.
// Unrelated settings remain independent, including non-binding keys in a sync batch.
[[nodiscard]] QList<QStringList> groups(const Values& changes, const Values& before);
[[nodiscard]] Values selectValid(const Values& current, const Values& candidates,
                                 bool (*validate)(const Values&, const Values&));
} // namespace snow_shot::storage::bindingChanges
