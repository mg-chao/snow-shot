#pragma once

#include "snow_shot/presentation/windowshortcutmanager.h"
#include <QWidget>
#include <utility>

namespace snow_shot::presentation {
#ifdef Q_OS_MACOS
inline constexpr auto kRecordingShortcutProperty = "snowShotRecordingShortcut";

inline WindowShortcutManager::Binding standardCloseBinding(QString id) {
    WindowShortcutManager::Binding binding;
    binding.id = std::move(id);
    binding.shortcuts = snow_shot::shortcuts::standardShortcuts(QKeySequence::Close);
    // Qt includes Command+F4 alongside Command+W. Either may be configured locally.
    binding.onlyIfUnbound = true;
    return binding;
}

// Share the session manager so local commands and Close compete in the same scope.
template <typename Close>
void addWindowCloseShortcut(WindowShortcutManager& manager, QWidget* window, Close close) {
    auto binding = standardCloseBinding(QStringLiteral("snowShotWindowCloseShortcut"));
    binding.canActivate = [window](const auto& context) {
        // Session shortcuts also reach owned dialogs/tool windows. Closing is
        // local to this surface, just like Qt::WindowShortcut.
        const auto* receiver = qobject_cast<QWidget*>(context.receiver);
        return receiver != nullptr && receiver->window() == window->window() &&
               !receiver->property(kRecordingShortcutProperty).toBool();
    };
    binding.activate = [close = std::move(close)](const auto&) mutable {
        close();
        return true;
    };
    static_cast<void>(manager.addBinding(window, std::move(binding)));
}
#endif

// Standalone surfaces can reuse their window across presentations. Install just once.
template <typename Close> void installWindowCloseShortcut(QWidget* window, Close close) {
#ifdef Q_OS_MACOS
    const auto name = QStringLiteral("snowShotWindowCloseShortcut");
    if (window->findChild<QObject*>(name, Qt::FindDirectChildrenOnly))
        return;
    auto* manager = new WindowShortcutManager(window);
    manager->setObjectName(name);
    manager->addScopeWindow(window);
    addWindowCloseShortcut(*manager, window, std::move(close));
#else
    Q_UNUSED(window);
    Q_UNUSED(close);
#endif
}
} // namespace snow_shot::presentation
