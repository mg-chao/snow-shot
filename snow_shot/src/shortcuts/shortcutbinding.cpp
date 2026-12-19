#include "snow_shot/shortcuts/shortcutbinding.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace snow_shot::shortcuts {
namespace {

bool enterKey(Qt::Key key) {
    return key == Qt::Key_Return || key == Qt::Key_Enter;
}

Qt::Key policyKey(Qt::Key key, ShortcutPolicy policy) {
    return policy == ShortcutPolicy::Application && enterKey(key) ? Qt::Key_Enter : key;
}

quint32 policyMacKey(quint32 key, ShortcutPolicy policy) {
    return policy == ShortcutPolicy::Application && key == 76 ? 36 : key;
}

bool modifierOnlyKey(Qt::Key key) {
    return key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Shift ||
           key == Qt::Key_Meta || key == Qt::Key_AltGr || key == Qt::Key_Super_L ||
           key == Qt::Key_Super_R;
}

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

bool navigationKey(Qt::Key key) {
    return key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Up ||
           key == Qt::Key_Down || key == Qt::Key_Home || key == Qt::Key_End ||
           key == Qt::Key_PageUp || key == Qt::Key_PageDown;
}

std::optional<quint32> ansiVirtualKey(Qt::Key key, bool keypad) {
    if (keypad) {
        if (key >= Qt::Key_0 && key <= Qt::Key_9) {
            constexpr quint32 keypadDigits[] = {82, 83, 84, 85, 86, 87, 88, 89, 91, 92};
            return keypadDigits[static_cast<int>(key) - static_cast<int>(Qt::Key_0)];
        }
        switch (key) {
        case Qt::Key_Period:
        case Qt::Key_Comma:
        case Qt::Key_Delete:
            return 65;
        case Qt::Key_Asterisk:
            return 67;
        case Qt::Key_Plus:
            return 69;
        case Qt::Key_Clear:
            return 71;
        case Qt::Key_Slash:
            return 75;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            return 76;
        case Qt::Key_Minus:
            return 78;
        case Qt::Key_Equal:
            return 81;
        case Qt::Key_Insert:
            return 82;
        case Qt::Key_End:
            return 83;
        case Qt::Key_Down:
            return 84;
        case Qt::Key_PageDown:
            return 85;
        case Qt::Key_Left:
            return 86;
        case Qt::Key_Right:
            return 88;
        case Qt::Key_Home:
            return 89;
        case Qt::Key_Up:
            return 91;
        case Qt::Key_PageUp:
            return 92;
        default:
            return std::nullopt;
        }
    }

    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        constexpr quint32 letters[] = {
            0,  11, 8,  2,  14, 3, 5,  4,  34, 38, 40, 37, 46,
            45, 31, 35, 12, 15, 1, 17, 32, 9,  13, 7,  16, 6,
        };
        return letters[static_cast<int>(key) - static_cast<int>(Qt::Key_A)];
    }
    if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        constexpr quint32 digits[] = {29, 18, 19, 20, 21, 23, 22, 26, 28, 25};
        return digits[static_cast<int>(key) - static_cast<int>(Qt::Key_0)];
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F20) {
        constexpr quint32 functionKeys[] = {
            122, 120, 99,  118, 96,  97,  98, 100, 101, 109,
            103, 111, 105, 107, 113, 106, 64, 79,  80,  90,
        };
        return functionKeys[static_cast<int>(key) - static_cast<int>(Qt::Key_F1)];
    }

    switch (key) {
    case Qt::Key_Equal:
    case Qt::Key_Plus:
        return 24;
    case Qt::Key_Minus:
    case Qt::Key_Underscore:
        return 27;
    case Qt::Key_BracketRight:
    case Qt::Key_BraceRight:
        return 30;
    case Qt::Key_BracketLeft:
    case Qt::Key_BraceLeft:
        return 33;
    case Qt::Key_Apostrophe:
    case Qt::Key_QuoteDbl:
        return 39;
    case Qt::Key_Semicolon:
    case Qt::Key_Colon:
        return 41;
    case Qt::Key_Backslash:
    case Qt::Key_Bar:
        return 42;
    case Qt::Key_Comma:
    case Qt::Key_Less:
        return 43;
    case Qt::Key_Slash:
    case Qt::Key_Question:
        return 44;
    case Qt::Key_Period:
    case Qt::Key_Greater:
        return 47;
    case Qt::Key_QuoteLeft:
    case Qt::Key_AsciiTilde:
        return 50;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return 36;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        return 48;
    case Qt::Key_Space:
        return 49;
    case Qt::Key_Backspace:
        return 51;
    case Qt::Key_Escape:
        return 53;
    case Qt::Key_Help:
    case Qt::Key_Insert:
        return 114;
    case Qt::Key_Home:
        return 115;
    case Qt::Key_PageUp:
        return 116;
    case Qt::Key_Delete:
        return 117;
    case Qt::Key_End:
        return 119;
    case Qt::Key_PageDown:
        return 121;
    case Qt::Key_Left:
        return 123;
    case Qt::Key_Right:
        return 124;
    case Qt::Key_Down:
        return 125;
    case Qt::Key_Up:
        return 126;
    default:
        return std::nullopt;
    }
}

std::optional<quint32> eventPhysicalKey(const QKeyEvent& event,
                                        ShortcutPolicy policy = ShortcutPolicy::Native) {
#ifdef Q_OS_MACOS
    // Cocoa's A key is zero. Native fields also identify events supplied by
    // other producers, including offscreen input, without requiring Cocoa.
    if ((QGuiApplication::platformName() == QStringLiteral("cocoa") ||
         event.nativeVirtualKey() != 0 || event.nativeScanCode() != 0 ||
         event.nativeModifiers() != 0) &&
        event.nativeVirtualKey() <= 127) {
        return policyMacKey(static_cast<quint32>(event.nativeVirtualKey()), policy);
    }
#else
    Q_UNUSED(event);
    Q_UNUSED(policy);
#endif
    return std::nullopt;
}

[[maybe_unused]] Qt::Key keyForMacVirtualKey(quint32 code) {
    switch (code) {
    case 54:
    case 55:
        return Qt::Key_Control; // Qt maps Command to Control.
    case 56:
    case 60:
        return Qt::Key_Shift;
    case 58:
    case 61:
        return Qt::Key_Alt;
    case 59:
    case 62:
        return Qt::Key_Meta;
    case 76:
        return Qt::Key_Enter;
    case 24:
        return Qt::Key_Equal;
    case 27:
        return Qt::Key_Minus;
    case 30:
        return Qt::Key_BracketRight;
    case 33:
        return Qt::Key_BracketLeft;
    case 39:
        return Qt::Key_Apostrophe;
    case 41:
        return Qt::Key_Semicolon;
    case 42:
        return Qt::Key_Backslash;
    case 43:
        return Qt::Key_Comma;
    case 44:
        return Qt::Key_Slash;
    case 47:
        return Qt::Key_Period;
    case 50:
        return Qt::Key_QuoteLeft;
    case 65:
        return Qt::Key_Period;
    default:
        break;
    }
    // Prefer unshifted ANSI legends. Both directions use the registration map.
    for (int key = Qt::Key_Space; key <= Qt::Key_AsciiTilde; ++key) {
        if (ansiVirtualKey(static_cast<Qt::Key>(key), false) == code)
            return static_cast<Qt::Key>(key);
    }
    for (int key = Qt::Key_Escape; key <= Qt::Key_F20; ++key) {
        if (ansiVirtualKey(static_cast<Qt::Key>(key), false) == code)
            return static_cast<Qt::Key>(key);
    }
    for (int key = Qt::Key_Space; key <= Qt::Key_AsciiTilde; ++key) {
        if (ansiVirtualKey(static_cast<Qt::Key>(key), true) == code)
            return static_cast<Qt::Key>(key);
    }
    if (code == 71)
        return Qt::Key_Clear;
    return Qt::Key_unknown;
}

Qt::KeyboardModifiers normalizedEventModifiers(const QKeyEvent& event,
                                               const ShortcutIdentity& expected,
                                               ShortcutPolicy policy) {
    Qt::KeyboardModifiers modifiers = event.modifiers();
    modifiers |= modifierForKey(commandKey(event));
    if ((policy == ShortcutPolicy::Application && enterKey(expected.key)) ||
        expected.physicalKey.has_value() ||
        (navigationKey(static_cast<Qt::Key>(event.key())) &&
         !expected.modifiers.testFlag(Qt::KeypadModifier))) {
        modifiers &= ~Qt::KeypadModifier;
    }
    return modifiers;
}

[[maybe_unused]] bool matchesLogicalKey(const ShortcutIdentity& expected, Qt::Key eventKey) {
    // Qt may report Shift+Tab as Backtab even when the binding stores Tab.
    return expected.key == eventKey ||
           (expected.key == Qt::Key_Tab && eventKey == Qt::Key_Backtab &&
            expected.modifiers.testFlag(Qt::ShiftModifier));
}

#ifdef Q_OS_WIN
std::optional<Qt::Key> windowsVirtualKeyFallback(const QKeyEvent& event) {
    const int rawKey = event.key();
    // Only fall back to the Windows virtual key when Qt reported a non-ASCII Unicode
    // character (e.g. Cyrillic, Greek, Hebrew, Arabic) or Qt::Key_unknown, so Latin
    // layouts (QWERTY, QWERTZ, AZERTY, Dvorak) and Qt special keys keep their logical
    // key identity.
    const bool nonLatinOrUnknown =
        rawKey == Qt::Key_unknown || (rawKey > 0x7F && rawKey < 0x01000000);
    if (!nonLatinOrUnknown) {
        return std::nullopt;
    }
    const quint32 vk = event.nativeVirtualKey();
    if (vk >= 'A' && vk <= 'Z') {
        return static_cast<Qt::Key>(vk);
    }
    if (vk >= '0' && vk <= '9') {
        return static_cast<Qt::Key>(vk);
    }
    switch (vk) {
    case 0xBA: // VK_OEM_1 (;)
        return Qt::Key_Semicolon;
    case 0xBB: // VK_OEM_PLUS (=)
        return Qt::Key_Equal;
    case 0xBC: // VK_OEM_COMMA (,)
        return Qt::Key_Comma;
    case 0xBD: // VK_OEM_MINUS (-)
        return Qt::Key_Minus;
    case 0xBE: // VK_OEM_PERIOD (.)
        return Qt::Key_Period;
    case 0xBF: // VK_OEM_2 (/)
        return Qt::Key_Slash;
    case 0xC0: // VK_OEM_3 (`)
        return Qt::Key_QuoteLeft;
    case 0xDB: // VK_OEM_4 ([)
        return Qt::Key_BracketLeft;
    case 0xDC: // VK_OEM_5 (\)
        return Qt::Key_Backslash;
    case 0xDD: // VK_OEM_6 (])
        return Qt::Key_BracketRight;
    case 0xDE: // VK_OEM_7 (')
        return Qt::Key_Apostrophe;
    default:
        return std::nullopt;
    }
}
#endif

[[maybe_unused]] bool matchesNonMacKey(const ShortcutIdentity& expected, const QKeyEvent& event,
                                       ShortcutPolicy policy) {
    if (matchesLogicalKey(expected, policyKey(static_cast<Qt::Key>(event.key()), policy))) {
        return true;
    }
#ifdef Q_OS_WIN
    if (const auto fallback = windowsVirtualKeyFallback(event)) {
        return matchesLogicalKey(expected, policyKey(*fallback, policy));
    }
#endif
    return false;
}

} // namespace

Qt::Key commandKey(const QKeyEvent& event) {
#ifdef Q_OS_MACOS
    const auto physical = eventPhysicalKey(event);
    return physical ? keyForMacVirtualKey(*physical) : Qt::Key_unknown;
#elif defined(Q_OS_WIN)
    if (const auto fallback = windowsVirtualKeyFallback(event)) {
        return *fallback;
    }
    return static_cast<Qt::Key>(event.key());
#else
    return static_cast<Qt::Key>(event.key());
#endif
}

Qt::Key commandKey(const ShortcutBinding& binding) {
#ifdef Q_OS_MACOS
    if (binding.portableText == QStringLiteral("Shift") ||
        binding.portableText == QStringLiteral("Alt") ||
        binding.portableText == QStringLiteral("Ctrl"))
        return effectiveIdentity(binding).key;
    const auto physical = macVirtualKeyForBinding(binding);
    return physical ? keyForMacVirtualKey(*physical) : Qt::Key_unknown;
#else
    return effectiveIdentity(binding).key;
#endif
}

bool matchesStandardShortcut(const QKeyEvent& event, QKeySequence::StandardKey key) {
#ifdef Q_OS_MACOS
    for (const auto& sequence : QKeySequence::keyBindings(key)) {
        if (sequence.count() == 1 &&
            shortcutMatchesEvent(
                bindingFromPortableText(sequence.toString(QKeySequence::PortableText)), event))
            return true;
    }
    return false;
#else
    if (event.matches(key)) {
        return true;
    }
#ifdef Q_OS_WIN
    if (windowsVirtualKeyFallback(event).has_value()) {
        for (const auto& sequence : QKeySequence::keyBindings(key)) {
            if (sequence.count() == 1 &&
                shortcutMatchesEvent(
                    bindingFromPortableText(sequence.toString(QKeySequence::PortableText)),
                    event)) {
                return true;
            }
        }
    }
#endif
    return false;
#endif
}

QString canonicalPortableText(const QString& text, bool allowModifierOnlyShift,
                              bool allowModifierOnlyAlt, bool allowModifierOnlyControl,
                              ShortcutPolicy policy) {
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
    if (allowModifierOnlyControl &&
        trimmed.compare(QStringLiteral("Ctrl"), Qt::CaseInsensitive) == 0) {
        return QStringLiteral("Ctrl");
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
                                 bool allowModifierOnlyAlt, bool allowModifierOnlyControl,
                                 ShortcutPolicy policy) {
    ShortcutBinding result;
    result.portableText =
        canonicalPortableText(binding.portableText, allowModifierOnlyShift, allowModifierOnlyAlt,
                              allowModifierOnlyControl, policy);
    if (result.portableText.isEmpty()) {
        return {};
    }
    for (auto key = binding.physicalKeys.cbegin(); key != binding.physicalKeys.cend(); ++key) {
        if (key.key() == ShortcutPlatform::MacOS && key.value() <= 127 &&
            result.portableText != QStringLiteral("Shift") &&
            result.portableText != QStringLiteral("Alt") &&
            result.portableText != QStringLiteral("Ctrl")) {
            result.physicalKeys.insert(key.key(), policyMacKey(key.value(), policy));
        }
    }
    return result;
}

ShortcutBinding bindingFromPortableText(const QString& text, bool allowModifierOnlyShift,
                                        bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    return canonicalBinding(ShortcutBinding{text}, allowModifierOnlyShift, allowModifierOnlyAlt,
                            false, policy);
}

ShortcutBinding bindingFromKeyEvent(const QKeyEvent& event, bool allowModifierOnlyShift,
                                    bool allowModifierOnlyAlt, ShortcutPolicy policy) {
    const Qt::Key key =
        event.key() == Qt::Key_unknown ? commandKey(event) : static_cast<Qt::Key>(event.key());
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
    result = canonicalBinding(result, allowModifierOnlyShift, allowModifierOnlyAlt, false, policy);
#ifdef Q_OS_MACOS
    if (const auto physical = eventPhysicalKey(event); !result.portableText.isEmpty() && physical) {
        result.physicalKeys.insert(ShortcutPlatform::MacOS, policyMacKey(*physical, policy));
    }
#endif
    return result;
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
    if (macKey != binding.physicalKeys.cend() && *macKey <= 127) {
        physicalKeys.insert(QStringLiteral("macos"), static_cast<qint64>(*macKey));
    }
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
                const QJsonValue macValue = physical.value(QStringLiteral("macos"));
                if (macValue.isDouble() && macValue.toDouble() >= 0 && macValue.toDouble() <= 127 &&
                    std::floor(macValue.toDouble()) == macValue.toDouble()) {
                    candidate.physicalKeys.insert(ShortcutPlatform::MacOS,
                                                  static_cast<quint32>(macValue.toInt()));
                } else if (!macValue.isUndefined()) {
                    normalizedChanged = true;
                }
                if (physical.size() != (macValue.isUndefined() ? 0 : 1)) {
                    normalizedChanged = true;
                }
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
        canonicalBinding(candidate, allowModifierOnlyShift, allowModifierOnlyAlt, false, policy);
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

std::optional<quint32> macVirtualKeyForBinding(const ShortcutBinding& binding) {
    const auto physical = binding.physicalKeys.constFind(ShortcutPlatform::MacOS);
    if (physical != binding.physicalKeys.cend() && *physical <= 127) {
        return *physical;
    }

    if (binding.portableText == QStringLiteral("Shift") ||
        binding.portableText == QStringLiteral("Alt") ||
        binding.portableText == QStringLiteral("Ctrl")) {
        return std::nullopt;
    }
    const QKeySequence sequence =
        QKeySequence::fromString(binding.portableText, QKeySequence::PortableText);
    if (sequence.count() != 1) {
        return std::nullopt;
    }
    const QKeyCombination combination = sequence[0];
    return ansiVirtualKey(combination.key(),
                          combination.keyboardModifiers().testFlag(Qt::KeypadModifier));
}

ShortcutIdentity effectiveIdentity(const ShortcutBinding& binding, ShortcutPolicy policy) {
    ShortcutIdentity result;
    if (binding.portableText == QStringLiteral("Shift")) {
        result.key = Qt::Key_Shift;
        result.modifiers = Qt::ShiftModifier;
        return result;
    }
    if (binding.portableText == QStringLiteral("Alt")) {
        result.key = Qt::Key_Alt;
        result.modifiers = Qt::AltModifier;
        return result;
    }
    if (binding.portableText == QStringLiteral("Ctrl")) {
        result.key = Qt::Key_Control;
        result.modifiers = Qt::ControlModifier;
        return result;
    }
    const QKeySequence sequence =
        QKeySequence::fromString(binding.portableText, QKeySequence::PortableText);
    if (sequence.count() != 1) {
        return result;
    }
    const QKeyCombination combination = sequence[0];
    result.key = combination.key();
    result.modifiers = combination.keyboardModifiers();
#ifdef Q_OS_MACOS
    result.physicalKey = macVirtualKeyForBinding(binding);
    if (result.physicalKey.has_value()) {
        result.modifiers &= ~Qt::KeypadModifier;
    }
#endif
    if (policy == ShortcutPolicy::Application) {
        result.key = policyKey(result.key, policy);
        if (enterKey(result.key))
            result.modifiers &= ~Qt::KeypadModifier;
        if (result.physicalKey)
            result.physicalKey = policyMacKey(*result.physicalKey, policy);
    }
    return result;
}

bool bindingsConflict(const ShortcutBinding& first, const ShortcutBinding& second,
                      ShortcutPolicy policy) {
    const ShortcutIdentity firstIdentity = effectiveIdentity(first, policy);
    const ShortcutIdentity secondIdentity = effectiveIdentity(second, policy);
    if (firstIdentity.key == Qt::Key_unknown || secondIdentity.key == Qt::Key_unknown) {
        return false;
    }
    if (firstIdentity.physicalKey.has_value() && secondIdentity.physicalKey.has_value()) {
        return firstIdentity.physicalKey == secondIdentity.physicalKey &&
               firstIdentity.modifiers == secondIdentity.modifiers;
    }
#ifdef Q_OS_MACOS
    return ((firstIdentity.key == Qt::Key_Shift && secondIdentity.key == Qt::Key_Shift) ||
            (firstIdentity.key == Qt::Key_Alt && secondIdentity.key == Qt::Key_Alt) ||
            (firstIdentity.key == Qt::Key_Control && secondIdentity.key == Qt::Key_Control)) &&
           firstIdentity.modifiers == secondIdentity.modifiers;
#else
    return firstIdentity.key == secondIdentity.key &&
           firstIdentity.modifiers == secondIdentity.modifiers;
#endif
}

bool shortcutMatchesEvent(const ShortcutBinding& binding, const QKeyEvent& event,
                          Qt::KeyboardModifiers allowedAdditionalModifiers, ShortcutPolicy policy) {
    const ShortcutIdentity expected = effectiveIdentity(binding, policy);
    if (expected.key == Qt::Key_unknown) {
        return false;
    }
#ifdef Q_OS_MACOS
    if ((expected.key == Qt::Key_Shift || expected.key == Qt::Key_Alt ||
         expected.key == Qt::Key_Control) &&
        !expected.physicalKey) {
        if (commandKey(event) != expected.key)
            return false;
    } else if (!expected.physicalKey || eventPhysicalKey(event, policy) != expected.physicalKey) {
        return false;
    }
#else
    if (!matchesNonMacKey(expected, event, policy)) {
        return false;
    }
#endif

    const Qt::KeyboardModifiers actual = normalizedEventModifiers(event, expected, policy);
    const Qt::KeyboardModifiers unexpected =
        actual & ~(expected.modifiers | allowedAdditionalModifiers);
    return (actual & expected.modifiers) == expected.modifiers && unexpected == Qt::NoModifier;
}

bool shortcutReleaseMatchesEvent(const ShortcutBinding& binding, const QKeyEvent& event,
                                 ShortcutPolicy policy) {
    const ShortcutIdentity expected = effectiveIdentity(binding, policy);
#ifdef Q_OS_MACOS
    if ((expected.key == Qt::Key_Shift || expected.key == Qt::Key_Alt ||
         expected.key == Qt::Key_Control) &&
        !expected.physicalKey)
        return commandKey(event) == expected.key;
    return expected.physicalKey && eventPhysicalKey(event, policy) == expected.physicalKey;
#else
    return matchesNonMacKey(expected, event, policy);
#endif
}

quint64 shortcutKeyToken(const ShortcutBinding& binding, ShortcutPolicy policy) {
    const ShortcutIdentity identity = effectiveIdentity(binding, policy);
    if (identity.physicalKey.has_value()) {
        return (quint64{1} << 63U) | static_cast<quint64>(*identity.physicalKey);
    }
    return static_cast<quint64>(static_cast<quint32>(identity.key));
}

quint64 eventKeyToken(const QKeyEvent& event, ShortcutPolicy policy) {
    if (const auto physical = eventPhysicalKey(event, policy)) {
        // Either physical modifier key implements a modifier-only binding.
        if (commandKey(event) == Qt::Key_Shift || commandKey(event) == Qt::Key_Alt ||
            commandKey(event) == Qt::Key_Control)
            return static_cast<quint64>(commandKey(event));
        return (quint64{1} << 63U) | static_cast<quint64>(*physical);
    }
    return static_cast<quint64>(static_cast<quint32>(policyKey(commandKey(event), policy)));
}

} // namespace snow_shot::shortcuts
