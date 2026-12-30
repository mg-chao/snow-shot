// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_draw_qt/snow_canvas_widget.h"

#include <QScopeGuard>
#include <cstdlib>
#include <iostream>

namespace canvas_preferences_test {

inline void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template <typename CreateHost> void exercise(CreateHost createHost) {
    const snow_shot::storage::DrawingSettings settings;
    const bool original = settings.deleteTextAfterCursor();
    const bool originalPreview = settings.cursorStrokePreview();
    const auto restore = qScopeGuard([&] {
        require(settings.setDeleteTextAfterCursor(original), "restore forward Delete preference");
        require(settings.setCursorStrokePreview(originalPreview), "restore cursor stroke preview");
    });
    require(settings.setDeleteTextAfterCursor(true), "enable forward Delete before host creation");
    require(settings.setCursorStrokePreview(false), "disable preview before host creation");
    createHost([&](SnowCanvasWidget& canvas) {
        canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
        require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate a drawing crosshair");
        const auto plain = snow_shot::presentation::crosshairCursor(canvas.devicePixelRatioF());
        require(canvas.cursor() == plain, "new host loads the saved plain crosshair");
        require(settings.setCursorStrokePreview(true) && canvas.cursor() != plain &&
                    canvas.cursor().shape() == Qt::BitmapCursor,
                "open host immediately shows the stroke preview");
        auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
        require(store.setValue(QStringLiteral("drawing/cursor_stroke_preview"), false,
                               snow_shot::storage::ConfigurationWriteOrigin::Remote) &&
                    canvas.cursor() == plain,
                "open host observes a remote change to the plain crosshair");
        require(canvas.deleteTextAfterCursor(),
                "new host loads the saved forward Delete preference");
        require(settings.setDeleteTextAfterCursor(false) && !canvas.deleteTextAfterCursor(),
                "open host observes forward Delete being disabled");
        require(settings.setDeleteTextAfterCursor(true) && canvas.deleteTextAfterCursor(),
                "open host observes forward Delete being enabled");
        require(canvas.resetEditingState() && canvas.deleteTextAfterCursor() &&
                    !canvas.cursorStrokePreviewEnabled(),
                "resetting editing state preserves both preferences");
    });
    require(settings.setDeleteTextAfterCursor(false) && settings.setCursorStrokePreview(true),
            "preference changes remain safe after the host and its connections are destroyed");
}

} // namespace canvas_preferences_test
