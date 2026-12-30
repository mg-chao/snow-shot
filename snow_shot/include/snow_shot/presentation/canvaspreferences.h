// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

class SnowCanvasWidget;

namespace snow_shot::presentation {

// Bind once when a host takes ownership of a canvas. Connections follow the widget lifetime.
void bindCanvasPreferences(SnowCanvasWidget& canvas);

} // namespace snow_shot::presentation
