// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/presentation/shortcutupdates.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QMap>
#include <QPointer>

#include <functional>
#include <utility>

namespace snow_shot::presentation {

// Canvas hosts share registration and priority order. A host that resolves extra
// commands alongside the canvas can supply and refresh the bindings as a unit.
class CanvasShortcuts final : public QObject {
    using Manager = WindowShortcutManager;
    using Context = Manager::ActivationContext;
    using Command = std::function<bool(const QString&)>;
    using Handles = QMap<QString, Manager::BindingHandle>;

  public:
    struct Actions {
        std::function<bool(const Context&)> enabled;
        Command history;
        Command toolEnabled;
        Command tool;
    };

    CanvasShortcuts(Manager& manager, QObject* owner, const Actions& actions)
        : CanvasShortcuts(manager, owner, actions, storage::canvasShortcutBindings()) {
        observeShortcutChanges(storage::ApplicationStorage::instance().configuration(), this,
                               shortcuts::isCanvasShortcut,
                               [this] { setShortcuts(storage::canvasShortcutBindings()); });
    }

    CanvasShortcuts(Manager& manager, QObject* owner, const Actions& actions,
                    const storage::CanvasShortcutBindings& bindings)
        : QObject(owner), m_manager(&manager) {
        const auto enabled = [allowed = actions.enabled](const Context& context) {
            return !Manager::focusAcceptsTextInput(context.focusWidget) && allowed(context);
        };
        for (auto it = bindings.history.cbegin(); it != bindings.history.cend(); ++it) {
            Manager::Binding binding;
            binding.id = QStringLiteral("canvas.history.") + it.key();
            const auto* action =
                shortcuts::localShortcut(shortcuts::LocalShortcutCategory::Annotation, it.key());
            binding.shortcuts = shortcuts::resolveShortcuts(it.value());
            binding.canActivate = enabled;
            binding.activate = [activate = actions.history, id = it.key()](const Context&) {
                return activate(id);
            };
            m_history.insert(it.key(), manager.addLocalBinding(this, action, std::move(binding)));
        }
        for (auto it = bindings.drawing.cbegin(); it != bindings.drawing.cend(); ++it) {
            Manager::Binding binding;
            binding.id = QStringLiteral("canvas.drawing.") + it.key();
            const auto* action =
                shortcuts::localShortcut(shortcuts::LocalShortcutCategory::Annotation, it.key());
            binding.shortcuts = shortcuts::resolveShortcuts(it.value());
            binding.canActivate = [enabled, available = actions.toolEnabled,
                                   id = it.key()](const Context& context) {
                return enabled(context) &&
                       (id != shortcuts::kCycleAnnotationToolOptions ||
                        !Manager::inputTargetsPopup(context)) &&
                       available(id);
            };
            binding.activate = [activate = actions.tool, id = it.key()](const Context&) {
                return activate(id);
            };
            m_drawing.insert(it.key(), manager.addLocalBinding(this, action, std::move(binding)));
        }
    }

    void setShortcuts(const storage::CanvasShortcutBindings& bindings) {
        if (!m_manager)
            return;
        const auto update = [this](const Handles& handles, const auto& values) {
            for (auto it = handles.cbegin(); it != handles.cend(); ++it)
                static_cast<void>(m_manager->setShortcuts(it.value(), values.value(it.key()),
                                                          Manager::Update::Refresh));
        };
        update(m_history, bindings.history);
        update(m_drawing, bindings.drawing);
    }

  private:
    QPointer<Manager> m_manager;
    Handles m_history;
    Handles m_drawing;
};

} // namespace snow_shot::presentation
