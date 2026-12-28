#pragma once

#include "tooltip.h"

#include <QColor>
#include <QFont>
#include <QMargins>

namespace adqt::theme {
struct ResolvedTheme;
}

namespace adqt::widgets::detail {

struct TooltipMetrics {
  int popupMaximumWidth = 250;
  int popupMinimumHeight = 32;
  int borderRadius = 8;
  int borderWidth = 0;
  int arrowSize = 8;
  int popupOffset = 8;
  int shortcutHeight = 0;
  int shortcutGap = 0;
  int shortcutRowGap = 0;
  int shortcutPadding = 0;
  QMargins padding = QMargins(8, 4, 8, 4);
  QFont textFont;
};

struct TooltipVisualStyle {
  Qt::Alignment contentAlignment = Qt::AlignLeading | Qt::AlignTop;
  QColor surfaceBackground;
  QColor surfaceBorderColor;
  QColor contentColor;
  QColor arrowBackground;
  QColor arrowBorderColor;
  TooltipMetrics metrics;
};

enum class TooltipVariant { Standard, Toolbar, Shortcut };

struct TooltipStyleInput {
  TooltipVariant variant = TooltipVariant::Standard;
  bool disabled = false;
  bool rightToLeft = false;
  QFont baseFont;
  AdTooltip::ComponentTokens componentTokens;
  AdTooltip::SemanticStyles semanticStyles;
};

TooltipVisualStyle resolveTooltipVisualStyle(const TooltipStyleInput& input,
                                             const adqt::theme::ResolvedTheme& resolvedTheme);

}  // namespace adqt::widgets::detail
