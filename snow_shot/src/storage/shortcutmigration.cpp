// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/shortcutmigration.h"

#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/storage/configurationschema.h"

#include <QJsonArray>
#include <algorithm>

namespace snow_shot::storage::shortcutMigration {
namespace {
const auto pinPrefix = QStringLiteral("pin_to_screen_shortcuts/");
} // namespace

bool retiredPinKey(QStringView key) {
    if (!key.startsWith(pinPrefix))
        return false;
    // This is the v13 schema, independent of which commands future windows support.
    constexpr QStringView retired[] = {
        u"copy_to_clipboard",   u"save_as_file",      u"print",          u"upload_to_cloud",
        u"open_in_another_app", u"image_editing",     u"move_cursor_up", u"move_cursor_down",
        u"move_cursor_left",    u"move_cursor_right",
    };
    return std::ranges::find(retired, key.sliced(pinPrefix.size())) != std::end(retired);
}

QJsonValue removeBuiltIns(const QString& key, const QJsonValue& value, Source source) {
    const auto* action = shortcuts::localShortcut(key);
    if (!action || !value.isArray() || !shortcuts::reservesPaste(*action))
        return value;
    // Before v14 the screenshot-only Enter default was stored alongside Ctrl+C.
    // Importing it as a shared shortcut would also claim Enter in pinned images.
    const bool legacyCopy =
        source == Source::BeforeSharedShortcuts && key == u"screenshot_shortcuts/copy_to_clipboard";
    // Keep physical positions and leave malformed entries to normal validation.
    auto array = value.toArray();
    for (auto i = array.size(); i > 0; --i) {
        const auto binding = shortcuts::shortcutBindingFromJson(
            array.at(i - 1), shortcuts::allowsModifierOnlyShift(key), nullptr, nullptr,
            shortcuts::allowsModifierOnlyAlt(key), shortcuts::ShortcutPolicy::Application);
        if (binding.portableText.isEmpty())
            continue;
        if (shortcuts::isReservedPaste(key, binding) ||
            (legacyCopy && shortcuts::resolveShortcut(binding) ==
                               shortcuts::resolveShortcut(QKeyCombination(Qt::Key_Return))))
            array.removeAt(i - 1);
    }
    return array;
}

void migrate(Values& values, int version, QSet<QString>* explicitlyMigrated) {
    // Never promote a pin override, even when the screenshot setting is missing or empty.
    values.removeIf([](const auto& entry) { return retiredPinKey(entry.key()); });
    const auto record = [&](const QString& key, const QJsonValue& supplied) {
        if (!explicitlyMigrated)
            return;
        const auto result = ConfigurationSchema::normalize(key, supplied);
        if (result.valid && result.value.toArray().size() == supplied.toArray().size())
            explicitlyMigrated->insert(key);
    };
    const auto source =
        version > 0 && version < 14 ? Source::BeforeSharedShortcuts : Source::Current;
    for (auto it = values.begin(); it != values.end(); ++it) {
        const auto cleaned = removeBuiltIns(it.key(), it.value(), source);
        if (it.value() != cleaned) {
            it.value() = cleaned;
            record(it.key(), cleaned);
        }
    }
}
} // namespace snow_shot::storage::shortcutMigration
