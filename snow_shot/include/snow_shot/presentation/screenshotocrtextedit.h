// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QChar>
#include <QStringView>
#include <QVector>

namespace snow_shot {
enum class OcrCaseConversion { Lowercase, Uppercase, TitleCase };
// OCR lines use the original offsets. QTextCursor already counts CRLF as one position.
enum class OcrSourceCoordinates { Original, PlainText };
} // namespace snow_shot

struct ScreenshotOcrTextRange {
    int start = 0;
    int length = 0;

    [[nodiscard]] bool empty() const {
        return length <= 0;
    }
};

// UTF-16 coordinates in one document. Ranges are ordered, disjoint and nonempty.
// An empty selection explicitly targets the whole document.
struct ScreenshotOcrTextSelection {
    QVector<ScreenshotOcrTextRange> ranges;
    bool reversed = false;

    [[nodiscard]] bool validFor(QStringView text) const {
        const auto splitsPair = [text](int offset) {
            return offset > 0 && offset < text.size() && text.at(offset).isLowSurrogate() &&
                   text.at(offset - 1).isHighSurrogate();
        };
        int end = 0;
        for (const auto range : ranges) {
            if (range.start < end || range.empty() || range.length > text.size() - range.start)
                return false;
            end = range.start + range.length;
            if (splitsPair(range.start) || splitsPair(end))
                return false;
        }
        return true;
    }
};

// One source slice in reading order, with the separator chosen by paragraph grouping.
// Offsets refer to the immutable, newline-separated recognition result.
struct ScreenshotOcrTextSlice {
    int start;
    int length;
    QChar separator;
};
