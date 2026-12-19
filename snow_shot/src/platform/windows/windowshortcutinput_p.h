// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractNativeEventFilter>
#include <QHash>
#include <QList>
#include <QObject>
#include <functional>
#include <optional>

class QKeyEvent;

namespace snow_shot::platform::windows {
class WindowShortcutInput final : public QObject, public QAbstractNativeEventFilter {
  public:
    explicit WindowShortcutInput(std::function<void(quint32)> released);
    [[nodiscard]] std::optional<bool> pressRepeat(const QKeyEvent& event) const;

  private:
    bool nativeEventFilter(const QByteArray& type, void* message, qintptr*) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

    struct Press {
        quint32 scan;
        quint32 virtualKey;
        quint32 timestamp;
        bool repeat;
        [[nodiscard]] bool matches(const QKeyEvent& event) const;
    };
    std::function<void(quint32)> m_released;
    QList<Press> m_pending;
    std::optional<Press> m_current;
    // Virtual key to scan code for input forwarded outside Qt's native dispatcher.
    // Zero marks a release delivered with a different virtual key.
    QHash<quint32, quint32> m_forwardedScans;
};
} // namespace snow_shot::platform::windows
