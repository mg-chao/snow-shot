#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLEPRESETS_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLEPRESETS_H

#include "screenshottoolpalettebuttons.h"

#include <QColor>
#include <QVector>

namespace snow_shot::presentation::style_presets {

// Stroke color palette shared by the shape, line, free-draw and arrow stroke
// editors. Values come from the customizable screenshot stroke presets.
[[nodiscard]] QVector<QColor> strokeColors();

// Customizable fill color palette shared by the shape fill editor.
[[nodiscard]] QVector<QColor> shapeFillColors();

// Customizable palette shared by the rectangle, brush and text annotation highlights.
[[nodiscard]] QVector<QColor> highlightColors();

// Color palette shared by the text, serial number, watermark and spotlight editors.
[[nodiscard]] QVector<QColor> textColors();

// Fill color palette shared by the text and serial number fill editors. The
// values come from the customizable screenshot fill presets.
[[nodiscard]] QVector<QColor> textFillColors();

// Match the equality used by the style setters, including fractional values after a resize.
[[nodiscard]] inline bool matchesValue(int preset, double current) {
    return qFuzzyCompare(preset + 1.0, current + 1.0);
}

// Summary clicks advance numerically, even when slots are repeated or out of order.
[[nodiscard]] int nextValue(const QVector<int>& values, double current);

// Shared tooltip pattern for an S/M/L/XL preset: "<pattern> S (30px)".
[[nodiscard]] ScreenshotToolPaletteTranslationText sizePresetTooltip(const char* pattern, int index,
                                                                     double value);

} // namespace snow_shot::presentation::style_presets

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLEPRESETS_H
