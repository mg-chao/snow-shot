// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QString>

namespace snow_shot::storage::shortcutMigration {
using Values = QMap<QString, QJsonValue>;

// Frozen v13 keys. Adding a new shared action must never silently retire a setting.
inline constexpr QStringView retiredPinIds[] = {
    u"copy_to_clipboard",   u"save_as_file",     u"print",          u"upload_to_cloud",
    u"open_in_another_app", u"image_editing",    u"move_cursor_up", u"move_cursor_down",
    u"move_cursor_left",    u"move_cursor_right"};

[[nodiscard]] bool retiredPinKey(QStringView key);
// Maps each shared setting to the retired pin setting it can inherit.
[[nodiscard]] const QMap<QString, QString>& retiredPinSources();
[[nodiscard]] QJsonValue removeBuiltIns(const QString& key, const QJsonValue& value);
[[nodiscard]] bool canInheritPinShortcut(const QString& key, const QJsonValue& stored);
[[nodiscard]] Values pinRepairs(const Values& values);
[[nodiscard]] Values pinPromotions(const Values& values);
// Returns just the accepted promotions so a journal can transfer pending edits.
Values migrate(Values& values, QSet<QString>* explicitlyMigrated = nullptr);
} // namespace snow_shot::storage::shortcutMigration
