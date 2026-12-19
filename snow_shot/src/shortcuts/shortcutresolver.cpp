// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "physicalkeyboard_p.h"

#include <QKeyEvent>

namespace snow_shot::shortcuts {
namespace {
Qt::KeyboardModifier modifierForKey(Qt::Key key) {
    switch (key) {
    case Qt::Key_Shift:
        return Qt::ShiftModifier;
    case Qt::Key_Control:
        return Qt::ControlModifier;
    case Qt::Key_Alt:
        return Qt::AltModifier;
    case Qt::Key_Meta:
        return Qt::MetaModifier;
    case Qt::Key_AltGr:
        return Qt::GroupSwitchModifier;
    default:
        return Qt::NoModifier;
    }
}

PhysicalKey physicalKey(Qt::Key key, std::optional<quint32> code) {
    switch (key) {
    case Qt::Key_Shift:
        return PhysicalKey::Shift;
    case Qt::Key_Alt:
        return PhysicalKey::Alt;
    case Qt::Key_Control:
        return PhysicalKey::Control;
    default:
        return code ? static_cast<PhysicalKey>(*code) : PhysicalKey::Unknown;
    }
}

ResolvedShortcut resolved(const ShortcutIdentity& identity) {
    const auto key =
        identity.physicalKey ? keyboard::keyForCode(*identity.physicalKey) : identity.key;
    return {physicalKey(key, identity.physicalKey), identity.modifiers};
}

ShortcutIdentity identityFor(const ShortcutBinding& binding, QKeyCombination combo,
                             ShortcutPolicy policy) {
    ShortcutIdentity identity{combo.keyboardModifiers(), combo.key(), std::nullopt};
    if (identity.key == Qt::Key_unknown)
        return {};
    if (policy == ShortcutPolicy::Application || keyboard::platform == ShortcutPlatform::MacOS)
        identity.physicalKey = keyboard::bindingCode(binding, combo, keyboard::platform, policy);
    // An application shortcut without a local position has no effective identity.
    // The saved binding still carries its original label and platform metadata.
    if (policy == ShortcutPolicy::Application && !identity.physicalKey)
        return {};
    if (identity.physicalKey)
        identity.modifiers &= ~Qt::KeypadModifier;
    return identity;
}

void appendUnique(ResolvedShortcutList& list, ResolvedShortcut shortcut) {
    if (shortcut.valid() && !list.contains(shortcut))
        list.push_back(shortcut);
}

} // namespace

std::optional<quint32> macVirtualKeyForBinding(const ShortcutBinding& binding) {
    const auto sequence =
        QKeySequence::fromString(binding.portableText, QKeySequence::PortableText);
    if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown)
        return std::nullopt;
    return keyboard::bindingCode(binding, sequence[0], ShortcutPlatform::MacOS,
                                 ShortcutPolicy::Native);
}

ShortcutIdentity effectiveIdentity(const ShortcutBinding& binding, ShortcutPolicy policy) {
    if (binding.portableText == u"Shift")
        return {Qt::ShiftModifier, Qt::Key_Shift, std::nullopt};
    if (binding.portableText == u"Alt")
        return {Qt::AltModifier, Qt::Key_Alt, std::nullopt};

    const auto sequence =
        QKeySequence::fromString(binding.portableText, QKeySequence::PortableText);
    if (sequence.count() != 1)
        return {};
    return identityFor(binding, sequence[0], policy);
}

Qt::Key commandKey(const QKeyEvent& event) {
    const auto code = keyboard::eventCode(event, ShortcutPolicy::Application);
    return code ? keyboard::keyForCode(*code) : Qt::Key_unknown;
}

ResolvedShortcut resolveKeyEvent(const QKeyEvent& event) {
    const auto code = keyboard::eventCode(event, ShortcutPolicy::Application);
    if (!code)
        return {};
    const Qt::Key key = keyboard::keyForCode(*code);
    const auto modifiers = (event.modifiers() | modifierForKey(key)) & ~Qt::KeypadModifier;
    return {physicalKey(key, code), modifiers};
}

ResolvedShortcut resolveShortcut(const ShortcutBinding& binding) {
    return resolved(effectiveIdentity(binding, ShortcutPolicy::Application));
}

ResolvedShortcut resolveShortcut(QKeyCombination combo) {
    return resolved(identityFor({}, combo, ShortcutPolicy::Application));
}

bool isUnmappedPortableShortcut(const ShortcutBinding& binding) {
    return binding.physicalKeys.isEmpty() && !resolveShortcut(binding).valid();
}

ResolvedShortcutList resolveShortcuts(const ShortcutBindingList& bindings) {
    ResolvedShortcutList result;
    result.reserve(bindings.size());
    for (const auto& binding : bindings)
        appendUnique(result, resolveShortcut(binding));
    return result;
}

ResolvedShortcutList standardShortcuts(QKeySequence::StandardKey key) {
    ResolvedShortcutList result;
    for (const auto& sequence : QKeySequence::keyBindings(key)) {
        if (sequence.count() == 1)
            appendUnique(result, resolveShortcut(sequence[0]));
    }
    return result;
}

bool bindingsConflict(const ShortcutBinding& first, const ShortcutBinding& second,
                      ShortcutPolicy policy) {
    if (policy == ShortcutPolicy::Application) {
        const auto resolvedFirst = resolveShortcut(first);
        return resolvedFirst.valid() && resolvedFirst == resolveShortcut(second);
    }
    const auto a = effectiveIdentity(first, policy);
    const auto b = effectiveIdentity(second, policy);
    if (a.key == Qt::Key_unknown || b.key == Qt::Key_unknown || a.modifiers != b.modifiers)
        return false;
    if (a.physicalKey && b.physicalKey)
        return a.physicalKey == b.physicalKey;
    return a.key == b.key && (keyboard::platform != ShortcutPlatform::MacOS ||
                              modifierForKey(a.key) != Qt::NoModifier);
}

} // namespace snow_shot::shortcuts
