#include "screenshottoolpalettestylepresets.h"

#include "snow_shot/presentation/components/drawingpreseticons.h"
#include "snow_shot/storage/settingsadapters.h"

#include <algorithm>
#include <optional>

namespace snow_shot::presentation::style_presets {

QVector<QColor> strokeColors() {
    return snow_shot::storage::ScreenshotColorPresetSettings{}.strokeColors();
}

QVector<QColor> shapeFillColors() {
    return snow_shot::storage::ScreenshotColorPresetSettings{}.fillColors();
}

QVector<QColor> highlightColors() {
    return snow_shot::storage::ScreenshotColorPresetSettings{}.highlightColors();
}

QVector<QColor> textColors() {
    return strokeColors();
}

QVector<QColor> textFillColors() {
    return shapeFillColors();
}

int nextValue(const QVector<int>& values, double current) {
    Q_ASSERT(!values.isEmpty());
    int smallest = values.front();
    std::optional<int> next;
    for (int value : values) {
        smallest = std::min(smallest, value);
        if (value > current && !matchesValue(value, current) && (!next || value < *next))
            next = value;
    }
    return next.value_or(smallest);
}

ScreenshotToolPaletteTranslationText sizePresetTooltip(const char* pattern, int index,
                                                       double value) {
    return ScreenshotToolPaletteTranslationText(pattern)
        .arg(drawing_preset_icons::sizeGlyph(index).label)
        .arg(value, 0, 'g', 3);
}

} // namespace snow_shot::presentation::style_presets
