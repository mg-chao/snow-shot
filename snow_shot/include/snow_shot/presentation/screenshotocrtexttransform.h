#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTTRANSFORM_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTTRANSFORM_H

#include "snow_shot/presentation/screenshotocrtextedit.h"

#include <QString>
#include <span>

class ScreenshotOcrPresentation;

namespace snow_shot::presentation {

QString originalOcrText(const ScreenshotOcrPresentation& presentation);
// Sorted input boundaries, one per additional UTF-16 unit. Empty for length-preserving edits.
struct OcrTextExpansions {
    QVector<int> boundaries;
    [[nodiscard]] int mapPosition(int position) const;
    void compose(const QVector<int>& next);
};

struct OcrCaseResult {
    QString text;
    OcrTextExpansions expansions;
};

[[nodiscard]] OcrCaseResult convertOcrTextCase(const QString& text, OcrCaseConversion conversion,
                                               std::span<const ScreenshotOcrTextRange> ranges = {});
QString removeOcrLineBreaks(const QString& text);
QString convertOcrPunctuation(const QString& text, bool fullWidth);
QString applyOcrTextTransforms(const QString& text, const QString& formatting,
                               const QString& punctuation);
QString applyOcrTextTransforms(const ScreenshotOcrPresentation& presentation,
                               const QString& formatting, const QString& punctuation);

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTTRANSFORM_H
