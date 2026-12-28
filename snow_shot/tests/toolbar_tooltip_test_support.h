#pragma once

#include "widgets/tooltip.h"
#include <QApplication>

namespace snow_shot::tests {

inline bool toolbarTooltipVisible(QWidget* target, const QString& text) {
    for (auto* tip : qApp->findChildren<adqt::widgets::AdTooltip*>()) {
        if (tip->isVisible() && tip->targetWidget() == target)
            return !tip->arrowVisible() && tip->shortcutText().isEmpty() && tip->text() == text;
    }
    return false;
}

// Use plain text so a shortcut badge cannot mask a missing toolbar style.
inline bool showsToolbarTooltip(QWidget* target) {
    if (!target || target->toolTip().isEmpty())
        return false;
    adqt::widgets::AdTooltip::showText(target, target->toolTip());
    return toolbarTooltipVisible(target, target->toolTip());
}

} // namespace snow_shot::tests
