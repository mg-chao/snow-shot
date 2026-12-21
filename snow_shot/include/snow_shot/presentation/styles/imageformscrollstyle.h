// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "widgets/form.h"
#include "widgets/scroll_area.h"

namespace snow_shot::presentation::styles {

inline constexpr int kImageFormContentWidth = 328;
// Leave room for control outlines on the left and the expanded overlay scrollbar on the right.
inline constexpr QMargins kImageFormMargins{8, 0, 20, 0};
inline constexpr int kImageFormPanelWidth =
    kImageFormContentWidth + kImageFormMargins.left() + kImageFormMargins.right();

inline void configureImageFormScrollArea(adqt::widgets::AdScrollArea& scroll,
                                         adqt::widgets::AdForm& form) {
    using adqt::widgets::AdForm;
    form.setFormLayout(AdForm::FormLayout::Vertical);
    form.setLabelAlign(AdForm::LabelAlign::Left);
    form.setColon(false);
    form.setRequiredMark(AdForm::RequiredMark::Hidden);
    form.setContentsMargins(kImageFormMargins);

    scroll.setFixedWidth(kImageFormPanelWidth);
    // Let AdScrollArea fit the width and keep the form's natural height. AdForm rebuilds its
    // layout when fields are added, so alignment on that layout would be lost.
    scroll.setWidgetResizable(false);
    scroll.setFitToWidth(true);
    scroll.viewport()->setAutoFillBackground(false);
    scroll.setContentWidget(&form);
    // QScrollArea::setWidget enables background filling on the content widget.
    form.setAutoFillBackground(false);
}

} // namespace snow_shot::presentation::styles
