// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Numeric values are also used by edition checks and recognition session callbacks.
enum class ScreenshotRecognitionMode {
    Text = 0,
    Table = 1,
    Qr = 2,
    Markdown = 3,
    Html = 4,
    Latex = 5,
    Document = 6
};
