// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/shortcutresolver.h"

#include <QHash>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <optional>

namespace snow_shot::storage {
enum class ShortcutHost { Configured, Screenshot, Pin };

struct ShortcutAssignment {
    shortcuts::ShortcutBindingList bindings;
    shortcuts::ResolvedShortcutList resolved;
};

// Owned and synchronized by ConfigurationStore. Only bindings with host-specific
// behavior need a second entry. The editor uses the configured bindings directly.
class ShortcutAssignments final {
  public:
    [[nodiscard]] ShortcutAssignment get(const QMap<QString, QJsonValue>& values,
                                         const QString& key, ShortcutHost host);
    void invalidate(const QString& key, QSet<QString>& affected);

  private:
    QHash<QString, ShortcutAssignment> m_configured;
    QHash<QString, ShortcutAssignment> m_screenshot;
    QHash<QString, ShortcutAssignment> m_pin;
    std::optional<shortcuts::ResolvedShortcutList> m_staticPinKeys;
};
} // namespace snow_shot::storage
