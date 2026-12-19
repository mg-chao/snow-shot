// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/shortcuts/shortcutresolver.h"

#include <functional>

namespace snow_shot::presentation {

// Query at focus handoff. Keys can change between the start of a global drag
// and the first keyboard event delivered to the screenshot overlay.
struct GlobalMouseDragKeys {
    std::function<Qt::KeyboardModifiers()> activationModifiers;
    std::function<bool(shortcuts::PhysicalKey)> keyDown;
};

} // namespace snow_shot::presentation
