// SPDX-License-Identifier: GPL-3.0-or-later
#include "physicalkeyboard_p.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <array>

namespace snow_shot::shortcuts::keyboard {
namespace {

// The same table drives default bindings, incoming events and positions recorded
// on another platform. These are US positions, independent of the active layout.
// Qt maps Command to Control on macOS. Extended Windows scan codes include E0.
constexpr quint32 missing = 0xffff;
struct Position {
    Qt::Key key;
    quint32 windows;
    quint32 mac;
    bool keypad = false;

    constexpr quint32 code(ShortcutPlatform system) const {
        return system == ShortcutPlatform::Windows ? windows : mac;
    }
};
constexpr Position positions[] = {
    {Qt::Key_Escape, 0x01, 53},
    {Qt::Key_1, 0x02, 18},
    {Qt::Key_2, 0x03, 19},
    {Qt::Key_3, 0x04, 20},
    {Qt::Key_4, 0x05, 21},
    {Qt::Key_5, 0x06, 23},
    {Qt::Key_6, 0x07, 22},
    {Qt::Key_7, 0x08, 26},
    {Qt::Key_8, 0x09, 28},
    {Qt::Key_9, 0x0a, 25},
    {Qt::Key_0, 0x0b, 29},
    {Qt::Key_Minus, 0x0c, 27},
    {Qt::Key_Equal, 0x0d, 24},
    {Qt::Key_Backspace, 0x0e, 51},
    {Qt::Key_Tab, 0x0f, 48},
    {Qt::Key_Q, 0x10, 12},
    {Qt::Key_W, 0x11, 13},
    {Qt::Key_E, 0x12, 14},
    {Qt::Key_R, 0x13, 15},
    {Qt::Key_T, 0x14, 17},
    {Qt::Key_Y, 0x15, 16},
    {Qt::Key_U, 0x16, 32},
    {Qt::Key_I, 0x17, 34},
    {Qt::Key_O, 0x18, 31},
    {Qt::Key_P, 0x19, 35},
    {Qt::Key_BracketLeft, 0x1a, 33},
    {Qt::Key_BracketRight, 0x1b, 30},
    {Qt::Key_Return, 0x1c, 36},
    {Qt::Key_Control, 0x1d, 55},
    {Qt::Key_A, 0x1e, 0},
    {Qt::Key_S, 0x1f, 1},
    {Qt::Key_D, 0x20, 2},
    {Qt::Key_F, 0x21, 3},
    {Qt::Key_G, 0x22, 5},
    {Qt::Key_H, 0x23, 4},
    {Qt::Key_J, 0x24, 38},
    {Qt::Key_K, 0x25, 40},
    {Qt::Key_L, 0x26, 37},
    {Qt::Key_Semicolon, 0x27, 41},
    {Qt::Key_Apostrophe, 0x28, 39},
    {Qt::Key_QuoteLeft, 0x29, 50},
    {Qt::Key_Shift, 0x2a, 56},
    {Qt::Key_Backslash, 0x2b, 42},
    {Qt::Key_Z, 0x2c, 6},
    {Qt::Key_X, 0x2d, 7},
    {Qt::Key_C, 0x2e, 8},
    {Qt::Key_V, 0x2f, 9},
    {Qt::Key_B, 0x30, 11},
    {Qt::Key_N, 0x31, 45},
    {Qt::Key_M, 0x32, 46},
    {Qt::Key_Comma, 0x33, 43},
    {Qt::Key_Period, 0x34, 47},
    {Qt::Key_Slash, 0x35, 44},
    {Qt::Key_Shift, 0x36, 60},
    {Qt::Key_Alt, 0x38, 58},
    {Qt::Key_Space, 0x39, 49},
    {Qt::Key_CapsLock, 0x3a, missing},
    {Qt::Key_F1, 0x3b, 122},
    {Qt::Key_F2, 0x3c, 120},
    {Qt::Key_F3, 0x3d, 99},
    {Qt::Key_F4, 0x3e, 118},
    {Qt::Key_F5, 0x3f, 96},
    {Qt::Key_F6, 0x40, 97},
    {Qt::Key_F7, 0x41, 98},
    {Qt::Key_F8, 0x42, 100},
    {Qt::Key_F9, 0x43, 101},
    {Qt::Key_F10, 0x44, 109},
    {Qt::Key_Pause, 0x45, missing},
    {Qt::Key_ScrollLock, 0x46, missing},
    {Qt::Key_F11, 0x57, 103},
    {Qt::Key_F12, 0x58, 111},
    {Qt::Key_F13, 0x64, 105},
    {Qt::Key_F14, 0x65, 107},
    {Qt::Key_F15, 0x66, 113},
    {Qt::Key_F16, 0x67, 106},
    {Qt::Key_F17, 0x68, 64},
    {Qt::Key_F18, 0x69, 79},
    {Qt::Key_F19, 0x6a, 80},
    {Qt::Key_F20, 0x6b, 90},
    {Qt::Key_F21, 0x6c, missing},
    {Qt::Key_F22, 0x6d, missing},
    {Qt::Key_F23, 0x6e, missing},
    {Qt::Key_F24, 0x76, missing},
    {Qt::Key_Control, 0xe01d, 54},
    {Qt::Key_Print, 0xe037, missing},
    {Qt::Key_Alt, 0xe038, 61},
    {Qt::Key_NumLock, 0xe045, missing},
    {Qt::Key_Home, 0xe047, 115},
    {Qt::Key_Up, 0xe048, 126},
    {Qt::Key_PageUp, 0xe049, 116},
    {Qt::Key_Left, 0xe04b, 123},
    {Qt::Key_Right, 0xe04d, 124},
    {Qt::Key_End, 0xe04f, 119},
    {Qt::Key_Down, 0xe050, 125},
    {Qt::Key_PageDown, 0xe051, 121},
    {Qt::Key_Insert, 0xe052, 114},
    {Qt::Key_Delete, 0xe053, 117},
    {Qt::Key_Meta, 0xe05b, 59},
    {Qt::Key_Meta, 0xe05c, 62},
    {Qt::Key_Menu, 0xe05d, missing},
    {Qt::Key_Asterisk, 0x37, 67, true},
    {Qt::Key_7, 0x47, 89, true},
    {Qt::Key_8, 0x48, 91, true},
    {Qt::Key_9, 0x49, 92, true},
    {Qt::Key_Minus, 0x4a, 78, true},
    {Qt::Key_4, 0x4b, 86, true},
    {Qt::Key_5, 0x4c, 87, true},
    {Qt::Key_6, 0x4d, 88, true},
    {Qt::Key_Plus, 0x4e, 69, true},
    {Qt::Key_1, 0x4f, 83, true},
    {Qt::Key_2, 0x50, 84, true},
    {Qt::Key_3, 0x51, 85, true},
    {Qt::Key_0, 0x52, 82, true},
    {Qt::Key_Period, 0x53, 65, true},
    {Qt::Key_Equal, 0x59, 81, true},
    {Qt::Key_Enter, 0xe01c, 76, true},
    {Qt::Key_Slash, 0xe035, 75, true},
    {Qt::Key_Clear, missing, 71, true},
};

constexpr size_t indexForCode(quint32 code) {
    return (code & 0x7f) | (code > 0xff ? 0x80 : 0);
}

template <ShortcutPlatform System>
constexpr auto byCode = [] {
    std::array<const Position*, 256> index{};
    for (const auto& position : positions) {
        const auto code = position.code(System);
        if (code == missing)
            continue;
        auto& slot = index[indexForCode(code)];
        if (slot)
            throw "duplicate physical key";
        slot = &position;
    }
    return index;
}();

const Position* lookup(ShortcutPlatform system, quint32 code) {
    if (!validCode(system, code))
        return nullptr;
    const auto index = indexForCode(code);
    return system == ShortcutPlatform::Windows ? byCode<ShortcutPlatform::Windows>[index]
                                               : byCode<ShortcutPlatform::MacOS>[index];
}

Qt::Key keypadKey(Qt::Key key) {
    // Aliases emitted with Num Lock off or with a decimal comma.
    switch (key) {
    case Qt::Key_Insert:
        return Qt::Key_0;
    case Qt::Key_End:
        return Qt::Key_1;
    case Qt::Key_Down:
        return Qt::Key_2;
    case Qt::Key_PageDown:
        return Qt::Key_3;
    case Qt::Key_Left:
        return Qt::Key_4;
    case Qt::Key_Right:
        return Qt::Key_6;
    case Qt::Key_Home:
        return Qt::Key_7;
    case Qt::Key_Up:
        return Qt::Key_8;
    case Qt::Key_PageUp:
        return Qt::Key_9;
    case Qt::Key_Delete:
    case Qt::Key_Comma:
        return Qt::Key_Period;
    case Qt::Key_Return:
        return Qt::Key_Enter;
    default:
        return key;
    }
}

Qt::Key baseKey(Qt::Key key, ShortcutPolicy policy) {
    constexpr auto shifted = R"(!@#$%^&*()_+{}|:"<>?~)";
    constexpr auto plain = R"(1234567890-=[]\;',./`)";
    // Native registration only aliases shifted punctuation. In-app commands
    // can also name a number-row position by its shifted US symbol.
    for (int i = policy == ShortcutPolicy::Application ? 0 : 10; shifted[i]; ++i)
        if (key == shifted[i])
            return static_cast<Qt::Key>(plain[i]);
    return key;
}

} // namespace

bool validCode(ShortcutPlatform system, quint32 code) {
    if (system == ShortcutPlatform::MacOS)
        return code <= 127;
    return (code & 0xff) > 0 && (code & 0xff) < 0x80 &&
           ((code & ~0xffU) == 0 || (code & ~0xffU) == 0xe000);
}

quint32 normalizeCode(ShortcutPlatform system, quint32 code, ShortcutPolicy policy) {
    if (policy == ShortcutPolicy::Native)
        return code;
    if (system == ShortcutPlatform::Windows)
        return code == 0xe01c ? 0x1c : code;
    return code == 76 ? 36 : code;
}

std::optional<quint32> eventCode(const QKeyEvent& event, ShortcutPolicy policy) {
#ifdef Q_OS_MACOS
    // Cocoa's A key is zero. An all-zero synthetic event has no physical identity.
    if (!event.nativeVirtualKey() && !event.nativeScanCode() && !event.nativeModifiers() &&
        !(event.spontaneous() && QGuiApplication::platformName() == QStringLiteral("cocoa")))
        return std::nullopt;
    const auto code = event.nativeVirtualKey();
#else
    const auto code = event.nativeScanCode();
#endif
    if (!validCode(platform, code))
        return std::nullopt;
    return normalizeCode(platform, code, policy);
}

std::optional<quint32> bindingCode(const ShortcutBinding& binding, QKeyCombination combination,
                                   ShortcutPlatform system, ShortcutPolicy policy) {
    const auto saved = binding.physicalKeys.constFind(system);
    if (saved != binding.physicalKeys.cend() && validCode(system, *saved))
        return normalizeCode(system, *saved, policy);

    if (policy == ShortcutPolicy::Application && !binding.physicalKeys.isEmpty()) {
        // Project a known foreign position without changing the saved binding. An
        // unknown position remains dormant until the originating platform loads it.
        const auto other = system == ShortcutPlatform::Windows ? ShortcutPlatform::MacOS
                                                               : ShortcutPlatform::Windows;
        const auto foreign = binding.physicalKeys.constFind(other);
        if (foreign != binding.physicalKeys.cend() && validCode(other, *foreign)) {
            const auto* position = lookup(other, *foreign);
            if (!position || position->code(system) == missing)
                return std::nullopt;
            return normalizeCode(system, position->code(system), policy);
        }
    }

    const bool keypad = combination.keyboardModifiers().testFlag(Qt::KeypadModifier);
    auto key = combination.key();
    if (keypad) {
        key = keypadKey(key);
        if (key == Qt::Key_Clear && system == ShortcutPlatform::Windows)
            key = Qt::Key_5;
    } else {
        if (key == Qt::Key_Backtab)
            key = Qt::Key_Tab;
        if (key == Qt::Key_Enter)
            key = Qt::Key_Return;
        if (key == Qt::Key_Help && system == ShortcutPlatform::MacOS)
            key = Qt::Key_Insert;
        key = baseKey(key, policy);
    }
    for (const auto& position : positions) {
        if (position.key == key && position.keypad == keypad && position.code(system) != missing)
            return normalizeCode(system, position.code(system), policy);
    }
    return std::nullopt;
}

Qt::Key keyForCode(quint32 code) {
    const auto* position = lookup(platform, code);
    return position ? position->key : Qt::Key_unknown;
}

bool isKeypad(quint32 code) {
    const auto* position = lookup(platform, code);
    return position && position->keypad;
}
} // namespace snow_shot::shortcuts::keyboard
