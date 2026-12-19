#pragma once

#include "snow_shot/shortcuts/shortcutresolver.h"
#include <QKeyEvent>

// Simulate hardware input explicitly. Production dispatch does not infer a
// physical position from a synthetic event's logical character.
class PhysicalKeyEvent : public QKeyEvent {
  public:
    using QKeyEvent::QKeyEvent;
    PhysicalKeyEvent(QEvent::Type type, int key, Qt::KeyboardModifiers modifiers,
                     const QString& text = {}, bool repeat = false, ushort count = 1)
        : QKeyEvent(type, key, modifiers, scanCode(key, modifiers), virtualKey(key, modifiers), 0,
                    text, repeat, count) {}

  private:
    static quint32 scanCode(int key, Qt::KeyboardModifiers modifiers) {
#ifdef Q_OS_WIN
        switch (key) {
        case Qt::Key_Shift:
            return 0x2a;
        case Qt::Key_Control:
            return 0x1d;
        case Qt::Key_Meta:
            return 0xe05b;
        case Qt::Key_Alt:
            return 0x38;
        case Qt::Key_AltGr:
            return 0xe038;
        case Qt::Key_Enter:
            return 0xe01c;
        case Qt::Key_Backtab:
            return 0x0f;
        default:
            break;
        }
        const auto text = QKeySequence(QKeyCombination(modifiers, static_cast<Qt::Key>(key)))
                              .toString(QKeySequence::PortableText);
        return snow_shot::shortcuts::effectiveIdentity(
                   {text}, snow_shot::shortcuts::ShortcutPolicy::Application)
            .physicalKey.value_or(0);
#else
        Q_UNUSED(key);
        Q_UNUSED(modifiers);
        return 1; // Distinguish macOS A (virtual key zero) from a character-only event.
#endif
    }

    static quint32 virtualKey(int key, Qt::KeyboardModifiers modifiers) {
#ifdef Q_OS_MACOS
        switch (key) {
        case Qt::Key_Shift:
            return 56;
        case Qt::Key_Control:
            return 55;
        case Qt::Key_Meta:
            return 59;
        case Qt::Key_Alt:
            return 58;
        default:
            break;
        }
        const auto binding = snow_shot::shortcuts::bindingFromPortableText(
            QKeySequence(QKeyCombination(modifiers, static_cast<Qt::Key>(key)))
                .toString(QKeySequence::PortableText));
        return snow_shot::shortcuts::macVirtualKeyForBinding(binding).value_or(128);
#else
        Q_UNUSED(key);
        Q_UNUSED(modifiers);
        return 0;
#endif
    }
};
