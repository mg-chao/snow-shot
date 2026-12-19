#include "snow_shot/shortcuts/shortcutdisplayservice.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "physicalkeyboard_p.h"

#include <QCoreApplication>
#include <QKeySequence>
#include <QMetaObject>
#include <QRegularExpression>

#include <iterator>

#ifdef Q_OS_MACOS
#include <Carbon/Carbon.h>
#elif defined(Q_OS_WIN)
#include <QAbstractNativeEventFilter>
#include <qt_windows.h>
#endif

namespace snow_shot::shortcuts {
namespace {

#ifdef Q_OS_MACOS
QString fallbackKeyText(const ShortcutBinding& binding) {
    const QKeySequence sequence =
        QKeySequence::fromString(binding.portableText, QKeySequence::PortableText);
    if (sequence.count() != 1) {
        return binding.portableText;
    }
    return QKeySequence(QKeyCombination(Qt::NoModifier, sequence[0].key()))
        .toString(QKeySequence::NativeText);
}

QString specialMacKeyLegend(quint32 keyCode) {
    const auto key = keyboard::keyForCode(keyCode);
    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return QStringLiteral("↩");
    case Qt::Key_Tab:
        return QStringLiteral("⇥");
    case Qt::Key_Space:
        return QStringLiteral("Space");
    case Qt::Key_Backspace:
        return QStringLiteral("⌫");
    case Qt::Key_Escape:
        return QStringLiteral("Esc");
    case Qt::Key_Insert:
        return QStringLiteral("Help");
    case Qt::Key_Home:
        return QStringLiteral("↖");
    case Qt::Key_PageUp:
        return QStringLiteral("⇞");
    case Qt::Key_Delete:
        return QStringLiteral("⌦");
    case Qt::Key_End:
        return QStringLiteral("↘");
    case Qt::Key_PageDown:
        return QStringLiteral("⇟");
    case Qt::Key_Left:
        return QStringLiteral("←");
    case Qt::Key_Right:
        return QStringLiteral("→");
    case Qt::Key_Down:
        return QStringLiteral("↓");
    case Qt::Key_Up:
        return QStringLiteral("↑");
    default:
        break;
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F20)
        return QStringLiteral("F%1").arg(key - Qt::Key_F1 + 1);
    return {};
}

QString translatedKeyLegend(quint32 keyCode) {
    const QString special = specialMacKeyLegend(keyCode);
    if (!special.isEmpty()) {
        return special;
    }

    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (source == nullptr) {
        source = TISCopyCurrentASCIICapableKeyboardLayoutInputSource();
    }
    if (source == nullptr) {
        return {};
    }
    const auto* layoutData =
        static_cast<CFDataRef>(TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
    if (layoutData == nullptr) {
        CFRelease(source);
        source = TISCopyCurrentASCIICapableKeyboardLayoutInputSource();
        if (source != nullptr) {
            layoutData = static_cast<CFDataRef>(
                TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
        }
    }
    if (source == nullptr || layoutData == nullptr) {
        if (source != nullptr) {
            CFRelease(source);
        }
        return {};
    }

    const auto* layout = reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(layoutData));
    UInt32 deadKeyState = 0;
    UniChar characters[8]{};
    UniCharCount length = 0;
    const OSStatus status =
        UCKeyTranslate(layout, static_cast<UInt16>(keyCode), kUCKeyActionDisplay, 0, LMGetKbdType(),
                       kUCKeyTranslateNoDeadKeysBit, &deadKeyState,
                       static_cast<UniCharCount>(std::size(characters)), &length, characters);
    CFRelease(source);
    if (status != noErr || length == 0) {
        return {};
    }
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(characters),
                              static_cast<qsizetype>(length))
        .toUpper();
}

QString nativeKeypadPrefix() {
    const QString keypadOne = QKeySequence(QKeyCombination(Qt::KeypadModifier, Qt::Key_1))
                                  .toString(QKeySequence::NativeText);
    const QString plainOne = QKeySequence(Qt::Key_1).toString(QKeySequence::NativeText);
    if (!plainOne.isEmpty() && keypadOne.endsWith(plainOne)) {
        return keypadOne.first(keypadOne.size() - plainOne.size());
    }
    return QStringLiteral("Num");
}
#elif defined(Q_OS_WIN)
QString translatedKeyLegend(quint32 scanCode) {
    const auto layout = GetKeyboardLayout(0);
    const UINT vk = MapVirtualKeyExW(scanCode, MAPVK_VSC_TO_VK_EX, layout);
    if (!vk || vk == VK_SPACE)
        return {};
    BYTE keyboard[256]{};
    WCHAR text[8]{};
    // Do not consume pending dead keys or update the keyboard's composition state.
    constexpr UINT preserveKeyboardState = 0x04;
    const int length =
        ToUnicodeEx(vk, scanCode & 0xff, keyboard, text, static_cast<int>(std::size(text)),
                    preserveKeyboardState, layout);
    if (length == 0)
        return {};
    const auto legend = QString::fromWCharArray(text, length < 0 ? 1 : length);
    if (!legend.front().isPrint() || legend.front().isSpace())
        return {};
    return legend.toUpper();
}
#endif

} // namespace

#ifdef Q_OS_WIN
class ShortcutDisplayService::Impl final : public QAbstractNativeEventFilter {
  public:
    explicit Impl(ShortcutDisplayService& owner) : q(owner) {
        if (auto* app = QCoreApplication::instance())
            app->installNativeEventFilter(this);
    }

    bool nativeEventFilter(const QByteArray& type, void* message, qintptr*) override {
        if (!message || type != QByteArrayLiteral("windows_generic_MSG"))
            return false;
        const auto id = static_cast<const MSG*>(message)->message;
        // Some input methods change profiles without WM_INPUTLANGCHANGE.
        if (id == WM_INPUTLANGCHANGE || id == WM_SETFOCUS || id == WM_IME_NOTIFY ||
            id == WM_KEYDOWN || id == WM_SYSKEYDOWN) {
            const auto layout = GetKeyboardLayout(0);
            if (layout != lastLayout) {
                lastLayout = layout;
                QMetaObject::invokeMethod(&q, &ShortcutDisplayService::refresh,
                                          Qt::QueuedConnection);
            }
        }
        return false;
    }

  private:
    ShortcutDisplayService& q;
    HKL lastLayout = GetKeyboardLayout(0);
};
#else
class ShortcutDisplayService::Impl {
  public:
#ifdef Q_OS_MACOS
    explicit Impl(ShortcutDisplayService& owner) : q(owner) {
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), this,
                                        inputSourceChanged,
                                        kTISNotifySelectedKeyboardInputSourceChanged, nullptr,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
    }

    ~Impl() {
        CFNotificationCenterRemoveObserver(CFNotificationCenterGetDistributedCenter(), this,
                                           kTISNotifySelectedKeyboardInputSourceChanged, nullptr);
    }

    static void inputSourceChanged(CFNotificationCenterRef, void* observer, CFStringRef,
                                   const void*, CFDictionaryRef) {
        auto* self = static_cast<Impl*>(observer);
        QMetaObject::invokeMethod(&self->q, &ShortcutDisplayService::refresh, Qt::QueuedConnection);
    }

    ShortcutDisplayService& q;
#else
    explicit Impl(ShortcutDisplayService&) {}
#endif
};
#endif

ShortcutDisplayService& ShortcutDisplayService::instance() {
    static ShortcutDisplayService service;
    return service;
}

ShortcutDisplayService::ShortcutDisplayService() : m_impl(std::make_unique<Impl>(*this)) {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    m_keyLegend = translatedKeyLegend;
#endif
}
ShortcutDisplayService::~ShortcutDisplayService() = default;

QString ShortcutDisplayService::modifierText(Qt::KeyboardModifiers modifiers) const {
#ifdef Q_OS_MACOS
    QString result;
    if (modifiers.testFlag(Qt::MetaModifier)) {
        result += QStringLiteral("⌃");
    }
    if (modifiers.testFlag(Qt::AltModifier)) {
        result += QStringLiteral("⌥");
    }
    if (modifiers.testFlag(Qt::ShiftModifier)) {
        result += QStringLiteral("⇧");
    }
    if (modifiers.testFlag(Qt::ControlModifier)) {
        result += QStringLiteral("⌘");
    }
    return result;
#else
    QStringList parts;
    if (modifiers.testFlag(Qt::MetaModifier)) {
#ifdef Q_OS_WIN
        parts.push_back(QStringLiteral("Win"));
#else
        parts.push_back(QStringLiteral("Meta"));
#endif
    }
    if (modifiers.testFlag(Qt::ControlModifier)) {
        parts.push_back(QStringLiteral("Ctrl"));
    }
    if (modifiers.testFlag(Qt::AltModifier)) {
        parts.push_back(QStringLiteral("Alt"));
    }
    if (modifiers.testFlag(Qt::ShiftModifier)) {
        parts.push_back(QStringLiteral("Shift"));
    }
    return parts.join(QStringLiteral("+"));
#endif
}

QString ShortcutDisplayService::text(const ShortcutBinding& binding, ShortcutPolicy policy,
                                     Purpose purpose) const {
    const ShortcutBinding canonical = canonicalBinding(binding, true, true, policy);
    if (canonical.portableText.isEmpty()) {
        return {};
    }
    const ShortcutIdentity identity = effectiveIdentity(canonical, policy);
    if (identity.key == Qt::Key_unknown) {
        if (purpose == Purpose::Settings)
            return QCoreApplication::translate("ShortcutDisplayService", "%1 (unavailable)")
                .arg(canonical.portableText);
        return {};
    }
#ifdef Q_OS_MACOS
    if (policy == ShortcutPolicy::Application && identity.physicalKey &&
        keyboard::keyForCode(*identity.physicalKey) == Qt::Key_Return) {
        return modifierText(identity.modifiers) +
               QCoreApplication::translate("ShortcutDisplayService", "Enter");
    }
    if (canonical.portableText == QStringLiteral("Shift")) {
        return modifierText(Qt::ShiftModifier);
    }
    if (canonical.portableText == QStringLiteral("Alt")) {
        return modifierText(Qt::AltModifier);
    }
    QString keyText;
    if (identity.physicalKey.has_value()) {
        keyText = m_keyLegend(*identity.physicalKey);
    }
    if (keyText.isEmpty()) {
        keyText = fallbackKeyText(canonical);
    }
    if (identity.physicalKey && keyboard::isKeypad(*identity.physicalKey)) {
        keyText.prepend(nativeKeypadPrefix());
    }
    const QString modifiers = modifierText(identity.modifiers);
    return modifiers + keyText;
#else
    if (canonical.portableText == QStringLiteral("Shift") ||
        canonical.portableText == QStringLiteral("Alt")) {
        return canonical.portableText;
    }
    // Render the key separately so Qt's "Meta" legend and modifier order do not
    // override our platform labels. A literal '+' is itself a valid main key.
    auto keypad = identity.modifiers & Qt::KeypadModifier;
    QString key;
    Qt::Key position = identity.key;
#ifdef Q_OS_WIN
    if (identity.physicalKey) {
        keypad = keyboard::isKeypad(*identity.physicalKey) ? Qt::KeypadModifier : Qt::NoModifier;
        position = keyboard::keyForCode(*identity.physicalKey);
        if (!keypad)
            key = m_keyLegend(*identity.physicalKey);
        if (position == Qt::Key_unknown)
            position = identity.key;
    }
#endif
    if (position == Qt::Key_Return || position == Qt::Key_Enter) {
        key = QCoreApplication::translate("ShortcutDisplayService", "Enter");
        if (keypad)
            key.prepend(QStringLiteral("Num+"));
    } else if (key.isEmpty()) {
        key = QKeySequence(QKeyCombination(keypad, position))
                  .toString(QKeySequence::NativeText)
                  .trimmed();
    }
    const QString modifiers = modifierText(identity.modifiers);
    return modifiers.isEmpty() ? key : modifiers + u'+' + key;
#endif
}

QString ShortcutDisplayService::text(const ShortcutBindingList& bindings, ShortcutPolicy policy,
                                     Purpose purpose) const {
    QStringList parts;
    parts.reserve(bindings.size());
    for (const ShortcutBinding& binding : bindings) {
        const QString display = text(binding, policy, purpose);
        if (!display.isEmpty()) {
            parts.push_back(display);
        }
    }
    return parts.join(QStringLiteral(" / "));
}

void ShortcutDisplayService::refresh() {
    emit displayChanged();
}

QString formatShortcutDisplayText(const ShortcutBinding& binding, ShortcutPolicy policy) {
    return ShortcutDisplayService::instance().text(binding, policy);
}

QString formatShortcutListDisplayText(const ShortcutBindingList& bindings, ShortcutPolicy policy) {
    return ShortcutDisplayService::instance().text(bindings, policy);
}

} // namespace snow_shot::shortcuts
