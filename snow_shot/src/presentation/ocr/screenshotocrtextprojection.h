// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotocrtexttransform.h"

#include <memory>
#include <optional>

namespace snow_shot::presentation {

// The recognition result uses raw UTF-16 offsets. The editor uses Qt plain text,
// where CRLF occupies one position and nonbreaking spaces become ordinary spaces.
// History shares this immutable mapping even when the original is refreshed.
class OcrTextSource {
  public:
    OcrTextSource(QString text, bool preserveSource);
    [[nodiscard]] int editorPosition(int position) const;
    [[nodiscard]] QString editorText(QString text) const;

    bool preserveSource;
    QString original;
    QString normalized;

  private:
    QVector<int> foldedReturns;
};

// Maps immutable OCR offsets to an editable baseline, then to the visible draft.
// Case edits change the baseline. Line layout and punctuation only affect the draft.
// A null source means a manual edit has invalidated the OCR coordinates.
class OcrTextProjection {
  public:
    std::shared_ptr<const OcrTextSource> source;
    QString formatting;
    QString punctuation;
    QVector<ScreenshotOcrTextSlice> paragraphs;

    [[nodiscard]] QString render(const QString& baseline) const;
    [[nodiscard]] std::optional<ScreenshotOcrTextSelection>
    mapSelection(const QString& baseline, const ScreenshotOcrTextSelection& selection,
                 OcrSourceCoordinates coordinates) const;
    [[nodiscard]] QString applyCase(const QString& original, const QString& draft,
                                    const OcrCaseResult& result);

  private:
    struct Span {
        int baselineStart;
        int draftStart;
        int length;
        QChar separator;
    };
    [[nodiscard]] int baselinePosition(int position, OcrSourceCoordinates coordinates) const;
    [[nodiscard]] QVector<Span> spans(const QString& baseline) const;
    OcrTextExpansions expansions;
};

} // namespace snow_shot::presentation
