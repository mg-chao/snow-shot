// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/windowalwaysontop.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "widgets/modal.h"
#ifdef Q_OS_WIN
#include "../platform/windows/localwindowsurfaceowner.h"
#endif

#include <QPointer>
#include <QVarLengthArray>
#include <QWindow>

namespace snow_shot::presentation {
namespace {
std::optional<bool> toggleOwner(QWidget* widget) {
    if (!widget)
        return std::nullopt;

    auto* target = widget->window();
    QVarLengthArray<QWindow*, 4> visited;
    for (auto* surface = target->windowHandle(); surface && !visited.contains(surface);
         surface = surface->transientParent()) {
        visited.append(surface);
        auto* window = QWidget::find(surface->winId());
        if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(window))
            return pin->toggleAlwaysOnTop();
        // A floating toolbar acts on its owner. A separate dialog keeps its own stacking.
        if (window != target && target->windowType() != Qt::Tool)
            continue;
        QPointer modal = adqt::widgets::AdModal::fromWindow(window);
        if (modal && modal->windowAlwaysOnTopButtonVisible()) {
            const bool enabled = !modal->windowAlwaysOnTop();
            modal->setWindowAlwaysOnTop(enabled);
            return modal && modal->windowAlwaysOnTop() == enabled;
        }
    }
    return std::nullopt;
}
} // namespace

std::optional<bool> toggleLocalWindowAlwaysOnTop(WId id) {
#ifdef Q_OS_WIN
    // Even an expired binding owns its native surface until it is retired.
    if (const auto owner = LocalWindowSurfaceOwnerBinding::ownerForSurface(id))
        return toggleOwner(owner->data()).value_or(false);
#endif
    return toggleOwner(QWidget::find(id));
}

} // namespace snow_shot::presentation
