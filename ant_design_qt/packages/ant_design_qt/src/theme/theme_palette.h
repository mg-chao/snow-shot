#pragma once

#include "theme_types.h"

#include <QPalette>

namespace adqt::theme {

QPalette buildPalette(const ThemeSemanticPalette& semantic, const QPalette& basePalette);

}  // namespace adqt::theme
