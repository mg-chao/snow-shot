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
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto cursorKey = QStringLiteral("drawing/crosshair_cursor_type");
    const auto originalType = store.value(cursorKey);
    const auto restore = qScopeGuard([&] {
        require(settings.setDeleteTextAfterCursor(original), "restore forward Delete preference");
        require(store.setValue(cursorKey, originalType), "restore crosshair cursor type");
    });
    require(settings.setDeleteTextAfterCursor(true), "enable forward Delete before host creation");
    require(store.setValue(cursorKey, QStringLiteral("plain")), "start with a plain cursor");
    createHost([&](SnowCanvasWidget& canvas) {
        canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
        require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate a drawing crosshair");
        const auto plain = snow_shot::presentation::crosshairCursor(canvas.devicePixelRatioF());
        require(canvas.drawingCursorMode() == SnowCanvasDrawingCursorMode::Plain &&
                    canvas.cursor() == plain,
                "new host loads the saved plain crosshair");
        require(store.setValue(cursorKey, QStringLiteral("stroke_preview")) &&
                    canvas.drawingCursorMode() == SnowCanvasDrawingCursorMode::StrokePreview &&
                    canvas.cursor() != plain && canvas.cursor().shape() == Qt::BitmapCursor,
                "open host immediately shows the stroke preview");
        const auto sample = canvas.cursor();
        require(store.setValue(cursorKey, QStringLiteral("brush_tip_preview"),
                               snow_shot::storage::ConfigurationWriteOrigin::Remote) &&
                    canvas.drawingCursorMode() == SnowCanvasDrawingCursorMode::BrushTipPreview &&
                    canvas.cursor().shape() == Qt::BitmapCursor && canvas.cursor() != plain &&
                    canvas.cursor() != sample && canvas.canvasTool() == SnowCanvasTool::Shape,
                "open host immediately shows a remotely selected brush tip without changing tools");
        require(canvas.deleteTextAfterCursor(),
                "new host loads the saved forward Delete preference");
        require(settings.setDeleteTextAfterCursor(false) && !canvas.deleteTextAfterCursor(),
                "open host observes forward Delete being disabled");
        require(settings.setDeleteTextAfterCursor(true) && canvas.deleteTextAfterCursor(),
                "open host observes forward Delete being enabled");
        require(canvas.resetEditingState() && canvas.deleteTextAfterCursor() &&
                    canvas.drawingCursorMode() == SnowCanvasDrawingCursorMode::BrushTipPreview,
                "resetting editing state preserves both preferences");
        require(store.setValue(cursorKey, store.defaultValue(cursorKey),
                               snow_shot::storage::ConfigurationWriteOrigin::Reset) &&
                    canvas.drawingCursorMode() == SnowCanvasDrawingCursorMode::StrokePreview,
                "resetting the setting restores the default mode on an open host");
    });
    require(settings.setDeleteTextAfterCursor(false) &&
                store.setValue(cursorKey, QStringLiteral("plain")),
            "preference changes remain safe after the host and its connections are destroyed");
}

} // namespace canvas_preferences_test
