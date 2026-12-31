#include "snow_shot/presentation/screenshotocrtexttransform.h"

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include <algorithm>

#include <QRegularExpression>
#include <QStringList>
#include <QTextBoundaryFinder>
#include <QVector>

namespace snow_shot::presentation {

QString originalOcrText(const ScreenshotOcrPresentation& presentation) {
    QStringList lines;
    lines.reserve(presentation.lines.size());
    for (const ScreenshotOcrLine& line : presentation.lines) {
        lines.push_back(line.text);
    }
    return lines.join(QChar('\n'));
}

namespace {
// Unicode §3.13, Final_Sigma is the context-dependent default lowercase
// mapping. Resolve it on the original draft, before splitting selections or
// blocks. Both sigma forms occupy one UTF-16 unit, so offsets stay unchanged.
QString resolveFinalSigma(QString text) {
    if (!text.contains(u'\u03A3'))
        return text;
    // The nearest non-ignorable character must be cased on the left only.
    // Some characters are both cased and ignorable (e.g. U+0345), so consume
    // ignorables possessively. \K excludes the left context from replacement.
    static const QRegularExpression finalSigma(
        QStringLiteral(R"((?!\p{Case_Ignorable})\p{Cased}\p{Case_Ignorable}*+\K\x{03A3})"
                       R"((?!\p{Case_Ignorable}*+\p{Cased}))"));
    text.replace(finalSigma, QStringLiteral("\u03C2"));
    return text;
}

char32_t codePointAt(QStringView text, qsizetype i) {
    const auto ch = text.at(i);
    return ch.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()
               ? QChar::surrogateToUcs4(ch, text.at(i + 1))
               : ch.unicode();
}

QString titleCase(const QString& lower, int offset, QVector<int>& expansions) {
    QTextBoundaryFinder words(QTextBoundaryFinder::Word, lower);
    QString result;
    result.reserve(lower.size());
    qsizetype copied = 0;
    qsizetype start = 0;
    for (auto end = words.toNextBoundary(); end >= 0; end = words.toNextBoundary()) {
        for (auto i = start; i < end;) {
            const auto cp = codePointAt(lower, i);
            const int width = QChar::requiresSurrogates(cp) ? 2 : 1;
            i += width;
            const auto initial = QChar::toTitleCase(cp);
            if (initial == cp && !QChar::isLower(cp) && !QChar::isUpper(cp) &&
                !QChar::isTitleCase(cp))
                continue;
            result.append(QStringView(lower).sliced(copied, i - width - copied));
            if (initial == cp && QChar::isLower(cp)) {
                // Qt's scalar API cannot return expansions such as ß -> Ss or ﬂ -> Fl.
                const auto full = lower.mid(i - width, width).toUpper();
                // Some expansions start with an uncased modifier (ŉ -> ʼN).
                const auto firstUpper =
                    std::ranges::find_if(full, [](QChar ch) { return ch.isUpper(); });
                const auto prefix =
                    firstUpper == full.cend() ? full.size() : firstUpper - full.cbegin() + 1;
                result.append(QStringView(full).first(prefix));
                result.append(full.sliced(prefix).toLower());
                for (auto extra = full.size() - width; extra > 0; --extra)
                    expansions.append(offset + static_cast<int>(i));
            } else {
                result.append(QChar::fromUcs4(initial));
            }
            copied = i;
            break;
        }
        start = end;
    }
    result.append(QStringView(lower).sliced(copied));
    return result;
}

// Qt may move the remainder of a string for every expanding character. Bound
// that work on long OCR results while keeping surrogate pairs together. Word
// boundaries for title case are still computed on the entire selected range.
QString mapCase(const QString& text, bool upper, int offset, QVector<int>& expansions) {
    constexpr qsizetype blockSize = 512;
    QString result;
    if (text.size() > blockSize)
        result.reserve(text.size());
    for (qsizetype start = 0; start < text.size();) {
        auto end = std::min(start + blockSize, text.size());
        if (end < text.size() && text.at(end - 1).isHighSurrogate())
            --end;
        const auto block = text.mid(start, end - start);
        auto mapped = upper ? block.toUpper() : block.toLower();
        // Most blocks need no position map. Only expanding mappings require a
        // second pass, and Unicode full case expansions occur on BMP letters.
        auto remaining = mapped.size() - block.size();
        for (auto i = start; remaining > 0 && i < end; ++i) {
            const auto ch = text.at(i);
            if (ch.unicode() < 128 || !(ch.isLower() || ch.isUpper() || ch.isTitleCase()))
                continue;
            const QString scalar(ch);
            const auto extra = (upper ? scalar.toUpper() : scalar.toLower()).size() - 1;
            for (qsizetype j = 0; j < extra; ++j)
                expansions.append(offset + static_cast<int>(i + 1));
            remaining -= extra;
        }
        Q_ASSERT(remaining == 0);
        if (start == 0 && end == text.size())
            return mapped;
        result.append(mapped);
        start = end;
    }
    return result;
}

QString convertRange(const QString& text, OcrCaseConversion conversion, int offset,
                     QVector<int>& expansions) {
    const auto firstExpansion = expansions.size();
    QString result = mapCase(text, conversion == OcrCaseConversion::Uppercase, offset, expansions);
    if (conversion != OcrCaseConversion::TitleCase || result.isEmpty())
        return result;

    if (firstExpansion == expansions.size())
        return titleCase(result, offset, expansions);

    // Dotted capital I can expand during lowercasing. Map title expansions back
    // through that first pass so all positions still refer to the input draft.
    QVector<int> titleExpansions;
    result = titleCase(result, offset, titleExpansions);
    OcrTextExpansions combined{expansions.sliced(firstExpansion)};
    combined.compose(titleExpansions);
    expansions.resize(firstExpansion);
    expansions.append(combined.boundaries);
    return result;
}
} // namespace

int OcrTextExpansions::mapPosition(int position) const {
    const auto after = std::upper_bound(boundaries.cbegin(), boundaries.cend(), position);
    return position + static_cast<int>(after - boundaries.cbegin());
}

void OcrTextExpansions::compose(const QVector<int>& next) {
    if (next.isEmpty())
        return;
    if (boundaries.isEmpty()) {
        boundaries = next;
        return;
    }
    QVector<int> combined;
    combined.reserve(boundaries.size() + next.size());
    qsizetype prior = 0;
    for (int boundary : next) {
        while (prior < boundaries.size() && boundaries.at(prior) + prior < boundary) {
            combined.append(boundaries.at(prior));
            ++prior;
        }
        combined.append(boundary - static_cast<int>(prior));
    }
    while (prior < boundaries.size())
        combined.append(boundaries.at(prior++));
    boundaries = std::move(combined);
}

OcrCaseResult convertOcrTextCase(const QString& text, OcrCaseConversion conversion,
                                 std::span<const ScreenshotOcrTextRange> ranges) {
    OcrCaseResult result;
    const auto input = conversion == OcrCaseConversion::Uppercase ? text : resolveFinalSigma(text);
    if (ranges.empty()) {
        result.text = convertRange(input, conversion, 0, result.expansions.boundaries);
        return result;
    }
    result.text.reserve(text.size());
    int copied = 0;
    for (const auto range : ranges) {
        Q_ASSERT(range.start >= copied && range.length > 0 &&
                 range.length <= text.size() - range.start);
        result.text.append(QStringView(text).sliced(copied, range.start - copied));
        result.text.append(convertRange(input.mid(range.start, range.length), conversion,
                                        range.start, result.expansions.boundaries));
        copied = range.start + range.length;
    }
    result.text.append(QStringView(text).sliced(copied));
    return result;
}

QString removeOcrLineBreaks(const QString& text) {
    QString result = text;
    result.remove(QChar('\n'));
    return result;
}

QString convertOcrPunctuation(const QString& text, bool fullWidth) {
    static const QString ascii = QStringLiteral("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~");
    static const QVector<QChar> wide = {
        QChar(0xFF01), QChar(0xFF02), QChar(0xFF03), QChar(0xFF04), QChar(0xFF05), QChar(0xFF06),
        QChar(0xFF07), QChar(0xFF08), QChar(0xFF09), QChar(0xFF0A), QChar(0xFF0B), QChar(0xFF0C),
        QChar(0xFF0D), QChar(0xFF0E), QChar(0xFF0F), QChar(0xFF1A), QChar(0xFF1B), QChar(0xFF1C),
        QChar(0xFF1D), QChar(0xFF1E), QChar(0xFF1F), QChar(0xFF20), QChar(0xFF3B), QChar(0xFF3C),
        QChar(0xFF3D), QChar(0xFF3E), QChar(0xFF3F), QChar(0xFF40), QChar(0xFF5B), QChar(0xFF5C),
        QChar(0xFF5D), QChar(0xFF5E)};
    QString result;
    result.reserve(text.size());
    for (const QChar character : text) {
        const qsizetype asciiIndex = ascii.indexOf(character);
        if (fullWidth && asciiIndex >= 0) {
            result.append(wide.at(asciiIndex));
            continue;
        }
        const qsizetype wideIndex = wide.indexOf(character);
        if (!fullWidth && wideIndex >= 0) {
            result.append(ascii.at(wideIndex));
            continue;
        }
        result.append(character);
    }
    return result;
}

QString applyOcrTextTransforms(const QString& text, const QString& formatting,
                               const QString& punctuation) {
    QString result = formatting == QStringLiteral("remove") ? removeOcrLineBreaks(text) : text;
    if (punctuation == QStringLiteral("half")) {
        result = convertOcrPunctuation(result, false);
    } else if (punctuation == QStringLiteral("full")) {
        result = convertOcrPunctuation(result, true);
    }
    return result;
}

QString applyOcrTextTransforms(const ScreenshotOcrPresentation& presentation,
                               const QString& formatting, const QString& punctuation) {
    // Smart formatting is prepared asynchronously by the session controller.
    const QString text = originalOcrText(presentation);
    return applyOcrTextTransforms(text, formatting, punctuation);
}

} // namespace snow_shot::presentation
