// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "widgets/modal.h"

#include <QToolButton>

inline QToolButton* requireWindowPin(adqt::widgets::AdModal* modal, bool pinned,
                                     void (*require)(bool, const char*)) {
    require(modal && modal->isOpen() && modal->contentWidget(), "the tool window is open");
    auto* surface = modal->contentWidget()->window();
    auto* pin = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-always-on-top"));
    require(pin && pin->isVisible() && pin->isChecked() == pinned &&
                modal->windowAlwaysOnTop() == pinned &&
                surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint) == pinned,
            "the pin button, modal, and window flags match the expected stacking state");
    return pin;
}
