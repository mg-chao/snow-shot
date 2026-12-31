// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotocrtextprojection.h"

#include <algorithm>
#include <utility>

namespace snow_shot::presentation {

OcrTextSource::OcrTextSource(QString text, bool preserve)
    : preserveSource(preserve), original(std::move(text)), normalized(editorText(original)) {
    // CRLF is the only normalization that changes the length. Keep the LF so
    // a CR at the end of an OCR line cannot absorb the next line's separator.
    if (original.size() == normalized.size())
        return;
    for (auto i = original.indexOf(u"\r\n"); i >= 0; i = original.indexOf(u"\r\n", i + 2))
        foldedReturns.append(static_cast<int>(i));
}

QString OcrTextSource::editorText(QString text) const {
    if (!preserveSource) {
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        text.replace(u'\r', u'\n');
        text.replace(QChar::ParagraphSeparator, u'\n');
        text.replace(QChar::LineSeparator, u'\n');
        text.replace(QChar::Nbsp, u' ');
    }
    return text;
}

int OcrTextSource::editorPosition(int position) const {
    const auto before = std::lower_bound(foldedReturns.cbegin(), foldedReturns.cend(), position);
    return position - static_cast<int>(before - foldedReturns.cbegin());
}

int OcrTextProjection::baselinePosition(int position, OcrSourceCoordinates coordinates) const {
    Q_ASSERT(source);
    if (coordinates == OcrSourceCoordinates::Original)
        position = source->editorPosition(position);
    return expansions.mapPosition(position);
}

// Spans describe exactly the text copied from the editable baseline into the draft.
// Removed newlines and hyphens have no span. Inserted separators have no source.
QVector<OcrTextProjection::Span> OcrTextProjection::spans(const QString& baseline) const {
    QVector<Span> result;
    int draft = 0;
    const auto append = [&](int start, int length, QChar separator = {}) {
        if (!separator.isNull())
            ++draft;
        result.append({start, draft, length, separator});
        draft += length;
    };
    if (!paragraphs.isEmpty()) {
        result.reserve(paragraphs.size());
        for (const auto slice : paragraphs) {
            const auto start = baselinePosition(slice.start, OcrSourceCoordinates::Original);
            const auto end =
                baselinePosition(slice.start + slice.length, OcrSourceCoordinates::Original);
            append(start, end - start, slice.separator);
        }
    } else if (formatting == u"remove") {
        int start = 0;
        for (auto end = baseline.indexOf(u'\n'); end >= 0; end = baseline.indexOf(u'\n', start)) {
            append(start, static_cast<int>(end) - start);
            start = static_cast<int>(end) + 1;
        }
        append(start, static_cast<int>(baseline.size()) - start);
    } else {
        append(0, static_cast<int>(baseline.size()));
    }
    return result;
}

QString OcrTextProjection::render(const QString& baseline) const {
    if (paragraphs.isEmpty())
        return applyOcrTextTransforms(baseline, formatting, punctuation);
    QString result;
    result.reserve(baseline.size());
    for (const auto span : spans(baseline)) {
        if (!span.separator.isNull())
            result += span.separator;
        result.append(QStringView(baseline).sliced(span.baselineStart, span.length));
    }
    return applyOcrTextTransforms(result, {}, punctuation);
}

std::optional<ScreenshotOcrTextSelection>
OcrTextProjection::mapSelection(const QString& baseline,
                                const ScreenshotOcrTextSelection& selection,
                                OcrSourceCoordinates coordinates) const {
    QVector<ScreenshotOcrTextRange> ranges;
    ranges.reserve(selection.ranges.size());
    for (const auto range : selection.ranges) {
        const auto start = baselinePosition(range.start, coordinates);
        const auto end = baselinePosition(range.start + range.length, coordinates);
        if (start < end)
            ranges.append({start, end - start});
    }
    if (ranges.isEmpty())
        return std::nullopt;
    if (paragraphs.isEmpty() && formatting != u"remove")
        return ScreenshotOcrTextSelection{std::move(ranges), selection.reversed};

    ScreenshotOcrTextSelection mapped;
    mapped.reversed = selection.reversed;
    // Paragraphs can change reading order. Visit spans in draft order, finding
    // the intersecting source ranges without scanning all ranges for each line.
    for (const auto span : spans(baseline)) {
        auto range =
            std::lower_bound(ranges.cbegin(), ranges.cend(), span.baselineStart,
                             [](const auto& r, int start) { return r.start + r.length <= start; });
        const auto end = span.baselineStart + span.length;
        for (; range != ranges.cend() && range->start < end; ++range) {
            const auto left = std::max(range->start, span.baselineStart);
            const auto right = std::min(range->start + range->length, end);
            if (left >= right)
                continue;
            const auto start = span.draftStart + left - span.baselineStart;
            if (!mapped.ranges.isEmpty() &&
                mapped.ranges.last().start + mapped.ranges.last().length ==
                    start - int(!span.separator.isNull() && left == span.baselineStart)) {
                mapped.ranges.last().length = start + right - left - mapped.ranges.last().start;
            } else {
                mapped.ranges.append({start, right - left});
            }
        }
    }
    if (mapped.ranges.isEmpty())
        return std::nullopt;
    return mapped;
}

QString OcrTextProjection::applyCase(const QString& original, const QString& draft,
                                     const OcrCaseResult& result) {
    const auto& changes = result.expansions;
    if (paragraphs.isEmpty() && formatting != u"remove" && punctuation.isEmpty()) {
        expansions.compose(changes.boundaries);
        return result.text;
    }
    // Case is computed on visible words, including words that crossed a removed
    // line break. Copy changes back in baseline order, retaining hidden characters
    // and the original widths of punctuation.
    auto layout = spans(original);
    if (!paragraphs.isEmpty())
        std::ranges::sort(layout, {}, &Span::baselineStart);
    QString baseline;
    baseline.reserve(original.size() + changes.boundaries.size());
    QVector<int> added;
    int copied = 0;
    for (const auto span : std::as_const(layout)) {
        baseline.append(QStringView(original).sliced(copied, span.baselineStart - copied));
        const auto first = changes.mapPosition(span.draftStart);
        const auto last = changes.mapPosition(span.draftStart + span.length);
        const auto destination = baseline.size();
        baseline.append(QStringView(result.text).sliced(first, last - first));
        if (!punctuation.isEmpty()) {
            for (int i = 0; i < span.length; ++i) {
                const auto ch = original.at(span.baselineStart + i);
                if (ch != draft.at(span.draftStart + i))
                    baseline[destination + changes.mapPosition(span.draftStart + i) - first] = ch;
            }
        }
        auto extra = std::upper_bound(changes.boundaries.cbegin(), changes.boundaries.cend(),
                                      span.draftStart);
        while (extra != changes.boundaries.cend() && *extra <= span.draftStart + span.length)
            added.append(span.baselineStart + *extra++ - span.draftStart);
        copied = span.baselineStart + span.length;
    }
    baseline.append(QStringView(original).sliced(copied));
    expansions.compose(added);
    return baseline;
}

} // namespace snow_shot::presentation
