// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "widgets/form.h"
#include "widgets/scroll_area.h"

#include <QCoreApplication>
#include <QEnterEvent>

inline void requireImageFormSpacing(QWidget& editor, const char* scrollName, const char* fieldName,
                                    void (*require)(bool, const char*)) {
    auto* scroll = editor.findChild<adqt::widgets::AdScrollArea*>(QString::fromLatin1(scrollName));
    auto* field = editor.findChild<QWidget*>(QString::fromLatin1(fieldName));
    require(scroll && field && scroll->viewport()->isAncestorOf(field) && field->isVisible(),
            "the settings panel exposes its form field in the scroll viewport");
    const auto* form = qobject_cast<adqt::widgets::AdForm*>(scroll->contentWidget());
    const auto* first = form ? form->items().value(0) : nullptr;
    require(first && first->isVisible() && first->y() == form->contentsRect().top(),
            "the first settings row must stay at the top when the panel has spare height");
    const QRect bounds(field->mapTo(scroll->viewport(), QPoint()), field->size());
    require(bounds.left() >= 8 && bounds.width() == 328 &&
                scroll->horizontalScrollBar()->maximum() == 0,
            "the form retains usable width and leaves room to paint the left control outline");

    auto* bar = scroll->overlayVerticalScrollBar();
    QEnterEvent enter{QPointF(), QPointF(), QPointF()};
    QCoreApplication::sendEvent(bar, &enter);
    require(bar->isExpanded() && bar->geometry().left() - bounds.right() - 1 >= 6,
            "the expanded vertical scrollbar leaves a gap beside the form controls");
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(bar, &leave);
}
