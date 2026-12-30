// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonValue>
#include <QMap>
#include <QSet>

namespace snow_shot::storage::shortcutMigration {
using Values = QMap<QString, QJsonValue>;
enum class Source { Current, BeforeSharedShortcuts };

bool retiredPinKey(QStringView key);
QJsonValue removeBuiltIns(const QString& key, const QJsonValue& value,
                          Source source = Source::Current);
void migrate(Values& values, int version, QSet<QString>* explicitlyMigrated);
} // namespace snow_shot::storage::shortcutMigration
