// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_CANVASPREFERENCES_H
#define SNOW_SHOT_PRESENTATION_CANVASPREFERENCES_H

#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_draw_qt/snow_canvas_widget.h"

#include <QKeyEvent>

namespace snow_shot::presentation {

inline void bindCanvasPreferences(SnowCanvasWidget& canvas) {
    // The canvas resolves key() before passing the event to its text editor.
    canvas.setCommandKeyResolver([&canvas](const QKeyEvent& event) {
        if (canvas.hasActiveTextEditing())
            return static_cast<Qt::Key>(event.key());
        const auto key = shortcuts::commandKey(event);
        // Snow Shot owns configurable history. Do not let the drawing engine's
        // built-in Ctrl+Z / Ctrl+Shift+Z bypass a disabled or remapped command.
        if (key == Qt::Key_Z && event.modifiers().testFlag(Qt::ControlModifier))
            return Qt::Key_unknown;
        return key;
    });
    auto& applicationStorage = storage::ApplicationStorage::instance();
    if (!applicationStorage.isInitialized()) {
        return;
    }
    const storage::DrawingSettings settings;
    canvas.setDeleteTextAfterCursor(settings.deleteTextAfterCursor());
    canvas.setCursorStrokePreviewEnabled(settings.cursorStrokePreview());
    QObject::connect(&applicationStorage.configuration(),
                     &storage::ConfigurationStore::valueChanged, &canvas,
                     [&canvas](const QString& key, const QJsonValue& value) {
                         if (key == QStringLiteral("drawing/delete_text_after_cursor")) {
                             canvas.setDeleteTextAfterCursor(value.toBool());
                         } else if (key == QStringLiteral("drawing/cursor_stroke_preview")) {
                             canvas.setCursorStrokePreviewEnabled(value.toBool());
                         }
                     });
}

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_CANVASPREFERENCES_H
