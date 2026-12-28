// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/shortcutbinding.h"

namespace snow_shot::shortcuts {

// Other values are native positions in the low 16 bits. Zero is a valid macOS key.
// Modifier-only commands intentionally accept either side of the keyboard.
enum class PhysicalKey : quint32 { Unknown = 0x10000, Shift, Alt, Control };

struct ResolvedShortcut {
    PhysicalKey key = PhysicalKey::Unknown;
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;

    [[nodiscard]] bool valid() const {
        return key != PhysicalKey::Unknown;
    }
    [[nodiscard]] bool matches(const ResolvedShortcut& event,
                               Qt::KeyboardModifiers allowed = Qt::NoModifier) const {
        return valid() && key == event.key && (event.modifiers & modifiers) == modifiers &&
               (event.modifiers & ~(modifiers | allowed)) == Qt::NoModifier;
    }
    friend bool operator==(const ResolvedShortcut&, const ResolvedShortcut&) = default;
};

inline size_t qHash(ResolvedShortcut shortcut, size_t seed = 0) noexcept {
    return qHashMulti(seed, shortcut.key, shortcut.modifiers.toInt());
}

using ResolvedShortcutList = QList<ResolvedShortcut>;
[[nodiscard]] ResolvedShortcut resolveKeyEvent(const QKeyEvent& event);
[[nodiscard]] ResolvedShortcut resolveShortcut(const ShortcutBinding& binding);
[[nodiscard]] ResolvedShortcut resolveShortcut(QKeyCombination combination);
// A saved foreign position can be unavailable locally but still valid on its source platform.
[[nodiscard]] bool isUnmappedPortableShortcut(const ShortcutBinding& binding);
[[nodiscard]] ResolvedShortcutList resolveShortcuts(const ShortcutBindingList& bindings);
[[nodiscard]] ResolvedShortcutList standardShortcuts(QKeySequence::StandardKey key);

// Command identity only. Always pass the original event to text editors.
[[nodiscard]] Qt::Key commandKey(const QKeyEvent& event);

// Presentation and global registration also need the original Qt key.
struct ShortcutIdentity {
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    Qt::Key key = Qt::Key_unknown;
    std::optional<quint32> physicalKey;
};
[[nodiscard]] ShortcutIdentity effectiveIdentity(const ShortcutBinding& binding,
                                                 ShortcutPolicy policy);

} // namespace snow_shot::shortcuts
