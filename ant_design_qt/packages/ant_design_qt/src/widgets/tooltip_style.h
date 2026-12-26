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
  QColor surfaceBackground;
  QColor surfaceBorderColor;
  QColor contentColor;
  QColor arrowBackground;
  QColor arrowBorderColor;
  TooltipMetrics metrics;
};

struct TooltipStyleInput {
  AdTooltip::Placement placement = AdTooltip::Placement::Top;
  bool visible = false;
  bool disabled = false;
  bool arrowVisible = true;
  bool hasShortcut = false;
  bool rightToLeft = false;
  QFont baseFont;
  AdTooltip::ComponentTokens componentTokens;
  AdTooltip::SemanticStyles semanticStyles;
};

TooltipVisualStyle resolveTooltipVisualStyle(const TooltipStyleInput& input,
                                             const adqt::theme::ResolvedTheme& resolvedTheme);

}  // namespace adqt::widgets::detail
