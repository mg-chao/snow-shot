// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFont>
#include <QImage>
#include <QPalette>
#include <QTextOption>

#include <functional>

// Translation editors contain plain text. Freeze the layout and colors on the GUI thread
// so a copy can rebuild the document after its editor has gone away.
struct ScreenshotTranslationDocumentStyle final {
    int width = 640; // Logical pixels for captures without an editor viewport.
    qreal devicePixelRatio = 1.0;
    QFont font;
    QTextOption textOption;
    qreal margin = 4.0;
    QPalette palette;
    QColor background;

    [[nodiscard]] static ScreenshotTranslationDocumentStyle applicationDefault();
    [[nodiscard]] QImage render(const QString& text,
                                const std::function<bool(qint64)>& reserveBytes = {}) const;
};
