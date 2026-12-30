// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/toolwindow.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/modalwindow.h"
#include "icon_renderer.h"

#include <QCursor>
#include <QGuiApplication>
#include <QScreen>

namespace snow_shot::presentation {
namespace {
using adqt::widgets::AdModal;

void fitImageToolWindow(AdModal& modal) {
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return;
    const auto available = screen->availableGeometry().size() - QSize(40, 40);
    modal.setWindowScreen(screen);
    modal.setWindowPreferredSize(QSize(1100, 660).boundedTo(available));
    modal.setWindowMinimumSize(QSize(900, 600).boundedTo(available));
}
} // namespace

AdModal* createToolWindow(QObject* lifetime, storage::ToolWindowKind kind) {
    auto* modal = modal_window::create(lifetime, nullptr, {.windowModality = Qt::NonModal});
    modal->setWindowResizable(true);
    modal->setWindowTaskbarVisible(true);
    modal->setWindowMinimizeButtonVisible(true);
    modal->setWindowAlwaysOnTopButtonVisible(true);

    // Restore before the surface is shown. Raising an open instance keeps its own state.
    QObject::connect(modal, &AdModal::aboutToOpen, modal, [modal, kind] {
        modal->setWindowAlwaysOnTop(storage::WindowMemorySettings{}.alwaysOnTop(kind));
    });
    QObject::connect(modal, &AdModal::windowAlwaysOnTopChanged, modal, [modal, kind](bool enabled) {
        if (modal->isOpen())
            storage::WindowMemorySettings{}.setAlwaysOnTop(kind, enabled);
    });

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (kind == storage::ToolWindowKind::StandaloneTranslation)
        return modal; // Translation restores its own geometry and uses the standard close policy.
#endif
    modal->setWindowMaximizeButtonVisible(true);
    modal->setWindowIcon(adqt::icons::makeIcon(icons::custom::app::ApplicationIcon()));
    modal->setClosePolicy(AdModal::ClosePolicy::Manual);
    QObject::connect(modal, &AdModal::aboutToOpen, modal, [modal] { fitImageToolWindow(*modal); });
    return modal;
}

} // namespace snow_shot::presentation
