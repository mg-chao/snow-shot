// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/canvaspreferences.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/drawingcursor.h"
#include "snow_draw_qt/snow_canvas_widget.h"

#include <QKeyEvent>

#include <algorithm>
#include <optional>
#include <string_view>

namespace snow_shot::presentation {
namespace {
namespace cursor = storage::drawing_cursor;

struct CursorMode {
    std::u16string_view id;
    SnowCanvasDrawingCursorMode mode;
};

constexpr CursorMode cursorModes[] = {
    {cursor::plain, SnowCanvasDrawingCursorMode::Plain},
    {cursor::strokePreview, SnowCanvasDrawingCursorMode::StrokePreview},
    {cursor::brushTipPreview, SnowCanvasDrawingCursorMode::BrushTipPreview},
};

constexpr std::optional<SnowCanvasDrawingCursorMode> canvasMode(std::u16string_view id) {
    for (const auto& entry : cursorModes) {
        if (entry.id == id)
            return entry.mode;
    }
    return std::nullopt;
}

static_assert(std::ranges::all_of(cursor::options,
                                  [](QStringView id) { return canvasMode(id).has_value(); }),
              "Every configured drawing cursor needs a canvas mode");

void bindDrawingSettings(SnowCanvasWidget& canvas, storage::ConfigurationStore& store) {
    const auto deleteKey = QStringLiteral("drawing/delete_text_after_cursor");
    const auto cursorKey = cursor::configurationKey();
    const auto apply = [&canvas, deleteKey, cursorKey](const QString& key,
                                                       const QJsonValue& value) {
        if (key == deleteKey) {
            canvas.setDeleteTextAfterCursor(value.toBool());
        } else if (key == cursorKey) {
            if (const auto mode = canvasMode(value.toString()))
                canvas.setDrawingCursorMode(*mode);
        }
    };
    apply(deleteKey, store.value(deleteKey));
    apply(cursorKey, store.value(cursorKey));
    QObject::connect(&store, &storage::ConfigurationStore::valueChanged, &canvas, apply);
}
} // namespace

void bindCanvasPreferences(SnowCanvasWidget& canvas) {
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
    if (applicationStorage.isInitialized())
        bindDrawingSettings(canvas, applicationStorage.configuration());

    // Install artwork after the saved mode so a plain cursor never renders a sample.
    configureCanvasCrosshairCursor(canvas);
}

} // namespace snow_shot::presentation
