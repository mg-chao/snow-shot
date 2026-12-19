#include "snow_shot/shortcuts/shortcutbinding.h"

#include "physicalkeyboard_p.h"
#include <QKeyEvent>
#include <QKeySequence>
#include <QRegularExpression>

#include <algorithm>

namespace snow_shot::shortcuts {
namespace {

bool enterKey(Qt::Key key) {
    return key == Qt::Key_Return || key == Qt::Key_Enter;
}

bool modifierOnlyKey(Qt::Key key) {
    return key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Shift ||
           key == Qt::Key_Meta || key == Qt::Key_AltGr || key == Qt::Key_Super_L ||
           key == Qt::Key_Super_R;
}

} // namespace

QString canonicalPortableText(const QString& text, bool allowModifierOnlyShift,
                              bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    struct ModifierReplacement {
        QRegularExpression pattern;
        QString replacement;
    };
    // Accept common human/native spellings, but always store Qt PortableText.
    // In the shared domain Ctrl is the primary shortcut modifier (Command on
    // macOS); physical Control remains explicitly represented by Meta.
    // Reuse the fixed expressions across all shortcut consumers. Per-thread storage
    // keeps lazy regex compilation local while avoiding compilation on every call.
    static thread_local const ModifierReplacement replacements[] = {
        {QRegularExpression(QStringLiteral("\\b(?:control|ctrl)\\b"),
                            QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Ctrl")},
        {QRegularExpression(QStringLiteral("\\b(?:command|cmd)\\b"),
                            QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Ctrl")},
        {QRegularExpression(QStringLiteral("\\boption\\b"),
                            QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Alt")},
        {QRegularExpression(QStringLiteral("\\balt\\b"), QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Alt")},
        {QRegularExpression(QStringLiteral("\\bshift\\b"),
                            QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Shift")},
        {QRegularExpression(QStringLiteral("\\b(?:windows|win|super|meta)\\b"),
                            QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Meta")},
        {QRegularExpression(QStringLiteral("\\bnum\\b"), QRegularExpression::CaseInsensitiveOption),
         QStringLiteral("Num")},
    };
    for (const auto& replacement : replacements) {
        trimmed.replace(replacement.pattern, replacement.replacement);
    }
    if (allowModifierOnlyShift &&
        trimmed.compare(QStringLiteral("Shift"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("Shift");
    }
    if (allowModifierOnlyAlt && trimmed.compare(QStringLiteral("Alt"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("Alt");
    }

    QKeySequence sequence = QKeySequence::fromString(trimmed, QKeySequence::PortableText);
    if (sequence.isEmpty()) {
        sequence = QKeySequence::fromString(trimmed, QKeySequence::NativeText);
    }
    if (sequence.count() != 1) {
        return {};
    }
    const QKeyCombination combination = sequence[0];
    const Qt::Key key = combination.key();
    if (allowModifierOnlyShift && key == Qt::Key_Shift &&
        combination.keyboardModifiers() == Qt::ShiftModifier) {
        return QStringLiteral("Shift");
    }
    if (allowModifierOnlyAlt && key == Qt::Key_Alt &&
        combination.keyboardModifiers() == Qt::AltModifier) {
        return QStringLiteral("Alt");
    }
    if (key == Qt::Key_unknown || modifierOnlyKey(key)) {
        return {};
    }
    if (policy == ShortcutPolicy::Application && enterKey(key)) {
        sequence = QKeySequence(
            QKeyCombination(combination.keyboardModifiers() & ~Qt::KeypadModifier, Qt::Key_Enter));
    }
    return sequence.toString(QKeySequence::PortableText).trimmed();
}

ShortcutBinding canonicalBinding(const ShortcutBinding& binding, bool allowModifierOnlyShift,
                                 bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    ShortcutBinding result;
    result.portableText = canonicalPortableText(binding.portableText, allowModifierOnlyShift,
                                                allowModifierOnlyAlt, policy);
    if (result.portableText.isEmpty()) {
        return {};
    }
    if (result.portableText == QStringLiteral("Shift") ||
        result.portableText == QStringLiteral("Alt"))
        return result;
    for (auto key = binding.physicalKeys.cbegin(); key != binding.physicalKeys.cend(); ++key) {
        if (keyboard::validCode(key.key(), key.value()))
            result.physicalKeys.insert(key.key(),
                                       keyboard::normalizeCode(key.key(), key.value(), policy));
    }
    return result;
}

ShortcutBinding bindingFromPortableText(const QString& text, bool allowModifierOnlyShift,
                                        bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    return canonicalBinding(ShortcutBinding{text}, allowModifierOnlyShift, allowModifierOnlyAlt,
                            policy);
}

namespace {
ShortcutBinding recordShortcut(const QKeyEvent& event, bool allowModifierOnlyShift,
                               bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    const auto physical = keyboard::eventCode(event, policy);
    if (policy == ShortcutPolicy::Application && !physical)
        return {};
    Qt::Key key = static_cast<Qt::Key>(event.key());
    if (key == Qt::Key_unknown || key == 0)
        key = physical ? keyboard::keyForCode(*physical) : Qt::Key_unknown;
    if (allowModifierOnlyShift && key == Qt::Key_Shift) {
        return ShortcutBinding{QStringLiteral("Shift")};
    }
    if (allowModifierOnlyAlt && key == Qt::Key_Alt &&
        (event.modifiers() == Qt::NoModifier || event.modifiers() == Qt::AltModifier)) {
        return ShortcutBinding{QStringLiteral("Alt")};
    }
    if (key == Qt::Key_unknown || modifierOnlyKey(key)) {
        return {};
    }
    const Qt::KeyboardModifiers modifiers =
        event.modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier |
                             Qt::MetaModifier | Qt::KeypadModifier);
    ShortcutBinding result{QKeySequence(QKeyCombination(modifiers, key))
                               .toString(QKeySequence::PortableText)
                               .trimmed()};
    result = canonicalBinding(result, allowModifierOnlyShift, allowModifierOnlyAlt, policy);
    if (!result.portableText.isEmpty() && physical &&
        (policy == ShortcutPolicy::Application || keyboard::platform == ShortcutPlatform::MacOS))
        result.physicalKeys.insert(keyboard::platform, *physical);
    return result;
}
} // namespace

ShortcutBinding recordApplicationShortcut(const QKeyEvent& event, bool allowModifierOnlyShift,
                                          bool allowModifierOnlyAlt) {
    return recordShortcut(event, allowModifierOnlyShift, allowModifierOnlyAlt,
                          ShortcutPolicy::Application);
}

ShortcutBinding recordNativeShortcut(const QKeyEvent& event) {
    return recordShortcut(event, false, false, ShortcutPolicy::Native);
}

ShortcutBindingList bindingsFromPortableText(const QStringList& shortcuts,
                                             bool allowModifierOnlyShift, int maximumItems,
                                             bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    ShortcutBindingList result;
    for (const QString& text : shortcuts) {
        const ShortcutBinding binding =
            bindingFromPortableText(text, allowModifierOnlyShift, allowModifierOnlyAlt, policy);
        const bool duplicate = std::any_of(result.cbegin(), result.cend(),
                                           [&binding, policy](const ShortcutBinding& existing) {
                                               return bindingsConflict(existing, binding, policy);
                                           });
        if (binding.portableText.isEmpty() || duplicate) {
            continue;
        }
        result.push_back(binding);
        if (maximumItems >= 0 && result.size() >= maximumItems) {
            break;
        }
    }
    return result;
}

QStringList portableTextList(const ShortcutBindingList& bindings) {
    QStringList result;
    result.reserve(bindings.size());
    for (const ShortcutBinding& binding : bindings) {
        if (!binding.portableText.isEmpty()) {
            result.push_back(binding.portableText);
        }
    }
    return result;
}

QJsonObject shortcutBindingToJson(const ShortcutBinding& binding) {
    QJsonObject object{{QStringLiteral("portable"), binding.portableText}};
    QJsonObject physicalKeys;
    const auto macKey = binding.physicalKeys.constFind(ShortcutPlatform::MacOS);
    if (macKey != binding.physicalKeys.cend() &&
        keyboard::validCode(ShortcutPlatform::MacOS, *macKey)) {
        physicalKeys.insert(QStringLiteral("macos"), static_cast<qint64>(*macKey));
    }
    const auto windows = binding.physicalKeys.constFind(ShortcutPlatform::Windows);
    if (windows != binding.physicalKeys.cend() &&
        keyboard::validCode(ShortcutPlatform::Windows, *windows))
        physicalKeys.insert(QStringLiteral("windows"), static_cast<qint64>(*windows));
    if (!physicalKeys.isEmpty()) {
        object.insert(QStringLiteral("physical_keys"), physicalKeys);
    }
    return object;
}

ShortcutBinding shortcutBindingFromJson(const QJsonValue& value, bool allowModifierOnlyShift,
                                        bool* valid, bool* changed, bool allowModifierOnlyAlt,
                                        ShortcutPolicy policy) {
    if (valid != nullptr) {
        *valid = false;
    }
    bool normalizedChanged = false;
    ShortcutBinding candidate;
    if (value.isString()) {
        candidate.portableText = value.toString();
        normalizedChanged = true;
    } else if (value.isObject()) {
        const QJsonObject object = value.toObject();
        if (!object.value(QStringLiteral("portable")).isString()) {
            if (changed != nullptr) {
                *changed = true;
            }
            return {};
        }
        candidate.portableText = object.value(QStringLiteral("portable")).toString();
        normalizedChanged =
            object.size() > (object.contains(QStringLiteral("physical_keys")) ? 2 : 1);
        const QJsonValue physicalValue = object.value(QStringLiteral("physical_keys"));
        if (!physicalValue.isUndefined()) {
            if (physicalValue.isObject()) {
                const QJsonObject physical = physicalValue.toObject();
                const auto readCode = [&](ShortcutPlatform system, const QString& name) {
                    const int code = physical.value(name).toInt(-1);
                    if (code >= 0 && keyboard::validCode(system, static_cast<quint32>(code)))
                        candidate.physicalKeys.insert(system, static_cast<quint32>(code));
                };
                readCode(ShortcutPlatform::MacOS, QStringLiteral("macos"));
                readCode(ShortcutPlatform::Windows, QStringLiteral("windows"));
            } else {
                normalizedChanged = true;
            }
        }
    } else {
        if (changed != nullptr) {
            *changed = true;
        }
        return {};
    }

    const ShortcutBinding result =
        canonicalBinding(candidate, allowModifierOnlyShift, allowModifierOnlyAlt, policy);
    if (result.portableText.isEmpty()) {
        if (changed != nullptr) {
            *changed = true;
        }
        return {};
    }
    normalizedChanged =
        normalizedChanged || result != candidate || shortcutBindingToJson(result) != value;
    if (valid != nullptr) {
        *valid = true;
    }
    if (changed != nullptr) {
        *changed = normalizedChanged;
    }
    return result;
}

QJsonArray shortcutBindingsToJson(const ShortcutBindingList& bindings) {
    QJsonArray result;
    for (const ShortcutBinding& binding : bindings) {
        if (!binding.portableText.isEmpty()) {
            result.push_back(shortcutBindingToJson(binding));
        }
    }
    return result;
}

ShortcutBindingList shortcutBindingsFromJson(const QJsonValue& value, bool allowModifierOnlyShift,
                                             int maximumItems, bool* valid, bool* changed,
                                             bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    if (valid != nullptr) {
        *valid = false;
    }
    if (!value.isArray()) {
        if (changed != nullptr) {
            *changed = false;
        }
        return {};
    }
    ShortcutBindingList result;
    bool normalizedChanged = false;
    for (const QJsonValue& item : value.toArray()) {
        bool itemValid = false;
        bool itemChanged = false;
        const ShortcutBinding binding = shortcutBindingFromJson(
            item, allowModifierOnlyShift, &itemValid, &itemChanged, allowModifierOnlyAlt, policy);
        const bool duplicate = std::any_of(result.cbegin(), result.cend(),
                                           [&binding, policy](const ShortcutBinding& existing) {
                                               return bindingsConflict(existing, binding, policy);
                                           });
        if (!itemValid || duplicate || (maximumItems >= 0 && result.size() >= maximumItems)) {
            normalizedChanged = true;
            continue;
        }
        result.push_back(binding);
        normalizedChanged = normalizedChanged || itemChanged;
    }
    const QJsonArray normalized = shortcutBindingsToJson(result);
    normalizedChanged = normalizedChanged || normalized != value.toArray();
    if (valid != nullptr) {
        *valid = true;
    }
    if (changed != nullptr) {
        *changed = normalizedChanged;
    }
    return result;
}

} // namespace snow_shot::shortcuts
