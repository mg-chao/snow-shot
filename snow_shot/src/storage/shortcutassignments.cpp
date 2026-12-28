// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/shortcutassignments.h"

#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/storage/capturehistorymode.h"
#include "snow_shot/storage/configurationschema.h"

namespace snow_shot::storage {
namespace {
constexpr QStringView screenshotScope = u"screenshot_shortcuts/";
constexpr QStringView pinScope = u"pin_to_screen_shortcuts/";
constexpr QStringView historyMode = u"capture_history/retention_mode";
constexpr QStringView previousHistory = u"screenshot_shortcuts/previous_screenshot_history";
constexpr QStringView nextHistory = u"screenshot_shortcuts/next_screenshot_history";

ShortcutAssignment assignment(shortcuts::ShortcutBindingList bindings) {
    auto resolved = shortcuts::resolveShortcuts(bindings);
    return {std::move(bindings), std::move(resolved)};
}
} // namespace

ShortcutAssignment ShortcutAssignments::get(const QMap<QString, QJsonValue>& values,
                                            const QString& key, ShortcutHost host) {
    auto configured = m_configured.constFind(key);
    if (configured == m_configured.cend()) {
        if (!values.contains(key))
            return {};
        configured = m_configured.insert(
            key, assignment(ConfigurationSchema::shortcutBindings(key, values.value(key))));
    }
    if (host == ShortcutHost::Configured || !key.startsWith(screenshotScope))
        return configured.value();

    const auto id = QStringView(key).sliced(screenshotScope.size());
    if (host == ShortcutHost::Screenshot) {
        if ((key == previousHistory || key == nextHistory) &&
            captureHistoryModeFromId(values.value(historyMode.toString()).toString()) !=
                CaptureHistoryMode::Full)
            return {};
        const auto* action = shortcuts::sharedShortcut(id);
        if (!action || !action->screenshotEnter)
            return configured.value();
        if (!m_screenshot.contains(key)) {
            auto bindings = configured->bindings;
            bindings.append(QStringLiteral("Enter"));
            m_screenshot.insert(key, assignment(std::move(bindings)));
        }
        return m_screenshot.value(key);
    }
    if (!shortcuts::isPinnedOcrShortcut(id) || configured->bindings.isEmpty())
        return configured.value();

    // Old profiles can explicitly assign the same chord to OCR and a dedicated
    // command. Preserve both settings. The dedicated command wins only on pins.
    if (!m_pin.contains(key)) {
        auto bindings = configured->bindings;
        if (!m_staticPinKeys) {
            m_staticPinKeys.emplace();
            for (auto it = values.lowerBound(pinScope.toString());
                 it != values.cend() && it.key().startsWith(pinScope); ++it) {
                if (shortcuts::localShortcutKeysMayConflict(key, it.key()))
                    m_staticPinKeys->append(
                        get(values, it.key(), ShortcutHost::Configured).resolved);
            }
        }
        bindings.removeIf([&](const auto& binding) {
            return m_staticPinKeys->contains(shortcuts::resolveShortcut(binding));
        });
        m_pin.insert(key, assignment(std::move(bindings)));
    }
    return m_pin.value(key);
}

void ShortcutAssignments::invalidate(const QString& key, QSet<QString>& affected) {
    if (key == historyMode) {
        affected.insert(previousHistory.toString());
        affected.insert(nextHistory.toString());
        return;
    }
    const auto* entry = ConfigurationSchema::entry(key);
    if (!entry || entry->valueKind != ConfigurationValueKind::ShortcutList)
        return;
    affected.insert(key);
    m_configured.remove(key);
    m_screenshot.remove(key);
    m_pin.remove(key);
    if (key.startsWith(pinScope) &&
        shortcuts::pinnedShortcutModes(QStringView(key).sliced(pinScope.size()))
            .testAnyFlags(shortcuts::staticPinModes)) {
        // Only pins that read an OCR assignment can depend on its suppression.
        for (auto it = m_pin.cbegin(); it != m_pin.cend(); ++it)
            affected.insert(it.key());
        m_pin.clear();
        m_staticPinKeys.reset();
    }
}
} // namespace snow_shot::storage
