#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "screenshotocrquadgeometry_p.h"
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QPainter>
#include <QPen>
#include <QRawFont>
#include <QTextBoundaryFinder>
#include <QTextOption>
#include <QStringView>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace {
constexpr qreal kOcrTextInkSafetyMargin = 1.0;
constexpr int kOcrTextLayoutMinPixelSize = 32;
constexpr qreal kOcrSourceRowMinimumScale = 0.65;
constexpr qreal kQtTextSpacingStep = 1.0 / 64.0;
constexpr int kSmartMergeShapingPixelSize = 128;
constexpr qreal kCompactGapEm = 0.2;
// QTextLine uses QFIXED_MAX for its maximum line width.
constexpr qreal kQtTextWidthLimit = std::numeric_limits<int>::max() / 256;
using snow_shot::presentation::ocr::quadSize;

qreal crossAxis(const QSizeF& size, ScreenshotOcrTextDirection direction) {
    return direction == ScreenshotOcrTextDirection::Vertical ? size.width() : size.height();
}

QRectF unitedValidBounds(const QRectF& current, const QRectF& candidate, bool* hasBounds) {
    if (hasBounds == nullptr || !candidate.isValid() || candidate.isEmpty()) {
        return current;
    }
    if (!*hasBounds) {
        *hasBounds = true;
        return candidate;
    }
    return current.united(candidate);
}

QRectF glyphRunInkBounds(const QGlyphRun& run, qreal* tallestGlyph = nullptr) {
    // Logical run bounds include font metrics padding. Raw glyph bounds are
    // the painted ink authority, including bearings and variable-font shapes.
    const QRawFont rawFont = run.rawFont();
    if (rawFont.isValid()) {
        const QList<quint32> glyphIndexes = run.glyphIndexes();
        const QList<QPointF> positions = run.positions();
        const qsizetype count = std::min(glyphIndexes.size(), positions.size());
        QRectF bounds;
        bool hasBounds = false;
        for (qsizetype index = 0; index < count; ++index) {
            const QRectF glyphBounds =
                rawFont.boundingRect(glyphIndexes.at(index)).translated(positions.at(index));
            if (tallestGlyph && glyphBounds.isValid() && !glyphBounds.isEmpty())
                *tallestGlyph = std::max(*tallestGlyph, glyphBounds.height());
            bounds = unitedValidBounds(bounds, glyphBounds, &hasBounds);
        }
        // A shaped run of spaces has advance but no ink, including between fallback fonts.
        if (count > 0) {
            return bounds;
        }
    }

    const QRectF runBounds = run.boundingRect();
    return runBounds.isValid() && !runBounds.isEmpty() ? runBounds : QRectF();
}

template <typename Layout> QRectF textLayoutInkBounds(const Layout& layout) {
    QRectF bounds;
    bool hasBounds = false;
    for (const QGlyphRun& run : layout.glyphRuns()) {
        bounds = unitedValidBounds(bounds, glyphRunInkBounds(run), &hasBounds);
    }
    return hasBounds ? bounds : QRectF();
}

bool glyphsUseCffOutlines(const QTextLayout& layout) {
    return std::ranges::any_of(layout.glyphRuns(), [](const QGlyphRun& run) {
        const QRawFont font = run.rawFont();
        return !font.fontTable("CFF ").isEmpty() || !font.fontTable("CFF2").isEmpty();
    });
}

QVector<int> graphemeBoundaries(const QString& text) {
    QVector<int> boundaries;
    boundaries.push_back(0);
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    finder.toStart();
    while (true) {
        const qsizetype boundary = finder.toNextBoundary();
        if (boundary < 0) {
            break;
        }
        if (boundaries.constLast() != boundary) {
            boundaries.push_back(static_cast<int>(boundary));
        }
    }
    if (boundaries.constLast() != text.size()) {
        boundaries.push_back(static_cast<int>(text.size()));
    }
    return boundaries;
}

using NormalizedSourceRows = ScreenshotOcrTextLayout::SourceRows;

NormalizedSourceRows normalizedOcrSourceRows(const ScreenshotOcrLine& line) {
    if (!line.paragraph || line.direction != ScreenshotOcrTextDirection::Horizontal ||
        line.sourceLineQuads.size() < 2 || line.quad.size() != 4) {
        return {};
    }
    const QPolygonF normalizedQuad({QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1)});
    QTransform toNormalized;
    if (!QTransform::quadToQuad(line.quad, normalizedQuad, toNormalized)) {
        return {};
    }
    const QRectF block(0, 0, 1, 1);
    struct SourceBox {
        QRectF bounds;
        qsizetype index;
    };
    QVector<SourceBox> boxes;
    boxes.reserve(line.sourceLineQuads.size());
    for (qsizetype i = 0; i < line.sourceLineQuads.size(); ++i) {
        const auto& quad = line.sourceLineQuads[i];
        if (quad.size() != 4 || std::any_of(quad.begin(), quad.end(), [](const QPointF& point) {
                return !std::isfinite(point.x()) || !std::isfinite(point.y());
            })) {
            return {};
        }
        const auto localQuad = toNormalized.map(quad);
        const QRectF bounds = localQuad.boundingRect();
        if (!bounds.isValid() || !std::isfinite(bounds.width()) ||
            !std::isfinite(bounds.height()) ||
            !block.adjusted(-0.000001, -0.000001, 0.000001, 0.000001).contains(bounds) ||
            std::abs(localQuad[0].y() - localQuad[1].y()) > bounds.height() * 0.1) {
            return {};
        }
        boxes.push_back({bounds.intersected(block), i});
    }
    std::stable_sort(boxes.begin(), boxes.end(), [](const SourceBox& a, const SourceBox& b) {
        return a.bounds.center().y() < b.bounds.center().y();
    });
    NormalizedSourceRows result;
    auto& rows = result.bounds;
    const bool useRowInks = !line.fontSizeCapRatio && !line.translationStreaming();
    if (useRowInks)
        result.words.reserve(boxes.size());
    for (const auto& entry : boxes) {
        const auto& box = entry.bounds;
        const qreal area = box.width() * box.height();
        // OCR may split one visual row into several word boxes. Count the row only once.
        if (!rows.isEmpty() && std::abs(rows.back().center().y() - box.center().y()) <=
                                   std::min(rows.back().height(), box.height()) * 0.4) {
            rows.back() = rows.back().united(box);
        } else {
            if (!rows.isEmpty() && box.top() < rows.back().bottom()) {
                return {};
            }
            rows.push_back(box);
        }
        if (useRowInks)
            result.words.push_back({entry.index, rows.size() - 1, area});
    }
    return result;
}

std::unique_ptr<QTextLayout> createSingleLineLayout(const QString& text, const QFont& font,
                                                    QTextLine* outLine = nullptr) {
    auto layout = std::make_unique<QTextLayout>(text, font);
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    option.setUseDesignMetrics(true);
    layout->setTextOption(option);
    layout->beginLayout();
    QTextLine line = layout->createLine();
    if (line.isValid()) {
        line.setLineWidth(std::numeric_limits<qreal>::max() / 4.0);
        line.setPosition(QPointF(0.0, 0.0));
    }
    layout->endLayout();
    if (outLine != nullptr) {
        *outLine = line;
    }
    return layout;
}

std::unique_ptr<QTextLayout> createWrappedLayout(const QString& text, const QFont& font,
                                                 qreal width, qreal firstLineIndent = 0,
                                                 qreal lineAdvance = 0) {
    auto layout = std::make_unique<QTextLayout>(text, font);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setUseDesignMetrics(true);
    layout->setTextOption(option);
    layout->beginLayout();
    qreal y = 0;
    while (true) {
        auto line = layout->createLine();
        if (!line.isValid())
            break;
        const qreal indent = line.lineNumber() == 0 ? firstLineIndent : 0;
        line.setLineWidth(std::max<qreal>(1, width - indent));
        line.setPosition(QPointF(indent, y));
        y += std::max(line.height(), lineAdvance);
    }
    layout->endLayout();
    return layout;
}

bool isHardLineBreak(QChar character) {
    return character == u'\n' || character == u'\r' || character == QChar::LineSeparator ||
           character == QChar::ParagraphSeparator;
}

QString translationDisplayText(const QString& text) {
    QString display = text;
    for (qsizetype index = 0; index < text.size(); ++index) {
        if (!isHardLineBreak(text[index]) || text[index] == QChar::LineSeparator)
            continue;
        // QTextLayout recognizes U+2028. Keep UTF-16 offsets for selection, including CRLF.
        const bool crlf =
            text[index] == u'\r' && index + 1 < text.size() && text[index + 1] == u'\n';
        display[index] = crlf ? QChar(0x2060) : QChar(QChar::LineSeparator);
    }
    return display;
}

bool hasVisibleCharacters(QStringView text) {
    return std::ranges::any_of(text, [](QChar character) {
        return !character.isSpace() && character.category() != QChar::Other_Format;
    });
}

QString smartMergeDisplayText(const QString& text) {
    QString display = translationDisplayText(text);
    const QChar separator(QChar::LineSeparator);
    const QChar invisible(0x2060);
    qsizetype start = 0;
    while (start < display.size()) {
        const qsizetype separatorIndex = display.indexOf(separator, start);
        const qsizetype end = separatorIndex < 0 ? display.size() : separatorIndex;
        // Keep a whitespace-only source row to one blank row even if it contains long tabs.
        if (!hasVisibleCharacters(QStringView(display).sliced(start, end - start)))
            std::fill(display.begin() + start, display.begin() + end, invisible);
        start = end + 1;
    }
    if (display.endsWith(separator))
        display.append(invisible); // Materialize the blank row after a trailing break.
    return display;
}

struct ReflowRow {
    QRectF ink;
    qreal height;
    int length;
};

qreal median(QVector<qreal> samples) {
    if (samples.isEmpty())
        return 0;
    std::sort(samples.begin(), samples.end());
    return (samples[(samples.size() - 1) / 2] + samples[samples.size() / 2]) / 2;
}

struct TrackInk {
    qreal offset; // Leading ink edge relative to the shared typographic center.
    qreal extent;
};

struct WeightedMetric {
    qreal value;
    qreal extent;
};

qreal medianByExtent(QVector<WeightedMetric>& samples) {
    if (samples.isEmpty())
        return 0;
    std::ranges::sort(samples, {}, &WeightedMetric::value);
    qreal total = 0;
    for (const auto& sample : samples)
        total += sample.extent;
    qreal cumulative = 0;
    for (qsizetype i = 0; i + 1 < samples.size(); ++i) {
        cumulative += samples[i].extent;
        if (cumulative == total / 2)
            return (samples[i].value + samples[i + 1].value) / 2;
        if (cumulative > total / 2)
            return samples[i].value;
    }
    return samples.last().value;
}

// Work along the paragraph's cross axis, in shaping coordinates. Recover the actual OCR
// centers while the text fits the original rows/columns and its typical advance after overflow.
QVector<qreal> positionTracks(const QVector<TrackInk>& tracks,
                              const ScreenshotOcrTextLayout::SmartMergeLayout& geometry,
                              qreal scale, qreal available, qreal naturalAdvance, qreal gap,
                              qsizetype firstCenter = 0) {
    const bool anchored = tracks.size() <= geometry.sourceCenters.size();
    const qreal advance =
        geometry.sourceAdvance > 0 ? geometry.sourceAdvance / scale : naturalAdvance;
    const auto desiredStart = [&](qsizetype i) {
        if (!anchored)
            return qreal(i) * advance + tracks[i].offset;
        return std::clamp(geometry.sourceCenters[firstCenter + i] / scale + tracks[i].offset, 0.0,
                          std::max<qreal>(0, available - tracks[i].extent));
    };
    QVector<qreal> starts(tracks.size(), 0);
    qreal compact = tracks.first().extent;
    qreal extra = 0;
    for (qsizetype i = 1; i < tracks.size(); ++i) {
        const qreal minimum = tracks[i - 1].extent + gap;
        starts[i] = std::max<qreal>(0, desiredStart(i) - desiredStart(i - 1) - minimum);
        compact += tracks[i].extent + gap;
        extra += starts[i];
    }
    const qreal spare = std::max<qreal>(0, available - compact);
    const qreal fraction = extra > spare ? spare / extra : 1;
    const qreal margin = std::max<qreal>(0, spare - fraction * extra);
    starts[0] = anchored ? std::clamp(desiredStart(0), 0.0, margin) : margin / 2;
    for (qsizetype i = 1; i < tracks.size(); ++i)
        starts[i] = starts[i - 1] + tracks[i - 1].extent + gap + fraction * starts[i];
    return starts;
}

qreal compactTrackGap(const ScreenshotOcrTextLayout::SmartMergeLayout& geometry, qreal em,
                      qreal scale) {
    const qreal gap = kCompactGapEm * em;
    return geometry.sourceAdvance > 0
               ? std::clamp((geometry.sourceAdvance - geometry.sourceInkThickness) / scale, 0.0,
                            gap)
               : gap;
}

void wrapSmartMergeText(QTextLayout& layout, int widthSteps) {
    layout.beginLayout();
    for (auto line = layout.createLine(); line.isValid(); line = layout.createLine())
        line.setLineWidth(widthSteps * kQtTextSpacingStep);
    layout.endLayout();
}

bool sameBreaks(const QTextLayout& layout, const QVector<ReflowRow>& rows) {
    if (layout.lineCount() != rows.size())
        return false;
    for (int i = 0; i < layout.lineCount(); ++i)
        if (layout.lineAt(i).textLength() != rows[i].length)
            return false;
    return true;
}

QVector<ReflowRow> measureReflowRows(const QTextLayout& layout) {
    QVector<ReflowRow> rows;
    const QString text = layout.text();
    const qreal blankHeight = QFontMetricsF(layout.font()).height();
    for (int i = 0; i < layout.lineCount(); ++i) {
        const auto line = layout.lineAt(i);
        const auto characters = QStringView(text).mid(line.textStart(), line.textLength());
        const auto ink = hasVisibleCharacters(characters) ? textLayoutInkBounds(line) : QRectF();
        rows.push_back({ink, ink.isValid() ? ink.height() : blankHeight, line.textLength()});
    }
    return rows;
}

qreal reflowScale(const QVector<ReflowRow>& rows,
                  const ScreenshotOcrTextLayout::SmartMergeLayout& geometry, qreal gap,
                  qreal requested) {
    qreal height = gap * static_cast<qreal>(rows.size() - 1);
    qreal fitted = requested;
    for (const auto& row : rows) {
        height += row.height;
        if (row.ink.width() > 0)
            fitted = std::min(fitted, geometry.box.width() / row.ink.width());
        if (!geometry.sourceFontSize && row.ink.height() > 0)
            fitted = std::min(fitted, geometry.sourceInkThickness / row.ink.height());
    }
    return std::min(fitted, geometry.box.height() / height);
}

qreal fitHorizontalReflow(QTextLayout& layout,
                          const ScreenshotOcrTextLayout::SmartMergeLayout& geometry,
                          QVector<QRectF>& rowBounds, qreal& usedWidth) {
    const QSizeF box = geometry.box;
    const qreal em = layout.font().pixelSize();
    constexpr int maxSteps = static_cast<int>(kQtTextWidthLimit / kQtTextSpacingStep);
    const auto widthStepsAt = [&](qreal scale) {
        return static_cast<int>(std::clamp(box.width() / scale / kQtTextSpacingStep, 1.0,
                                           static_cast<qreal>(maxSteps)));
    };
    qreal upperScale;
    if (geometry.sourceFontSize) {
        // Equal font sizes can have different ink heights across scripts.
        upperScale = *geometry.sourceFontSize / em;
    } else {
        wrapSmartMergeText(layout, maxSteps);
        qreal tallestGlyph = 0;
        for (const auto& run : layout.glyphRuns())
            glyphRunInkBounds(run, &tallestGlyph);
        upperScale = tallestGlyph > 0 ? geometry.sourceInkThickness / tallestGlyph
                                      : box.height() / QFontMetricsF(layout.font()).height();
    }
    const qreal gap = compactTrackGap(geometry, em, upperScale);

    // The measured ink of any wrap gives a safe lower bound, even when changing
    // breaks changes the glyph heights. Keep the best measured wrap and bisect the
    // remaining font-size interval instead of visiting every possible word break.
    qreal scale = 0;
    qreal high = upperScale;
    int bestWidth = 0;
    int currentWidth = 0;
    QVector<ReflowRow> rows;
    QVector<ReflowRow> candidate;
    constexpr int maxProbes = 14;
    constexpr qreal pixelTolerance = 0.01;
    for (int probe = 0; probe < maxProbes; ++probe) {
        const qreal requested = probe == 0 ? upperScale : (scale + high) / 2;
        currentWidth = widthStepsAt(requested);
        wrapSmartMergeText(layout, currentWidth);
        if (!sameBreaks(layout, candidate))
            candidate = measureReflowRows(layout);
        if (candidate.isEmpty())
            return 0;
        const qreal fitted = reflowScale(candidate, geometry, gap, requested);
        if (fitted > scale) {
            scale = fitted;
            rows = candidate;
            bestWidth = currentWidth;
        }
        if (fitted < requested)
            high = requested;
        if ((high - scale) * em <= pixelTolerance || widthStepsAt(scale) == widthStepsAt(high))
            break;
        // Explicit breaks and short words often cannot change in this interval.
        if (probe == 0) {
            currentWidth = widthStepsAt(scale);
            wrapSmartMergeText(layout, currentWidth);
            if (sameBreaks(layout, rows)) {
                bestWidth = currentWidth;
                break;
            }
        }
    }
    if (rows.isEmpty())
        return 0;
    if (bestWidth != currentWidth)
        wrapSmartMergeText(layout, bestWidth);
    usedWidth = 0;
    const qreal width = box.width() / scale;
    // Center the shared baseline envelope on each source row. Short glyphs such as
    // punctuation then keep their natural position relative to the other lines.
    QRectF envelope;
    for (int i = 0; i < rows.size(); ++i)
        envelope = envelope.united(rows[i].ink.translated(0, -layout.lineAt(i).ascent()));
    QVector<TrackInk> tracks;
    for (int i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const qreal offset = row.ink.isValid()
                                 ? row.ink.top() - layout.lineAt(i).ascent() - envelope.center().y()
                                 : -row.height / 2;
        tracks.push_back({offset, row.height});
    }
    const auto tops = positionTracks(tracks, geometry, scale, box.height() / scale,
                                     QFontMetricsF(layout.font()).lineSpacing(), gap);
    for (int i = 0; i < layout.lineCount(); ++i) {
        const auto& row = rows[i];
        usedWidth = std::max({usedWidth, row.ink.width(), layout.lineAt(i).naturalTextWidth()});
        const qreal spare = width - row.ink.width();
        const qreal left = geometry.horizontalAlignment == Qt::AlignRight     ? spare
                           : geometry.horizontalAlignment == Qt::AlignHCenter ? spare / 2
                                                                              : 0;
        layout.lineAt(i).setPosition({left - row.ink.left(), tops[i] - row.ink.top()});
        rowBounds.push_back({0, tops[i], width, row.height});
    }
    return scale;
}

struct MeasuredSingleLineLayout {
    std::unique_ptr<QTextLayout> layout;
    QTextLine line;
    QRectF visualBounds;
};

MeasuredSingleLineLayout createMeasuredSingleLineLayout(const QString& text, const QFont& font) {
    MeasuredSingleLineLayout measured;
    measured.layout = createSingleLineLayout(text, font, &measured.line);
    measured.visualBounds = textLayoutInkBounds(*measured.layout);
    if (!measured.visualBounds.isValid() || measured.visualBounds.isEmpty()) {
        measured.visualBounds =
            measured.line.isValid() ? measured.line.naturalTextRect() : QRectF();
    }
    if (!measured.visualBounds.isValid() || measured.visualBounds.isEmpty()) {
        measured.visualBounds = QRectF(0.0, 0.0, 1.0, 1.0);
    }
    measured.visualBounds.adjust(-kOcrTextInkSafetyMargin, -kOcrTextInkSafetyMargin,
                                 kOcrTextInkSafetyMargin, kOcrTextInkSafetyMargin);
    return measured;
}

void expandSourceLine(MeasuredSingleLineLayout& measured, qreal targetWidth) {
    const qreal naturalWidth = measured.visualBounds.width();
    if (!(targetWidth > naturalWidth && targetWidth < kQtTextWidthLimit))
        return;

    const QString text = measured.layout->text();
    const auto interGraphemeGaps = graphemeBoundaries(text.trimmed()).size() - 2;
    if (interGraphemeGaps <= 0)
        return;

    QFont font = measured.layout->font();
    qreal spacing = (targetWidth - naturalWidth) / static_cast<qreal>(interGraphemeGaps);
    qreal previousSpacing = 0;
    qreal previousWidth = naturalWidth;
    for (int attempt = 0; attempt < 4; ++attempt) {
        spacing = std::floor(spacing / kQtTextSpacingStep) * kQtTextSpacingStep;
        if (!(spacing >= kQtTextSpacingStep && spacing < kQtTextWidthLimit) ||
            spacing == previousSpacing)
            return;

        font.setLetterSpacing(QFont::AbsoluteSpacing, spacing);
        auto candidate = createMeasuredSingleLineLayout(text, font);
        const qreal width = candidate.visualBounds.width();
        if (width > measured.visualBounds.width() && width <= targetWidth &&
            candidate.visualBounds.top() == measured.visualBounds.top() &&
            candidate.visualBounds.bottom() == measured.visualBounds.bottom()) {
            measured = std::move(candidate);
        }

        // Measure Qt's actual spacing response. Shaping may merge or split graphemes into glyphs.
        const qreal widthPerSpacing = (width - previousWidth) / (spacing - previousSpacing);
        if (widthPerSpacing <= 0 ||
            targetWidth - measured.visualBounds.width() <= widthPerSpacing * kQtTextSpacingStep)
            return;
        previousSpacing = spacing;
        previousWidth = width;
        spacing += (targetWidth - width) / widthPerSpacing;
    }
}

char32_t verticalPresentationForm(char32_t character) {
    switch (character) {
    case U',':
    case U'\uff0c':
        return U'\ufe10';
    case U'\u3001':
        return U'\ufe11';
    case U'.':
    case U'\u3002':
        return U'\ufe12';
    case U':':
    case U'\uff1a':
        return U'\ufe13';
    case U';':
    case U'\uff1b':
        return U'\ufe14';
    case U'!':
    case U'\uff01':
        return U'\ufe15';
    case U'?':
    case U'\uff1f':
        return U'\ufe16';
    case U'\u3016':
        return U'\ufe17';
    case U'\u3017':
        return U'\ufe18';
    case U'\u2026':
        return U'\ufe19';
    case U'\u2014':
        return U'\ufe31';
    case U'\u2013':
        return U'\ufe32';
    case U'_':
    case U'\uff3f':
        return U'\ufe33';
    case U'(':
    case U'\uff08':
        return U'\ufe35';
    case U')':
    case U'\uff09':
        return U'\ufe36';
    case U'{':
    case U'\uff5b':
        return U'\ufe37';
    case U'}':
    case U'\uff5d':
        return U'\ufe38';
    case U'\u3014':
        return U'\ufe39';
    case U'\u3015':
        return U'\ufe3a';
    case U'\u3010':
        return U'\ufe3b';
    case U'\u3011':
        return U'\ufe3c';
    case U'\u300a':
        return U'\ufe3d';
    case U'\u300b':
        return U'\ufe3e';
    case U'\u3008':
        return U'\ufe3f';
    case U'\u3009':
        return U'\ufe40';
    case U'\u300c':
        return U'\ufe41';
    case U'\u300d':
        return U'\ufe42';
    case U'\u300e':
        return U'\ufe43';
    case U'\u300f':
        return U'\ufe44';
    case U'[':
    case U'\uff3b':
        return U'\ufe47';
    case U']':
    case U'\uff3d':
        return U'\ufe48';
    default:
        return 0;
    }
}

QString verticalDisplayText(const QString& grapheme, bool* rotated) {
    const QList<uint> codePoints = grapheme.toUcs4();
    if (codePoints.isEmpty()) {
        if (rotated != nullptr) {
            *rotated = false;
        }
        return grapheme;
    }

    if (codePoints.size() == 1) {
        const char32_t vertical = verticalPresentationForm(codePoints.constFirst());
        if (vertical != 0) {
            if (rotated != nullptr) {
                *rotated = false;
            }
            return QString::fromUcs4(&vertical, 1);
        }
    }

    const char32_t first = codePoints.constFirst();
    const bool rotate = first <= 0x02ff || (first >= 0x0370 && first <= 0x052f) ||
                        (first >= 0x0590 && first <= 0x10ff);
    if (rotated != nullptr) {
        *rotated = rotate;
    }
    return grapheme;
}

bool quadTransform(const QPolygonF& destination, qreal width, qreal height,
                   QTransform* outTransform) {
    if (outTransform == nullptr || destination.size() != 4 || width <= 0.0 || height <= 0.0) {
        return false;
    }
    const QPolygonF source({
        QPointF(0.0, 0.0),
        QPointF(width, 0.0),
        QPointF(width, height),
        QPointF(0.0, height),
    });
    return QTransform::quadToQuad(source, destination, *outTransform);
}

ScreenshotOcrTextLayout::SmartMergeLayout smartMergeGeometry(const ScreenshotOcrLine& line,
                                                             const QSizeF& box,
                                                             const QTransform& canvasToBox) {
    const bool vertical = line.direction == ScreenshotOcrTextDirection::Vertical;
    const auto center = [vertical](const QRectF& rect) {
        return vertical ? rect.center().x() : rect.center().y();
    };
    const auto thickness = [vertical](const QRectF& rect) {
        return vertical ? rect.width() : rect.height();
    };
    QVector<QRectF> boxes;
    const QRectF paragraph(QPointF(), box);
    for (const auto& quad : line.sourceLineQuads) {
        if (quad.size() != 4)
            continue;
        const auto bounds = canvasToBox.map(quad).boundingRect();
        if (!std::isfinite(bounds.x()) || !std::isfinite(bounds.y()) ||
            !std::isfinite(bounds.width()) || !std::isfinite(bounds.height()))
            continue;
        const auto clipped = bounds.intersected(paragraph);
        if (clipped.isValid())
            boxes.push_back(clipped);
    }
    std::stable_sort(boxes.begin(), boxes.end(),
                     [&](const QRectF& a, const QRectF& b) { return center(a) < center(b); });
    QVector<QRectF> rows;
    for (const auto& bounds : boxes) {
        if (!rows.isEmpty() && std::abs(center(rows.back()) - center(bounds)) <=
                                   0.4 * std::min(thickness(rows.back()), thickness(bounds)))
            rows.back() = rows.back().united(bounds);
        else
            rows.push_back(bounds);
    }
    qreal total = 0;
    for (const auto& row : rows)
        total += thickness(row);
    const qreal cap = rows.isEmpty() ? thickness(paragraph) : total / qreal(rows.size());
    auto alignment = Qt::AlignLeft;
    if (!vertical && rows.size() > 1) {
        const qreal tolerance = cap * 0.15;
        std::array<qreal, 3> distances{};
        int evidence = 0;
        for (const auto& row : rows) {
            if (box.width() - row.width() <= 2 * tolerance)
                continue;
            distances[0] += row.left();
            distances[1] += std::abs(row.center().x() - box.width() / 2);
            distances[2] += box.width() - row.right();
            ++evidence;
        }
        const qreal tied = tolerance * evidence;
        // A single inset first row can also be the indent of a left-aligned paragraph.
        if (evidence && distances[1] <= tied && distances[1] + tied < distances[0] &&
            distances[1] + tied < distances[2])
            alignment = Qt::AlignHCenter;
        if (evidence && distances[2] <= tied && distances[2] + tied < distances[0] &&
            distances[2] + tied < distances[1] &&
            !(evidence == 1 && box.width() - rows.first().width() > 2 * tolerance))
            alignment = Qt::AlignRight;
    }
    std::optional<qreal> sourceFontSize;
    qreal sourceInkThickness = cap;
    if (line.fontSizeCapRatio) {
        sourceFontSize = *line.fontSizeCapRatio * thickness(paragraph);
        if (line.sourceTextMetrics && line.sourceTextMetrics->inkThicknessEm > 0)
            sourceInkThickness =
                std::min(cap, *sourceFontSize * line.sourceTextMetrics->inkThicknessEm);
    }
    QVector<qreal> centers;
    QVector<qreal> advances;
    for (const auto& row : rows) {
        if (!centers.isEmpty())
            advances.push_back(center(row) - centers.last());
        centers.push_back(center(row));
    }
    return {box,
            sourceInkThickness,
            sourceFontSize,
            std::move(centers),
            median(std::move(advances)),
            alignment};
}

bool aspectFitQuadTransform(const QPolygonF& destination, qreal sourceWidth, qreal sourceHeight,
                            QTransform* outTransform, qreal maximumScale, qreal* fittedScale,
                            Qt::Alignment alignment) {
    if (destination.size() != 4 || sourceWidth <= 0.0 || sourceHeight <= 0.0 ||
        outTransform == nullptr) {
        return false;
    }

    const QSizeF size = quadSize(destination);
    const qreal destinationWidth = size.width();
    const qreal destinationHeight = size.height();
    if (destinationWidth <= 0.0 || destinationHeight <= 0.0) {
        return false;
    }

    const qreal scale =
        std::min({destinationWidth / sourceWidth, destinationHeight / sourceHeight, maximumScale});
    const qreal fittedWidth = sourceWidth * scale;
    const qreal fittedHeight = sourceHeight * scale;
    const QRectF fittedRect(
        alignment.testFlag(Qt::AlignLeft) ? 0 : (destinationWidth - fittedWidth) / 2,
        alignment.testFlag(Qt::AlignTop) ? 0 : (destinationHeight - fittedHeight) / 2, fittedWidth,
        fittedHeight);

    QTransform destinationProjection;
    if (!quadTransform(destination, destinationWidth, destinationHeight, &destinationProjection)) {
        return false;
    }
    const QPolygonF fittedQuad = destinationProjection.map(QPolygonF({
        fittedRect.topLeft(),
        fittedRect.topRight(),
        fittedRect.bottomRight(),
        fittedRect.bottomLeft(),
    }));
    if (!quadTransform(fittedQuad, sourceWidth, sourceHeight, outTransform))
        return false;
    *fittedScale = scale;
    return true;
}

} // namespace

void ScreenshotOcrTextLayout::fitSmartMerge(const SmartMergeLayout& geometry) {
    m_layoutOrigin = {};
    m_bounds = {};
    if (m_direction == ScreenshotOcrTextDirection::Horizontal) {
        m_layout = std::make_unique<QTextLayout>(smartMergeDisplayText(m_text), m_font);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        option.setUseDesignMetrics(true);
        option.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
        m_layout->setTextOption(option);
        m_layout->setCacheEnabled(true);
        m_smartMergeScale = fitHorizontalReflow(*m_layout, geometry, m_reflowRows, m_reflowWidth);
        if (!m_reflowRows.isEmpty())
            m_bounds = m_reflowRows.first().united(m_reflowRows.last());
        return;
    }

    const auto boundaries = graphemeBoundaries(m_text);
    const qreal pixelSize = m_font.pixelSize();
    m_verticalCellAdvance = QFontMetricsF(m_font).height();
    qreal columnWidth = 0;
    m_verticalGlyphs.reserve(static_cast<std::size_t>(boundaries.size() - 1));
    for (qsizetype index = 1; index < boundaries.size(); ++index) {
        const int start = boundaries[index - 1];
        const int end = boundaries[index];
        const QString grapheme = m_text.mid(start, end - start);
        if (grapheme.trimmed().isEmpty()) {
            if (!m_verticalGlyphs.empty() && !m_verticalGlyphs.back().layout)
                m_verticalGlyphs.back().textLength = end - m_verticalGlyphs.back().textStart;
            else
                m_verticalGlyphs.push_back({start, end - start, false, nullptr, {}});
            continue;
        }
        bool rotated = false;
        const QString display = verticalDisplayText(grapheme, &rotated);
        auto layout = createSingleLineLayout(display, m_font);
        const QRectF ink = textLayoutInkBounds(*layout);
        columnWidth = std::max(columnWidth, rotated ? ink.height() : ink.width());
        m_verticalCellAdvance =
            std::max(m_verticalCellAdvance, rotated ? ink.width() : ink.height());
        m_verticalGlyphs.push_back({start, end - start, rotated, std::move(layout), ink});
    }
    const auto count = static_cast<int>(m_verticalGlyphs.size());
    if (!count)
        return;
    if (columnWidth <= 0)
        columnWidth = pixelSize;
    const auto columnsAt = [&](qreal scale) {
        const qreal capacity = geometry.box.height() / (m_verticalCellAdvance * scale);
        const auto cells = static_cast<int>(std::clamp(capacity, 1.0, qreal(count)));
        return 1 + (count - 1) / cells;
    };
    const qreal targetScale = geometry.sourceFontSize ? *geometry.sourceFontSize / pixelSize
                                                      : geometry.sourceInkThickness / columnWidth;
    qreal high = std::min({targetScale, geometry.box.width() / columnWidth,
                           geometry.box.height() / m_verticalCellAdvance});
    const qreal gap = compactTrackGap(geometry, pixelSize, high);
    qreal low = std::min(high, geometry.box.height() / (m_verticalCellAdvance * count));
    const auto fits = [&](qreal scale) {
        const int columns = columnsAt(scale);
        return (columns * columnWidth + (columns - 1) * gap) * scale <= geometry.box.width();
    };
    if (fits(high)) {
        low = high;
    } else {
        for (int step = 0; step < 28; ++step) {
            const qreal mid = (low + high) / 2;
            if (fits(mid))
                low = mid;
            else
                high = mid;
        }
    }
    m_smartMergeScale = low;
    const int columns = columnsAt(low);
    // Vertical reading begins at the rightmost source column, including for short translations.
    const auto firstCenter = std::max<qsizetype>(0, geometry.sourceCenters.size() - columns);
    const auto lefts = positionTracks(QVector<TrackInk>(columns, {-columnWidth / 2, columnWidth}),
                                      geometry, low, geometry.box.width() / low,
                                      QFontMetricsF(m_font).lineSpacing(), gap, firstCenter);
    positionVerticalColumns(lefts, columnWidth);
}

void ScreenshotOcrTextLayout::positionVerticalColumns(const QVector<qreal>& lefts,
                                                      qreal columnWidth) {
    const auto count = static_cast<int>(m_verticalGlyphs.size());
    const auto columns = static_cast<int>(lefts.size());
    const int longColumns = count % columns;
    int start = 0;
    for (int column = 0; column < columns; ++column) {
        const int length = count / columns + (column < longColumns ? 1 : 0);
        const qreal left = lefts[columns - 1 - column];
        m_verticalColumns.push_back({start, length});
        for (int cell = 0; cell < length; ++cell)
            m_verticalGlyphs[static_cast<std::size_t>(start + cell)].cell =
                QRectF(left, cell * m_verticalCellAdvance, columnWidth, m_verticalCellAdvance);
        start += length;
    }
    m_bounds = QRectF(lefts.first(), 0, lefts.last() + columnWidth - lefts.first(),
                      m_verticalColumns.first().length * m_verticalCellAdvance);
}

QRectF ScreenshotOcrTextLayout::verticalCell(std::size_t index) const {
    if (!m_verticalColumns.isEmpty())
        return m_verticalGlyphs[index].cell;
    return {0, static_cast<qreal>(index) * m_verticalCellAdvance, m_bounds.width(),
            m_verticalCellAdvance};
}

bool ScreenshotOcrTextLayout::fitSourceRows(qreal aspectRatio) {
    if (m_sourceRows.size() < 2 || m_text.trimmed().isEmpty()) {
        return false;
    }
    // Reserve a proportional share of the remaining text for every source row. Greedily
    // filling the early rows can leave just one word in a short final row, which cannot be
    // fitted well even though a balanced set of word boundaries would fill all source rows.
    const QFontMetricsF metrics(m_font);
    qreal remainingWidth = 0;
    for (const QRectF& row : m_sourceRows) {
        remainingWidth += row.width();
    }
    auto breaks = std::make_unique<QTextLayout>(m_text, m_font);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setUseDesignMetrics(true);
    breaks->setTextOption(option);
    breaks->beginLayout();
    for (int index = 0; index < m_sourceRows.size(); ++index) {
        auto line = breaks->createLine();
        if (!line.isValid()) {
            break;
        }
        const qreal advance = metrics.horizontalAdvance(m_text.mid(line.textStart()));
        const qreal width = index + 1 == m_sourceRows.size()
                                ? advance + metrics.height()
                                : advance * m_sourceRows[index].width() / remainingWidth;
        line.setLineWidth(std::max<qreal>(1, width));
        remainingWidth -= m_sourceRows[index].width();
    }
    breaks->endLayout();
    if (breaks->lineCount() != m_sourceRows.size()) {
        return false;
    }
    const auto last = breaks->lineAt(breaks->lineCount() - 1);
    if (last.textStart() + last.textLength() != m_text.size()) {
        return false;
    }

    std::vector<MeasuredSingleLineLayout> measured;
    qreal scale = std::numeric_limits<qreal>::max();
    qreal idealScale = std::numeric_limits<qreal>::max();
    for (int index = 0; index < breaks->lineCount(); ++index) {
        const auto line = breaks->lineAt(index);
        const QString text = m_text.mid(line.textStart(), line.textLength()).trimmed();
        if (text.isEmpty()) {
            return false;
        }
        auto row = createMeasuredSingleLineLayout(text, m_font);
        const QRectF& slot = m_sourceRows[index];
        const qreal heightScale = slot.height() / row.visualBounds.height();
        idealScale = std::min(idealScale, heightScale);
        scale =
            std::min({scale, heightScale, slot.width() * aspectRatio / row.visualBounds.width()});
        measured.push_back(std::move(row));
    }
    // Cap glyphs inside each slot without shrinking the slots or their line gaps.
    if (m_fontSizeCapRatio)
        scale = std::min(scale, *m_fontSizeCapRatio / m_font.pixelSize());
    // A substantially longer translation should reflow instead of becoming tiny in fixed rows.
    if (scale < idealScale * kOcrSourceRowMinimumScale) {
        return false;
    }
    std::vector<FittedRow> fitted;
    for (int index = 0; index < breaks->lineCount(); ++index) {
        const auto line = breaks->lineAt(index);
        const QRectF& source = m_sourceRows[index];
        const QRectF slot(source.x() * aspectRatio, source.y(), source.width() * aspectRatio,
                          source.height());
        auto& row = measured[static_cast<std::size_t>(index)];
        expandSourceLine(row, slot.width() / scale);
        int start = line.textStart();
        while (start < line.textStart() + line.textLength() && m_text[start].isSpace()) {
            ++start;
        }
        QTransform transform;
        transform.translate(slot.left(), slot.center().y() - row.visualBounds.height() * scale / 2);
        transform.scale(scale, scale);
        transform.translate(-row.visualBounds.left(), -row.visualBounds.top());
        fitted.push_back({start, static_cast<int>(row.layout->text().size()), std::move(row.layout),
                          transform, slot});
    }
    m_fittedRows = std::move(fitted);
    m_sourceRowScale = scale;
    m_layoutOrigin = {};
    m_bounds = QRectF(0, 0, aspectRatio, 1);
    return true;
}

bool ScreenshotOcrTextLayout::updateColors(const ScreenshotOcrLine& line,
                                           const QColor& defaultTextColor) {
    const auto color = line.readableInk(line.sourceTextColor, defaultTextColor);
    QVector<QColor> rowColors;
    if (usesSourceRows() && !m_sourceWords.isEmpty() &&
        m_sourceWords.size() == line.sourceLineTextColors.size()) {
        rowColors.resize(m_sourceRows.size());
        qsizetype row = -1;
        qreal largest = -1;
        for (const auto& word : std::as_const(m_sourceWords)) {
            if (word.row < 0 || word.row >= rowColors.size() || word.index < 0 ||
                word.index >= line.sourceLineTextColors.size())
                continue;
            if (word.row != row) {
                row = word.row;
                largest = -1;
            }
            const auto& ink = line.sourceLineTextColors.at(word.index);
            if (ink.isValid() && word.area > largest) {
                rowColors[row] = ink;
                largest = word.area;
            }
        }
        for (auto& ink : rowColors)
            if (ink.isValid())
                ink = line.readableInk(ink, defaultTextColor);
    }
    if (color == m_textColor && rowColors == m_sourceRowColors)
        return false;
    m_textColor = color;
    m_sourceRowColors = std::move(rowColors);
    return true;
}

void ScreenshotOcrTextLayout::configure(
    const QString& text, const QFont& font, const QColor& textColor,
    const ScreenshotOcrTextRange& selection, ScreenshotOcrTextDirection direction,
    qreal targetAspectRatio, bool paragraph, const SourceRows& sourceRows,
    std::optional<qreal> fontSizeCapRatio, std::optional<TranslationLayout> translation,
    std::optional<SmartMergeLayout> smartMerge) {
    m_sourceWords = sourceRows.words;
    m_sourceRowColors.clear();
    targetAspectRatio = std::max<qreal>(0.0, targetAspectRatio);
    const bool hasLayout = direction == ScreenshotOcrTextDirection::Vertical
                               ? !m_verticalGlyphs.empty() || text.isEmpty()
                               : m_layout != nullptr || usesSourceRows();
    const bool aspectRatioMatches =
        qFuzzyCompare(1.0 + m_targetAspectRatio, 1.0 + targetAspectRatio);
    if (hasLayout && m_text == text && m_font == font && m_direction == direction &&
        aspectRatioMatches && m_paragraph == paragraph && m_sourceRows == sourceRows.bounds &&
        m_fontSizeCapRatio == fontSizeCapRatio && m_translation == translation &&
        m_smartMerge == smartMerge) {
        m_textColor = textColor;
        m_selection = selection;
        return;
    }

    m_text = text;
    m_font = font;
    m_textColor = textColor;
    m_selection = selection;
    m_direction = direction;
    m_targetAspectRatio = targetAspectRatio;
    m_paragraph = paragraph;
    m_sourceRows = sourceRows.bounds;
    m_fontSizeCapRatio = fontSizeCapRatio;
    m_translation = translation;
    m_smartMerge = smartMerge;
    m_smartMergeScale = 0;
    m_sourceRowScale = 1.0;
    m_layout.reset();
    m_line = QTextLine();
    m_verticalGlyphs.clear();
    m_fittedRows.clear();
    m_reflowRows.clear();
    m_verticalColumns.clear();
    m_graphemeBoundaries.clear();
    m_verticalCellAdvance = 0.0;

    if (smartMerge) {
        fitSmartMerge(*smartMerge);
        updateGlyphRasterCacheability();
        return;
    }

    if (translation && direction == ScreenshotOcrTextDirection::Horizontal) {
        const QString display = translationDisplayText(text);
        bool wrap = paragraph || display.contains(QChar::LineSeparator);
        const auto measure = [&](qreal scale, qreal lineAdvance) {
            auto layout =
                wrap ? createWrappedLayout(display, font, translation->width / scale,
                                           translation->firstLineIndent / scale, lineAdvance)
                     : createSingleLineLayout(display, font);
            QRectF bounds = textLayoutInkBounds(*layout);
            if (translation->source && bounds.isValid()) {
                const auto first = layout->lineAt(0);
                const auto last = layout->lineAt(layout->lineCount() - 1);
                const qreal sourceTop =
                    first.ascent() - translation->source->inkAscentEm * font.pixelSize();
                const qreal sourceBottom =
                    last.y() + last.ascent() + translation->source->inkDescentEm * font.pixelSize();
                // Preserve explicit empty rows even when their glyphs have no ink.
                if (layout->lineCount() > 1) {
                    if (!hasVisibleCharacters(QStringView(display).first(first.textLength())))
                        bounds.setTop(std::min(bounds.top(), sourceTop));
                    if (!hasVisibleCharacters(QStringView(display).sliced(last.textStart())))
                        bounds.setBottom(std::max(bounds.bottom(), sourceBottom));
                }
                // Align the baseline using spare space. Accents or a change of script can
                // need that space even when the translated ink fits at full size.
                const qreal spare = std::max<qreal>(
                    0, translation->height / scale - bounds.height() - 2 * kOcrTextInkSafetyMargin);
                const qreal above = std::clamp(bounds.top() - sourceTop, 0.0, spare);
                const qreal below = std::clamp(sourceBottom - bounds.bottom(), 0.0, spare - above);
                bounds.adjust(0, -above, 0, below);
            } else {
                for (int i = 0; i < layout->lineCount(); ++i)
                    bounds = bounds.united(layout->lineAt(i).naturalTextRect());
            }
            bounds.adjust(-kOcrTextInkSafetyMargin, -kOcrTextInkSafetyMargin,
                          kOcrTextInkSafetyMargin, kOcrTextInkSafetyMargin);
            // Keep the paragraph's first-row indent even when the translation needs one row.
            if (paragraph)
                bounds.setLeft(std::min(bounds.left(), -kOcrTextInkSafetyMargin));
            return std::pair(std::move(layout), bounds);
        };
        auto [layout, bounds] = measure(1, translation->lineAdvance);
        std::unique_ptr<QTextLayout> singleLine;
        const QRectF singleBounds = bounds;
        if (!wrap && bounds.width() > translation->width) {
            // A single OCR box may have room for several translated rows at a larger size.
            singleLine = std::move(layout);
            wrap = true;
            std::tie(layout, bounds) = measure(1, 0);
        }
        const auto fits = [&](const QRectF& candidate, qreal scale) {
            return candidate.width() * scale <= translation->width &&
                   candidate.height() * scale <= translation->height;
        };
        if (wrap && !fits(bounds, 1)) {
            // Keep the source row rhythm when it fits. Otherwise use natural line height
            // before reducing the font, so sparse source rows leave room for additional text.
            if (translation->lineAdvance > QFontMetricsF(font).height())
                std::tie(layout, bounds) = measure(1, 0);
            if (!fits(bounds, 1)) {
                qreal low = 0;
                qreal high = 1;
                for (int iteration = 0; iteration < 16; ++iteration) {
                    const qreal scale = (low + high) / 2;
                    auto [candidate, candidateBounds] = measure(scale, 0);
                    if (fits(candidateBounds, scale)) {
                        low = scale;
                        layout = std::move(candidate);
                        bounds = candidateBounds;
                    } else {
                        high = scale;
                    }
                }
            }
        }
        if (singleLine) {
            const auto fittedScale = [&](const QRectF& ink) {
                return std::min(
                    {1.0, translation->width / ink.width(), translation->height / ink.height()});
            };
            if (fittedScale(singleBounds) >= fittedScale(bounds)) {
                layout = std::move(singleLine);
                bounds = singleBounds;
            }
        }
        m_layoutOrigin = -bounds.topLeft();
        m_bounds = QRectF(QPointF(), bounds.size());
        m_line = layout->lineAt(0);
        m_layout = std::move(layout);
        updateGlyphRasterCacheability();
        return;
    }

    if (direction == ScreenshotOcrTextDirection::Vertical) {
        m_graphemeBoundaries = graphemeBoundaries(text);
        const QFontMetricsF metrics(font);
        m_verticalCellAdvance = std::max<qreal>(1.0, metrics.height());
        qreal columnWidth = m_verticalCellAdvance;

        const int graphemeCount = std::max(0, static_cast<int>(m_graphemeBoundaries.size()) - 1);
        m_verticalGlyphs.reserve(static_cast<std::size_t>(graphemeCount));
        for (int index = 0; index < graphemeCount; ++index) {
            const int start = m_graphemeBoundaries.at(index);
            const int end = m_graphemeBoundaries.at(index + 1);
            bool rotated = false;
            const QString displayText = verticalDisplayText(text.mid(start, end - start), &rotated);
            auto glyph = createMeasuredSingleLineLayout(displayText, font);
            const QRectF inkBounds = glyph.visualBounds;
            const qreal orientedWidth = rotated ? inkBounds.height() : inkBounds.width();
            const qreal orientedHeight = rotated ? inkBounds.width() : inkBounds.height();
            columnWidth = std::max(columnWidth, orientedWidth);
            m_verticalCellAdvance = std::max(m_verticalCellAdvance, orientedHeight);
            m_verticalGlyphs.push_back(VerticalGlyph{
                start,
                end - start,
                rotated,
                std::move(glyph.layout),
                inkBounds,
            });
        }

        m_layoutOrigin = {};
        m_bounds = QRectF(0.0, 0.0, std::max<qreal>(1.0, columnWidth),
                          std::max<qreal>(1.0, m_verticalCellAdvance * graphemeCount));
        if (translation && fontSizeCapRatio && m_bounds.height() > translation->height) {
            // Keep the fewest columns that attain the largest size inside this OCR box.
            qreal bestScale =
                std::min(translation->height / m_bounds.height(), translation->width / columnWidth);
            int bestColumns = 1;
            for (int columns = 2; columns <= graphemeCount; ++columns) {
                const qreal widthScale = translation->width / (columnWidth * columns);
                if (widthScale <= bestScale)
                    break;
                const int rows = 1 + (graphemeCount - 1) / columns;
                const qreal scale = std::min(
                    {1.0, widthScale, translation->height / (m_verticalCellAdvance * rows)});
                if (scale > bestScale) {
                    bestColumns = columns;
                    bestScale = scale;
                }
                if (bestScale == 1)
                    break;
            }
            if (bestColumns > 1) {
                QVector<qreal> lefts(bestColumns);
                for (int i = 0; i < bestColumns; ++i)
                    lefts[i] = i * columnWidth;
                positionVerticalColumns(lefts, columnWidth);
            }
        }
    } else if (paragraph && targetAspectRatio > 0) {
        // Fit each source row independently of the erase margin, preserving its line gap.
        if (fitSourceRows(targetAspectRatio)) {
            updateGlyphRasterCacheability();
            return;
        }
        // Font ascent/descent and unused wrap width are not painted bounds. Use glyph ink for
        // both choosing the wrap and centering it in the same quad as the paragraph background.
        const auto visualBounds = [](const QTextLayout& layout) {
            QRectF bounds = textLayoutInkBounds(layout);
            if (!bounds.isValid() || bounds.isEmpty())
                bounds = layout.boundingRect();
            if (!bounds.isValid() || bounds.isEmpty())
                bounds = QRectF(0, 0, 1, 1);
            return bounds.adjusted(-kOcrTextInkSafetyMargin, -kOcrTextInkSafetyMargin,
                                   kOcrTextInkSafetyMargin, kOcrTextInkSafetyMargin);
        };
        const QFontMetricsF metrics(font);
        qreal low = std::max<qreal>(1, metrics.height());
        qreal high = std::max(low, metrics.horizontalAdvance(text) + metrics.height());
        qreal bestScale = 0;
        QRectF bestBounds;
        for (int iteration = 0; iteration < 20; ++iteration) {
            const qreal width = (low + high) / 2;
            auto layout = createWrappedLayout(text, font, width);
            const QRectF bounds = visualBounds(*layout);
            const qreal scale = std::min(targetAspectRatio / bounds.width(), 1.0 / bounds.height());
            if (scale > bestScale) {
                bestScale = scale;
                bestBounds = bounds;
                m_layout = std::move(layout);
            }
            if (bounds.width() / bounds.height() < targetAspectRatio)
                low = width;
            else
                high = width;
        }
        m_layoutOrigin = -bestBounds.topLeft();
        m_bounds = QRectF(QPointF(), bestBounds.size());
        m_line = m_layout->lineCount() > 0 ? m_layout->lineAt(0) : QTextLine();
    } else {
        MeasuredSingleLineLayout measured = createMeasuredSingleLineLayout(text, font);
        expandSourceLine(measured, targetAspectRatio * measured.visualBounds.height());
        m_layoutOrigin = -measured.visualBounds.topLeft();
        m_bounds = QRectF(0.0, 0.0, std::max<qreal>(1.0, measured.visualBounds.width()),
                          std::max<qreal>(1.0, measured.visualBounds.height()));
        m_line = measured.line;
        m_layout = std::move(measured.layout);
    }
    updateGlyphRasterCacheability();
}

void ScreenshotOcrTextLayout::updateGlyphRasterCacheability() {
    // FreeType's CFF stem darkening requests gamma-corrected destination blending even for
    // grayscale glyphs. A transparent foreground raster cannot reproduce an opaque backdrop.
    // Inspect the final shaped runs once, including fallback fonts, rather than on selection.
    m_glyphRasterCacheable = m_layout == nullptr || !glyphsUseCffOutlines(*m_layout);
    m_glyphRasterBounds = m_bounds;
    const auto includeOrigins = [&](const QTextLayout& layout, const QTransform& transform,
                                    const QPointF& origin = {}) {
        // QTextLine first truncates its logical drawing origin to 1/64 coordinates. Include
        // the resulting baselines as well as ink so re-centering cannot change their sign.
        const QPointF fixedOrigin(std::trunc(origin.x() * 64.0) / 64.0,
                                  std::trunc(origin.y() * 64.0) / 64.0);
        for (const auto& run : layout.glyphRuns()) {
            for (const QPointF& position : run.positions()) {
                const QPointF point = transform.map(position + fixedOrigin);
                m_glyphRasterBounds.setLeft(std::min(m_glyphRasterBounds.left(), point.x()));
                m_glyphRasterBounds.setTop(std::min(m_glyphRasterBounds.top(), point.y()));
                m_glyphRasterBounds.setRight(std::max(m_glyphRasterBounds.right(), point.x()));
                m_glyphRasterBounds.setBottom(std::max(m_glyphRasterBounds.bottom(), point.y()));
            }
        }
    };
    if (m_layout != nullptr) {
        includeOrigins(*m_layout, QTransform(), m_layoutOrigin);
    }
    for (const auto& row : m_fittedRows) {
        m_glyphRasterCacheable = m_glyphRasterCacheable && !glyphsUseCffOutlines(*row.layout);
        includeOrigins(*row.layout, row.transform);
    }
    for (std::size_t index = 0; index < m_verticalGlyphs.size(); ++index) {
        const auto& glyph = m_verticalGlyphs[index];
        if (!glyph.layout)
            continue;
        m_glyphRasterCacheable = m_glyphRasterCacheable && !glyphsUseCffOutlines(*glyph.layout);
        QTransform transform;
        const QPointF center = verticalCell(index).center();
        transform.translate(center.x(), center.y());
        if (glyph.rotated) {
            transform.rotate(90.0);
        }
        includeOrigins(*glyph.layout, transform, -glyph.inkBounds.center());
    }
}

void ScreenshotOcrTextLayout::setSelection(const ScreenshotOcrTextRange& selection) {
    if (m_selection.start == selection.start && m_selection.length == selection.length) {
        return;
    }
    m_selection = selection;
}

int ScreenshotOcrTextLayout::cursorPositionAt(const QPointF& itemPosition) const {
    if (usesSourceRows()) {
        const FittedRow* closest = &m_fittedRows.front();
        qreal distance = std::numeric_limits<qreal>::max();
        for (const auto& row : m_fittedRows) {
            const qreal delta = std::abs(row.bounds.center().y() - itemPosition.y());
            if (delta < distance) {
                distance = delta;
                closest = &row;
            }
        }
        const QPointF position = closest->transform.inverted().map(itemPosition);
        return closest->textStart + closest->layout->lineAt(0).xToCursor(
                                        position.x(), QTextLine::CursorBetweenCharacters);
    }
    if (m_direction == ScreenshotOcrTextDirection::Vertical) {
        if (!m_verticalColumns.isEmpty()) {
            const auto distance = [&](const VerticalColumn& column) {
                const auto rect = verticalCell(static_cast<std::size_t>(column.start));
                return std::abs(rect.center().x() - itemPosition.x());
            };
            const auto closest = std::ranges::min_element(m_verticalColumns, {}, distance);
            const auto row =
                static_cast<int>(std::clamp(std::round(itemPosition.y() / m_verticalCellAdvance),
                                            0.0, static_cast<qreal>(closest->length)));
            const auto& glyph = m_verticalGlyphs[static_cast<std::size_t>(
                closest->start + std::min(row, closest->length - 1))];
            return row == closest->length ? glyph.textStart + glyph.textLength : glyph.textStart;
        }
        if (m_graphemeBoundaries.isEmpty() || m_verticalCellAdvance <= 0.0) {
            return 0;
        }
        const int boundaryIndex = qBound(0, qRound(itemPosition.y() / m_verticalCellAdvance),
                                         static_cast<int>(m_graphemeBoundaries.size()) - 1);
        return m_graphemeBoundaries.at(boundaryIndex);
    }
    if (!m_reflowRows.isEmpty()) {
        const auto distance = [&](const QRectF& row) {
            const qreal y = itemPosition.y();
            return std::abs(std::clamp(y, row.top(), row.bottom()) - y);
        };
        const auto row = std::ranges::min_element(m_reflowRows, {}, distance);
        const auto line = m_layout->lineAt(static_cast<int>(row - m_reflowRows.begin()));
        return qBound(0, line.xToCursor(itemPosition.x(), QTextLine::CursorBetweenCharacters),
                      static_cast<int>(m_text.size()));
    }
    if (!m_line.isValid()) {
        return 0;
    }
    const qreal layoutX = itemPosition.x() - m_layoutOrigin.x();
    if (m_layout != nullptr && m_layout->lineCount() > 1) {
        const qreal y = itemPosition.y() - m_layoutOrigin.y();
        for (int i = 0; i < m_layout->lineCount(); ++i) {
            const auto line = m_layout->lineAt(i);
            if (y < line.y() + line.height() || i + 1 == m_layout->lineCount())
                return qBound(0, line.xToCursor(layoutX, QTextLine::CursorBetweenCharacters),
                              static_cast<int>(m_text.size()));
        }
    }
    return qBound(0, m_line.xToCursor(layoutX, QTextLine::CursorBetweenCharacters),
                  static_cast<int>(m_text.size()));
}

QRectF ScreenshotOcrTextLayout::boundingRect() const {
    return m_bounds;
}

QVector<ScreenshotTextAnnotationFragment>
screenshotTextLayoutAnnotationFragments(const QTextLayout& layout, int start, int end,
                                        int textOffset) {
    return screenshotTextLayoutAnnotationFragments(layout, layout.text(), start, end, textOffset);
}

QVector<ScreenshotTextAnnotationFragment>
screenshotTextLayoutAnnotationFragments(const QTextLayout& layout, const QString& text, int start,
                                        int end, int textOffset) {
    QVector<ScreenshotTextAnnotationFragment> result;
    start = qBound(0, start, static_cast<int>(text.size()));
    end = qBound(start, end, static_cast<int>(text.size()));
    if (end <= start)
        return result;
    // QTextLayout already owns Unicode cursor attributes for this shaped line. Reuse them
    // across styled runs instead of segmenting the full source string for every interval.
    if (!layout.isValidCursorPosition(start))
        start = layout.previousCursorPosition(start);
    if (!layout.isValidCursorPosition(end))
        end = layout.nextCursorPosition(end);
    const auto firstLine = layout.lineForTextPosition(start);
    const auto lastLine = layout.lineForTextPosition(end - 1);
    if (!firstLine.isValid() || !lastLine.isValid())
        return result;
    for (int index = firstLine.lineNumber(); index <= lastLine.lineNumber(); ++index) {
        const QTextLine line = layout.lineAt(index);
        const int rowStart = std::max(start, line.textStart());
        const int rowEnd = std::min(end, line.textStart() + line.textLength());
        if (!line.isValid() || rowEnd <= rowStart)
            continue;
        QVector<QRectF> cells;
        // A bidi boundary has two cursor locations. Glyph-run bounds use Qt's native
        // selection geometry and retain the correct edge of each selected script run.
        // At least one retrieval array is required: Qt filters glyph runs that report
        // isEmpty(), even when their native selection bounding rectangle is populated.
        for (const auto& run :
             line.glyphRuns(rowStart, rowEnd - rowStart, QTextLayout::RetrieveGlyphIndexes)) {
            const QRectF bounds = run.boundingRect();
            if (std::isfinite(bounds.left()) && std::isfinite(bounds.width()) &&
                bounds.width() > 0.0001)
                cells.push_back(QRectF(bounds.left(), line.y(), bounds.width(), line.height()));
        }
        // Tabs have no glyph run. Retain their text advance while excluding inline objects
        // and structural separators, which are deliberately absent from annotation ink.
        const auto rowText = QStringView(text).sliced(rowStart, rowEnd - rowStart);
        for (qsizetype tab = rowText.indexOf(QLatin1Char('\t')); tab >= 0;
             tab = rowText.indexOf(QLatin1Char('\t'), tab + 1)) {
            const int position = rowStart + static_cast<int>(tab);
            const qreal first = line.cursorToX(position);
            const qreal last = line.cursorToX(position + 1);
            if (std::isfinite(first) && std::isfinite(last) && std::abs(last - first) > 0.0001)
                cells.push_back(
                    QRectF(std::min(first, last), line.y(), std::abs(last - first), line.height()));
        }
        std::sort(cells.begin(), cells.end(), [](const QRectF& left, const QRectF& right) {
            return left.left() < right.left();
        });
        for (const QRectF& cell : cells) {
            if (!result.isEmpty() && result.back().range.start == textOffset + rowStart &&
                result.back().range.end == textOffset + rowEnd &&
                std::abs(result.back().rect.top() - cell.top()) < 0.0001 &&
                cell.left() <= result.back().rect.right() + 0.01) {
                result.back().rect = result.back().rect.united(cell);
            } else {
                result.push_back({{0, textOffset + rowStart, textOffset + rowEnd},
                                  cell,
                                  {},
                                  line.y() + line.ascent()});
            }
        }
    }
    return result;
}

QVector<ScreenshotTextAnnotationFragment>
ScreenshotOcrTextLayout::rangeFragments(const ScreenshotOcrTextRange& range) const {
    QVector<ScreenshotTextAnnotationFragment> result;
    const int start = qBound(0, range.start, static_cast<int>(m_text.size()));
    const int end = static_cast<int>(
        qBound(qint64(start), qint64(range.start) + range.length, qint64(m_text.size())));
    if (end <= start)
        return result;
    if (m_direction == ScreenshotOcrTextDirection::Vertical) {
        if (!m_verticalColumns.isEmpty()) {
            for (const auto& column : m_verticalColumns) {
                QRectF selected;
                int from = end;
                int to = start;
                for (int cell = column.start; cell < column.start + column.length; ++cell) {
                    const auto& glyph = m_verticalGlyphs[static_cast<std::size_t>(cell)];
                    if (start < glyph.textStart + glyph.textLength && end > glyph.textStart) {
                        selected = selected.united(glyph.cell);
                        from = std::min(from, std::max(start, glyph.textStart));
                        to = std::max(to, std::min(end, glyph.textStart + glyph.textLength));
                    }
                }
                if (!selected.isValid())
                    continue;
                QTransform orientedToLayout;
                orientedToLayout.translate(selected.right(), 0.0);
                orientedToLayout.rotate(90.0);
                result.push_back({{0, from, to},
                                  QRectF(selected.top(), 0, selected.height(), selected.width()),
                                  orientedToLayout,
                                  selected.width() * 0.8});
            }
            return result;
        }
        int first = -1;
        int last = -1;
        for (int index = 0; index < static_cast<int>(m_verticalGlyphs.size()); ++index) {
            const auto& glyph = m_verticalGlyphs.at(static_cast<std::size_t>(index));
            if (start < glyph.textStart + glyph.textLength && end > glyph.textStart) {
                if (first < 0)
                    first = index;
                last = index;
            }
        }
        if (first >= 0) {
            // Rotation puts text advance on local x while keeping the beneath side on +y.
            QTransform orientedToLayout;
            orientedToLayout.translate(m_bounds.width(), 0.0);
            orientedToLayout.rotate(90.0);
            result.push_back({{0, start, end},
                              QRectF(first * m_verticalCellAdvance, 0.0,
                                     (last - first + 1) * m_verticalCellAdvance, m_bounds.width()),
                              orientedToLayout,
                              m_bounds.width() * 0.8});
        }
        return result;
    }
    if (usesSourceRows()) {
        for (const auto& row : m_fittedRows) {
            auto fragments = screenshotTextLayoutAnnotationFragments(
                *row.layout, std::max(0, start - row.textStart),
                std::min(row.textLength, end - row.textStart), row.textStart);
            for (auto& fragment : fragments) {
                fragment.rect =
                    fragment.rect.intersected(row.transform.inverted().mapRect(row.bounds));
                if (fragment.rect.isEmpty())
                    continue;
                fragment.localToSource *= row.transform;
                result.push_back(std::move(fragment));
            }
        }
        return result;
    }
    if (!m_layout)
        return result;
    result = screenshotTextLayoutAnnotationFragments(*m_layout, start, end);
    const auto layoutToText = QTransform::fromTranslate(m_layoutOrigin.x(), m_layoutOrigin.y());
    for (auto& fragment : result) {
        if (!m_reflowRows.isEmpty()) {
            const auto line = m_layout->lineForTextPosition(fragment.range.start);
            const auto& row = m_reflowRows[line.lineNumber()];
            fragment.rect.setTop(row.top());
            fragment.rect.setBottom(row.bottom());
        }
        fragment.rect = fragment.rect.intersected(m_bounds.translated(-m_layoutOrigin));
        fragment.localToSource *= layoutToText;
    }
    result.removeIf([](const auto& fragment) { return fragment.rect.isEmpty(); });
    return result;
}

void ScreenshotOcrTextLayout::paint(QPainter* painter, const QColor& selectionBackground,
                                    const QColor& selectionForeground, PaintMode mode) const {
    const bool selectionOnly = mode == PaintMode::SelectionOnly;
    const bool selectionBackgroundVisible = mode != PaintMode::TextOnly;
    if (painter == nullptr || m_text.isEmpty() || (selectionOnly && m_selection.empty())) {
        return;
    }

    painter->save();
    painter->setClipRect(m_bounds, Qt::IntersectClip);
    painter->setRenderHint(QPainter::TextAntialiasing, true);
    // Visibility is a paint policy, independent of cached background colors
    // that may have chosen an opaque contrasting color during text layout.
    const QColor textColor = selectionOnly ? QColor(Qt::transparent) : m_textColor;
    const QColor selectedTextColor = selectionOnly ? QColor(Qt::transparent) : selectionForeground;
    // A transparent text brush still makes Qt position and rasterize glyphs. Selection-only
    // paints suppress text at QTextLayout and QPainter entry points, retaining just backgrounds.
    painter->setPen(selectionOnly ? QPen(Qt::NoPen) : QPen(textColor));

    if (m_direction == ScreenshotOcrTextDirection::Vertical) {
        const int selectionStart = qBound(0, m_selection.start, static_cast<int>(m_text.size()));
        const int selectionEnd = qBound(selectionStart, selectionStart + m_selection.length,
                                        static_cast<int>(m_text.size()));
        for (std::size_t index = 0; index < m_verticalGlyphs.size(); ++index) {
            const VerticalGlyph& glyph = m_verticalGlyphs.at(index);
            const int glyphEnd = glyph.textStart + glyph.textLength;
            const bool selected = selectionStart < glyphEnd && selectionEnd > glyph.textStart;
            if (selected && selectionBackgroundVisible) {
                painter->fillRect(verticalCell(index), selectionBackground);
            }
        }

        if (selectionOnly) {
            painter->restore();
            return;
        }

        for (std::size_t index = 0; index < m_verticalGlyphs.size(); ++index) {
            const VerticalGlyph& glyph = m_verticalGlyphs.at(index);
            if (glyph.layout == nullptr) {
                continue;
            }
            const int glyphEnd = glyph.textStart + glyph.textLength;
            const bool selected = selectionStart < glyphEnd && selectionEnd > glyph.textStart;
            QVector<QTextLayout::FormatRange> formats;
            QTextLayout::FormatRange textFormat;
            textFormat.start = 0;
            textFormat.length = static_cast<int>(glyph.layout->text().size());
            textFormat.format.setForeground(QBrush(selected ? selectedTextColor : textColor));
            formats.push_back(textFormat);

            painter->save();
            const QPointF center = verticalCell(index).center();
            painter->translate(center.x(), center.y());
            if (glyph.rotated) {
                painter->rotate(90.0);
            }
            glyph.layout->draw(painter, -glyph.inkBounds.center(), formats);
            painter->restore();
        }
        painter->restore();
        return;
    }

    if (usesSourceRows()) {
        qsizetype rowIndex = 0;
        for (const auto& row : m_fittedRows) {
            QVector<QTextLayout::FormatRange> formats;
            const int start = std::max(row.textStart, m_selection.start);
            const int end =
                std::min(row.textStart + row.textLength, m_selection.start + m_selection.length);
            if (end > start) {
                QTextLayout::FormatRange selected;
                selected.start = start - row.textStart;
                selected.length = end - start;
                selected.format.setBackground(QBrush(
                    selectionBackgroundVisible ? selectionBackground : QColor(Qt::transparent)));
                selected.format.setForeground(selectionOnly ? QBrush(Qt::NoBrush)
                                                            : QBrush(selectedTextColor));
                formats.push_back(selected);
            }
            painter->save();
            if (!selectionOnly && rowIndex < m_sourceRowColors.size() &&
                m_sourceRowColors[rowIndex].isValid())
                painter->setPen(m_sourceRowColors[rowIndex]);
            painter->setClipRect(row.bounds, Qt::IntersectClip);
            painter->setTransform(row.transform, true);
            row.layout->draw(painter, {}, formats);
            painter->restore();
            ++rowIndex;
        }
        painter->restore();
        return;
    }

    if (m_layout == nullptr) {
        painter->restore();
        return;
    }

    if (m_smartMerge && selectionBackgroundVisible && !m_selection.empty()) {
        for (const auto& fragment : rangeFragments(m_selection))
            painter->fillRect(fragment.localToSource.mapRect(fragment.rect), selectionBackground);
        if (selectionOnly) {
            painter->restore();
            return;
        }
    }
    QVector<QTextLayout::FormatRange> formats;
    // The painter pen supplies ordinary text. Overlapping whole-line foreground selections
    // make QTextLayout skip the later selected foreground or draw glyphs twice at AA edges.
    if (!m_selection.empty()) {
        QTextLayout::FormatRange range;
        range.start = qBound(0, m_selection.start, static_cast<int>(m_text.size()));
        range.length = qBound(0, m_selection.length, static_cast<int>(m_text.size()) - range.start);
        range.format.setBackground(QBrush(selectionBackgroundVisible && !m_smartMerge
                                              ? selectionBackground
                                              : QColor(Qt::transparent)));
        range.format.setForeground(selectionOnly ? QBrush(Qt::NoBrush) : QBrush(selectedTextColor));
        formats.push_back(range);
    }

    m_layout->draw(painter, m_layoutOrigin, formats);
    painter->restore();
}

bool configureScreenshotOcrTextLayout(ScreenshotOcrTextLayout& layout,
                                      const ScreenshotOcrLine& line,
                                      const QTransform& canvasToOutput, QFont font,
                                      const QColor& defaultTextColor,
                                      const ScreenshotOcrTextRange& selection,
                                      QTransform* textToOutput, qreal* fittedFontPixelSize) {
    if (fittedFontPixelSize)
        *fittedFontPixelSize = 0;
    if (line.fontSizeCapRatio &&
        (!std::isfinite(*line.fontSizeCapRatio) || *line.fontSizeCapRatio <= 0))
        return false;
    for (const QPointF& point : line.quad) {
        if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
            return false;
    }
    const QString& text = line.text;
    if (text.isEmpty() || line.quad.size() != 4 || textToOutput == nullptr) {
        return false;
    }
    // Fit once in the source canvas. Zoom, output resolution and other view transforms
    // scale both the reference OCR and its translation after shaping and line breaking.
    const QSizeF box = quadSize(line.quad);
    const QSizeF outputBox =
        canvasToOutput.isIdentity() ? box : quadSize(canvasToOutput.map(line.quad));
    if (box.isEmpty() || !std::isfinite(box.width()) || !std::isfinite(box.height()) ||
        outputBox.isEmpty() || !std::isfinite(outputBox.width()) ||
        !std::isfinite(outputBox.height()) || !canvasToOutput.isInvertible())
        return false;
    const qreal crossAxisSize = crossAxis(box, line.direction);
    const qreal outputScale = crossAxis(outputBox, line.direction) / crossAxisSize;
    const bool translated = line.fontSizeCapRatio.has_value() || line.translationStreaming();
    font.setPixelSize(line.smartMergeTranslation
                          ? kSmartMergeShapingPixelSize
                          : std::max(kOcrTextLayoutMinPixelSize, qCeil(crossAxisSize * 2.0)));
    font.setHintingPreference(QFont::PreferNoHinting);
    // Transformed OCR glyphs are also painted into transparent device rasters. LCD coverage
    // depends on the opaque destination and cannot be reused across selection backgrounds.
    // Keep direct widget painting and cached glyphs on the same grayscale coverage path.
    font.setStyleStrategy(QFont::StyleStrategy(font.styleStrategy() | QFont::NoSubpixelAntialias));
    // Start from natural spacing. Only horizontal source rows fit spacing to the detected width.
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0);
    font.setWordSpacing(0);
    const QColor textColor = line.readableInk(line.sourceTextColor, defaultTextColor);
    if (line.smartMergeTranslation) {
        QTransform boxToCanvas;
        if (!quadTransform(line.quad, box.width(), box.height(), &boxToCanvas))
            return false;
        bool invertible = false;
        const QTransform canvasToBox = boxToCanvas.inverted(&invertible);
        if (!invertible)
            return false;
        auto geometry = smartMergeGeometry(line, box, canvasToBox);
        if (!line.translationRect.isEmpty()) {
            const auto& rect = line.translationRect;
            const QPointF origin(rect.x() * box.width(), rect.y() * box.height());
            geometry.box = QSizeF(box.width() * rect.width(), box.height() * rect.height());
            for (auto& center : geometry.sourceCenters)
                center -= line.direction == ScreenshotOcrTextDirection::Vertical ? origin.x()
                                                                                 : origin.y();
            boxToCanvas.translate(origin.x(), origin.y());
        }
        layout.configure(text, font, textColor, selection, line.direction, 0, line.paragraph, {},
                         {}, {}, geometry);
        const qreal scale = layout.smartMergeScale();
        if (!(scale > 0))
            return false;
        *textToOutput = QTransform::fromScale(scale, scale) * boxToCanvas * canvasToOutput;
        if (fittedFontPixelSize)
            *fittedFontPixelSize = layout.fontPixelSize() * scale * outputScale;
        return true;
    }
    const auto normalizedRows = normalizedOcrSourceRows(line);
    const auto& sourceRows = normalizedRows.bounds;
    // Detector quads are estimates of source ink. Use their full height for text; the larger
    // source-pixel erase margin belongs only to screenshotocrvisuals and cannot inflate fonts.
    QPolygonF textFitQuad = line.displayQuad();
    if (translated && line.translationRect.isEmpty() && !sourceRows.isEmpty()) {
        // Reserve the original first baseline and row margins in the quad's own coordinates.
        // First-line indentation is applied by the layout; later rows use the full block width.
        const auto& first = sourceRows.first();
        QTransform projection;
        if (!quadTransform(line.quad, 1, 1, &projection))
            return false;
        const qreal top = first.top();
        const auto& last = sourceRows.last();
        const qreal bottom = last.bottom();
        textFitQuad = projection.map(QPolygonF({{0, top}, {1, top}, {1, bottom}, {0, bottom}}));
    }
    const QSizeF target = quadSize(textFitQuad);
    const qreal targetWidth = target.width();
    const qreal targetHeight = target.height();
    const qreal targetAspectRatio = targetHeight > 0.0 ? targetWidth / targetHeight : 0.0;
    qreal maximumScale = line.fontSizeCapRatio
                             ? *line.fontSizeCapRatio * crossAxisSize / font.pixelSize()
                             : std::numeric_limits<qreal>::max();
    std::optional<ScreenshotOcrTextLayout::TranslationLayout> translation;
    Qt::Alignment alignment = line.direction == ScreenshotOcrTextDirection::Vertical
                                  ? Qt::AlignTop | Qt::AlignHCenter
                                  : Qt::AlignLeft | Qt::AlignVCenter;
    if (translated) {
        if (line.direction == ScreenshotOcrTextDirection::Vertical) {
            alignment = Qt::AlignTop | Qt::AlignHCenter;
        } else {
            alignment = Qt::AlignLeft | (line.paragraph ? Qt::AlignTop : Qt::AlignVCenter);
            if (!line.sourceTextMetrics || !line.fontSizeCapRatio) {
                const qreal rowHeight = sourceRows.isEmpty()
                                            ? box.height()
                                            : box.height() * sourceRows.first().height();
                maximumScale = std::min(maximumScale, rowHeight / (QFontMetricsF(font).height() +
                                                                   2 * kOcrTextInkSafetyMargin));
            }
        }
        qreal firstLineIndent = 0;
        qreal lineAdvance = 0;
        if (!sourceRows.isEmpty()) {
            firstLineIndent = sourceRows.first().left() * box.width() / maximumScale;
        }
        if (sourceRows.size() > 1) {
            QVector<qreal> advances;
            for (int index = 1; index < sourceRows.size(); ++index)
                advances.push_back(sourceRows[index].top() - sourceRows[index - 1].top());
            std::sort(advances.begin(), advances.end());
            lineAdvance = advances[advances.size() / 2] * box.height() / maximumScale;
        }
        translation = ScreenshotOcrTextLayout::TranslationLayout{
            targetWidth / maximumScale, targetHeight / maximumScale, firstLineIndent, lineAdvance,
            line.sourceTextMetrics};
    }
    layout.configure(text, font, textColor, selection, line.direction, targetAspectRatio,
                     line.paragraph, normalizedRows, line.fontSizeCapRatio, translation);
    if (layout.usesSourceRows())
        layout.updateColors(line, defaultTextColor);

    const QRectF sourceBounds = layout.boundingRect();
    QTransform transform;
    qreal fittedScale = 0;
    // Source-row glyphs are capped inside their slots, preserving the original row positions.
    if (layout.usesSourceRows())
        maximumScale = std::numeric_limits<qreal>::max();
    if (!aspectFitQuadTransform(layout.usesSourceRows() ? line.quad : textFitQuad,
                                sourceBounds.width(), sourceBounds.height(), &transform,
                                maximumScale, &fittedScale, alignment)) {
        return false;
    }
    *textToOutput = transform * canvasToOutput;
    if (fittedFontPixelSize)
        *fittedFontPixelSize = layout.fontPixelSize() * fittedScale * outputScale;
    return true;
}

ScreenshotOcrSourceTextMetrics ScreenshotOcrTextLayout::sourceTextMetrics() const {
    if (m_direction == ScreenshotOcrTextDirection::Vertical) {
        qreal width = 0;
        for (const auto& glyph : m_verticalGlyphs) {
            if (hasVisibleCharacters(QStringView(m_text).mid(glyph.textStart, glyph.textLength)))
                width = std::max(width, glyph.rotated ? glyph.inkBounds.height()
                                                      : glyph.inkBounds.width());
        }
        // Source vertical cells include the safety margin on both sides of each glyph.
        return {m_verticalCellAdvance / m_font.pixelSize(), 0, 0,
                std::max<qreal>(0, width - 2 * kOcrTextInkSafetyMargin) / m_font.pixelSize()};
    }
    const auto* layout = usesSourceRows() ? m_fittedRows.front().layout.get() : m_layout.get();
    if (!layout || layout->lineCount() == 0)
        return {};
    const auto first = layout->lineAt(0);
    const QRectF ink = textLayoutInkBounds(first);
    const QFont font = layout->font();
    const qreal em = font.pixelSize();
    QVector<qreal> heights;
    if (ink.isValid())
        heights.push_back(ink.height());
    if (usesSourceRows()) {
        for (std::size_t i = 1; i < m_fittedRows.size(); ++i)
            heights.push_back(textLayoutInkBounds(*m_fittedRows[i].layout).height());
    } else {
        for (int i = 1; i < layout->lineCount(); ++i)
            heights.push_back(textLayoutInkBounds(layout->lineAt(i)).height());
    }
    return {font.letterSpacingType() == QFont::AbsoluteSpacing ? font.letterSpacing() / em : 0,
            (first.ascent() - ink.top()) / em, (ink.bottom() - first.ascent()) / em,
            median(std::move(heights)) / em};
}

void prepareScreenshotOcrTranslationLayout(QVector<ScreenshotOcrLine>& translation,
                                           const QVector<ScreenshotOcrLine>& source,
                                           const QVector<QVector<int>>& sourceIndices,
                                           const QFont& font, bool smartMerge) {
    for (auto& line : translation)
        line.smartMergeTranslation = smartMerge;
    const auto measured = [&](const ScreenshotOcrLine& line) {
        return line.fontSizeCapRatio && line.sourceTextMetrics &&
               line.sourceTextMetrics->measuredFont == font;
    };
    if (translation.size() != sourceIndices.size() || std::ranges::all_of(translation, measured))
        return;
    QVector<qreal> fontSizes(source.size(), 0);
    QVector<ScreenshotOcrSourceTextMetrics> metrics(source.size());
    ScreenshotOcrTextLayout layout;
    for (int index = 0; index < source.size(); ++index) {
        auto original = source[index];
        if (!hasVisibleCharacters(original.text))
            continue;
        original.fontSizeCapRatio.reset();
        original.textState = ScreenshotOcrTextState::Source;
        original.smartMergeTranslation = false;
        QTransform transform;
        if (configureScreenshotOcrTextLayout(layout, original, {}, font, Qt::black, {}, &transform,
                                             &fontSizes[index]))
            metrics[index] = layout.sourceTextMetrics();
    }
    for (int index = 0; index < translation.size(); ++index) {
        auto& line = translation[index];
        if (measured(line))
            continue;
        const qreal thickness = crossAxis(quadSize(line.quad), line.direction);
        if (!std::isfinite(thickness) || thickness <= 0)
            continue;
        QVector<WeightedMetric> sizes;
        QVector<WeightedMetric> spacings;
        QVector<WeightedMetric> inkThicknesses;
        ScreenshotOcrSourceTextMetrics firstRow;
        for (const int sourceIndex : sourceIndices[index]) {
            if (sourceIndex >= 0 && sourceIndex < fontSizes.size() &&
                std::isfinite(fontSizes[sourceIndex]) && fontSizes[sourceIndex] > 0) {
                if (sizes.isEmpty())
                    firstRow = metrics[sourceIndex];
                // A footnote or punctuation split into many OCR boxes should carry only
                // its share of the line's occupied width (height for a vertical column).
                const auto& row = source[sourceIndex];
                const QSizeF box = quadSize(row.quad);
                const qreal extent = row.direction == ScreenshotOcrTextDirection::Vertical
                                         ? box.height()
                                         : box.width();
                sizes.push_back({fontSizes[sourceIndex], extent});
                spacings.push_back({metrics[sourceIndex].spacingEm, extent});
                if (metrics[sourceIndex].inkThicknessEm > 0)
                    inkThicknesses.push_back(
                        {fontSizes[sourceIndex] * metrics[sourceIndex].inkThicknessEm, extent});
            }
        }
        if (sizes.isEmpty())
            continue;
        const qreal fontSize = medianByExtent(sizes);
        line.fontSizeCapRatio = fontSize / thickness;
        firstRow.spacingEm = medianByExtent(spacings);
        firstRow.inkThicknessEm = medianByExtent(inkThicknesses) / fontSize;
        firstRow.measuredFont = font;
        line.sourceTextMetrics = firstRow;
    }
}
