// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "widgets/scroll_area.h"

namespace snow_shot::presentation::styles {

inline constexpr int kImageFormContentWidth = 328;
// Leave room for control outlines on the left and the expanded overlay scrollbar on the right.
inline constexpr QMargins kImageFormMargins{8, 0, 20, 0};
inline constexpr int kImageFormPanelWidth =
    kImageFormContentWidth + kImageFormMargins.left() + kImageFormMargins.right();

inline void configureImageFormScrollArea(adqt::widgets::AdScrollArea& scroll, QWidget& form) {
    scroll.setFixedWidth(kImageFormPanelWidth);
    scroll.setWidgetResizable(true);
    scroll.viewport()->setAutoFillBackground(false);
    form.setContentsMargins(kImageFormMargins);
    scroll.setContentWidget(&form);
    // QScrollArea::setWidget enables background filling on the content widget.
    form.setAutoFillBackground(false);
}

} // namespace snow_shot::presentation::styles
