// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"

#include <QMultiHash>
#include <QPointer>
#include <functional>
#include <utility>

namespace snow_shot::presentation {
// One settings subscription per group of window commands. A single setting can
// drive several bindings with different priorities or activation conditions.
class ConfiguredWindowShortcuts final : public QObject {
  public:
    using Handle = WindowShortcutManager::BindingHandle;
    using Binding = WindowShortcutManager::Binding;

    ConfiguredWindowShortcuts(WindowShortcutManager& manager, QObject* owner,
                              storage::ShortcutHost host = storage::ShortcutHost::Configured)
        : QObject(owner), m_manager(&manager), m_host(host) {
        auto& app = storage::ApplicationStorage::instance();
        if (!app.isInitialized())
            static_cast<void>(app.initialize());
        m_store = &app.configuration();
        connect(m_store, &storage::ConfigurationStore::shortcutsChanged, this,
                [this](const QSet<QString>& keys) {
                    if (!m_manager || !m_store)
                        return;
                    for (const auto& key : keys) {
                        const auto [first, last] = std::as_const(m_handles).equal_range(key);
                        if (first == last)
                            continue;
                        const auto assignment = m_store->shortcutAssignment(key, m_host);
                        for (auto it = first; it != last; ++it)
                            static_cast<void>(
                                m_manager->setResolvedShortcuts(it.value(), assignment.resolved));
                    }
                });
    }

    Handle addScreenshot(const QString& id, Binding binding) {
        return add(QStringLiteral("screenshot_shortcuts/") + id, std::move(binding));
    }
    Handle addDrawing(const QString& id, Binding binding) {
        return add(QStringLiteral("drawing_shortcuts/") + id, std::move(binding));
    }

    // Every canvas uses the same undo/redo pair. Hosts decide when and how it runs.
    using Context = WindowShortcutManager::ActivationContext;
    using Guard = std::function<bool(const Context&)>;
    using Command = std::function<bool(const QString&)>;

    void addHistory(Guard allowed, Command activate) {
        for (const QString& action : {QStringLiteral("undo"), QStringLiteral("redo")}) {
            WindowShortcutManager::Binding binding;
            binding.id = QStringLiteral("canvas.history.") + action;
            binding.priority = WindowShortcutManager::StandardPriority::ScreenshotShortcut;
            binding.canActivate = [allowed](const Context& context) {
                return !WindowShortcutManager::focusAcceptsTextInput(context.focusWidget) &&
                       allowed(context);
            };
            binding.activate = [activate, action](const Context&) { return activate(action); };
            addScreenshot(action, std::move(binding));
        }
    }

  private:
    Handle add(const QString& key, Binding binding) {
        binding.shortcuts = m_store->shortcutAssignment(key, m_host).resolved;
        const auto handle = m_manager->addBinding(this, std::move(binding));
        m_handles.insert(key, handle);
        return handle;
    }

    QPointer<WindowShortcutManager> m_manager;
    QPointer<storage::ConfigurationStore> m_store;
    storage::ShortcutHost m_host;
    QMultiHash<QString, Handle> m_handles;
};
} // namespace snow_shot::presentation
