#include "snow_shot/presentation/screenshotocrtextlayout.h"

#include "snow_shot/presentation/screenshotocrtranslationspace.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
int failures = 0;
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        ++failures;
    }
}

QPolygonF quad(const QRectF& rect) {
    return {rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()};
}

QImage paint(ScreenshotOcrTextLayout& layout, const QTransform& transform) {
    QImage image(1000, 220, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setTransform(transform);
    layout.paint(&painter);
    return image;
}

QVector<QRect> paintedRows(const QImage& image) {
    QVector<QRect> rows;
    for (int y = 0; y < image.height(); ++y) {
        QRect scan;
        for (int x = 0; x < image.width(); ++x)
            if (image.pixelColor(x, y).alpha() > 48)
                scan = scan.united(QRect(x, y, 1, 1));
        if (scan.isEmpty())
            continue;
        if (!rows.isEmpty() && y == rows.last().bottom() + 1)
            rows.back() = rows.back().united(scan);
        else
            rows.push_back(scan);
    }
    return rows;
}

void smartMergeReflowsMoreRowsAtTheAverageInkHeight() {
    ScreenshotOcrLine line;
    line.smartMergeTranslation = true;
    line.text = QStringLiteral("HHHHHHHH HHHHHHHH HHHHHHHH HHHHHHHH HHHHHHHH");
    const QRectF box(20, 20, 162, 158);
    line.quad = quad(box);
    line.sourceLineQuads = {quad(QRectF(83, 20, 97, 12)), quad(QRectF(20, 55, 84, 14)),
                            quad(QRectF(109, 55, 73, 14)), quad(QRectF(20, 90, 130, 20)),
                            quad(QRectF(20, 144, 115, 34))};
    const auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(
        configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform, &size),
        "Smart Merge paragraph must fit");
    const auto preview = paint(layout, transform);
    const auto rows = paintedRows(preview);
    require(rows.size() == 5, "four source rows must allow five full-width translated rows");
    if (rows.size() != 5)
        return;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        require(std::abs(rows[i].height() - 20) <= 1 && rows[i].width() > 100 &&
                    std::abs(rows[i].left() - box.left()) <= 1,
                "every row, including the former indent, uses the full width at the ink cap");
        if (i > 0)
            require(std::abs(rows[i].top() - rows[i - 1].top() - (box.height() - 20) / 4) < 2 &&
                        rows[i].top() - rows[i - 1].bottom() > size * 0.2,
                    "extra rows tighten the source advance just enough to fit at the target size");
    }
    require(std::abs((rows.first().top() + rows.last().bottom() + 1) / 2.0 - box.center().y()) < 1,
            "the paragraph is vertically centered");
    const auto fragments = layout.rangeFragments({0, static_cast<int>(line.text.size())});
    require(fragments.size() == rows.size(), "selection exposes each reflowed row");
    if (!fragments.isEmpty()) {
        const auto& last = fragments.last();
        require(layout.cursorPositionAt(last.rect.center()) >= last.range.start,
                "clicking visible ink in the last row finds its text");
    }
    line.textState = ScreenshotOcrTextState::StreamingTranslation;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform) &&
                paint(layout, transform) == preview,
            "equal Smart Merge preview and final text paint identically");
    QTransform output;
    output.translate(210, 10).scale(1.5, 1.5).rotate(24);
    QTransform rotated;
    require(configureScreenshotOcrTextLayout(layout, line, output, font, Qt::black, {}, &rotated) &&
                rotated == transform * output,
            "zoom and rotation must compose with the fitted paragraph");
}

void smartMergeKeepsAlignmentAndBlankRows() {
    const auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const QRectF box(20, 20, 220, 165);
    ScreenshotOcrLine line;
    line.smartMergeTranslation = true;
    line.quad = quad(box);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    for (const auto alignment : {Qt::AlignLeft, Qt::AlignHCenter, Qt::AlignRight}) {
        line.sourceLineQuads = {quad(QRectF(20, 20, 220, 18))};
        for (const auto& [width, top] : {std::pair(100, 70), std::pair(140, 167)}) {
            const qreal spare = box.width() - width;
            const qreal offset = alignment == Qt::AlignLeft      ? 0
                                 : alignment == Qt::AlignHCenter ? spare / 2
                                                                 : spare;
            line.sourceLineQuads.push_back(quad(QRectF(box.left() + offset, top, width, 18)));
        }
        line.text = QStringLiteral("HHHH\r\n\t\t\nHH");
        const auto configure = [&] {
            return configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {},
                                                    &transform);
        };
        require(configure(), "explicit and blank rows must configure");
        const auto rows = paintedRows(paint(layout, transform));
        require(rows.size() == 2, "blank rows take space without painting glyphs");
        if (rows.size() != 2)
            continue;
        for (const auto& row : rows) {
            const qreal error = alignment == Qt::AlignLeft ? row.left() - box.left()
                                : alignment == Qt::AlignRight
                                    ? row.right() + 1 - box.right()
                                    : (row.left() + row.right() + 1) / 2.0 - box.center().x();
            require(std::abs(error) < 2, "each visible row preserves the source alignment");
        }
        const auto fragments = layout.rangeFragments({0, static_cast<int>(line.text.size())});
        require(fragments.size() == 2 && fragments.last().range.start == 9,
                "CRLF and the blank row preserve logical selection offsets");
        line.text = QStringLiteral("HHHH\nHH");
        require(configure(), "consecutive visible rows must configure");
        const auto withoutBlank = paintedRows(paint(layout, transform));
        require(withoutBlank.size() == 2 &&
                    rows.last().top() - rows.first().top() >
                        withoutBlank.last().top() - withoutBlank.first().top() + 10,
                "a blank row reserves a full font line height");
        line.text.append(u'\u2029');
        require(configure(), "trailing empty row must configure");
        const auto trailingBlank = paintedRows(paint(layout, transform));
        require(trailingBlank.size() == 2 && trailingBlank == withoutBlank &&
                    transform.mapRect(layout.boundingRect()).bottom() >
                        trailingBlank.last().bottom() + 10,
                "a trailing blank row reserves space after the anchored visible rows");
    }
}

void smartMergeMatchesPaintedSourceTypeAcrossScripts() {
    auto font = QGuiApplication::font();
    font.setPixelSize(22);
    const QString original = QStringLiteral("Image compression and layout Agyp");
    const qreal width = QFontMetricsF(font).horizontalAdvance(original);
    QVector<ScreenshotOcrLine> source;
    ScreenshotOcrLine paragraph;
    paragraph.quad = quad(QRectF(20, 18, width, 116));
    paragraph.paragraph = true;
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal sourceSize = 0;
    QVector<QRect> reference;
    for (const int top : {18, 53, 102}) {
        ScreenshotOcrLine row;
        row.quad = quad(QRectF(20, top, width, 32));
        row.text = original;
        require(configureScreenshotOcrTextLayout(layout, row, {}, font, Qt::black, {}, &transform,
                                                 &sourceSize),
                "render the OCR reference row");
        reference += paintedRows(paint(layout, transform));
        paragraph.sourceLineQuads.push_back(row.quad);
        source.push_back(row);
    }
    require(reference.size() == 3 && reference.front().height() < 27,
            "width-limited source ink must be visibly smaller than its detector boxes");
    if (reference.size() != 3)
        return;

    QVector<ScreenshotOcrLine> overlay{paragraph};
    prepareScreenshotOcrTranslationLayout(overlay, source, {{0, 1, 2}}, font, true);
    auto& line = overlay.front();
    const QString mixed = QStringLiteral("图像压缩 8K");
    line.text = QStringList{mixed, mixed, mixed}.join(u'\n');
    qreal size = 0;
    const auto render = [&] {
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &size),
                "render the source-matched translation");
        return paintedRows(paint(layout, transform));
    };
    const auto rows = render();
    require(rows.size() == reference.size() && std::abs(size - sourceSize) < 0.01,
            "fitting mixed-script rows keep the effective OCR font size");
    if (rows.size() != reference.size())
        return;
    for (int i = 0; i < rows.size(); ++i) {
        require(std::abs(rows[i].center().y() - reference[i].center().y()) <= 1 &&
                    paragraph.sourceLineQuads[i].boundingRect().toAlignedRect().contains(rows[i]),
                "mixed-script glyphs retain their natural height on the original row centers");
    }
    const qreal fittingSize = size;
    line.text = mixed;
    const auto shortRow = render();
    require(shortRow.size() == 1 && std::abs(shortRow.first().top() - rows.first().top()) <= 1 &&
                std::abs(size - fittingSize) < 0.01,
            "a shorter translation starts on the same row and leaves empty space below");
    line.text = QStringLiteral("使用 8K 图像时，选择“压缩”即可。应用此设置后，仍可调整输出质量。");
    for (const auto state :
         {ScreenshotOcrTextState::Translated, ScreenshotOcrTextState::StreamingTranslation}) {
        line.textState = state;
        for (const qreal zoom : {1.0, 2.0}) {
            const auto output = QTransform::fromScale(zoom, zoom);
            require(
                configureScreenshotOcrTextLayout(layout, line, output, font, Qt::black, {},
                                                 &transform, &size) &&
                    std::abs(size / zoom - sourceSize) < 0.01,
                "a fitting soft-wrapped translation keeps its source size during preview and zoom");
            const auto wrapped = paintedRows(paint(layout, transform * output.inverted()));
            require(wrapped.size() >= 2 && wrapped.size() <= reference.size() &&
                        paragraph.quad.boundingRect().toAlignedRect().contains(
                            wrapped.first().united(wrapped.last())),
                    "mixed-script text wraps within the original paragraph");
        }
    }
    line.textState = ScreenshotOcrTextState::Translated;
    line.text = (mixed + u'\n').repeated(7) + mixed;
    const auto overflow = render();
    require(overflow.size() == 8 && size < fittingSize && overflow.front().top() >= 17 &&
                overflow.back().bottom() <= 134,
            "overflowing translations keep every line inside the box at a smaller size");
}

void smartMergeFitsInkAtDifferentHeights() {
    ScreenshotOcrLine line;
    line.smartMergeTranslation = true;
    line.quad = quad(QRectF(20, 20, 140, 90));
    line.sourceLineQuads = {quad(QRectF(20, 20, 140, 36)), quad(QRectF(20, 74, 140, 36))};
    line.text = QStringLiteral("HHHH\n----\nHHHH\n----\nHHHH");
    const auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(
        configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform, &size),
        "a tall translation must shrink to fit while keeping all of its rows");
    const auto rows = paintedRows(paint(layout, transform));
    require(rows.size() == 5, "font fitting preserves each explicitly broken row");
    if (rows.size() != 5)
        return;
    require(rows.first().height() < 36 && rows[1].height() < rows.first().height() / 2 &&
                std::abs(rows.first().top() - 20) <= 1 &&
                std::abs(rows.last().bottom() + 1 - 110) <= 1,
            "the paragraph uses the largest size that fits its actual mixed ink heights");
    for (qsizetype i = 1; i < rows.size(); ++i)
        require(std::abs(rows[i].top() - rows[i - 1].bottom() - 1 - size * 0.2) < 2,
                "small glyphs and tall glyphs have the same visible line gap");
}

void smartMergeBalancesVerticalColumnsAndWhitespace() {
    ScreenshotOcrLine line;
    line.smartMergeTranslation = true;
    line.direction = ScreenshotOcrTextDirection::Vertical;
    line.text = QStringLiteral("HHHHH \r\n\n\t HHHHH");
    line.quad = quad(QRectF(20, 20, 160, 138));
    line.sourceLineQuads = {quad(QRectF(20, 20, 13, 100)), quad(QRectF(70, 20, 15, 108)),
                            quad(QRectF(148, 20, 32, 138))};
    const auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const auto configure = [&] {
        return configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform);
    };
    require(configure(), "vertical Smart Merge lays out the whole paragraph");
    const auto columns = layout.rangeFragments({0, static_cast<int>(line.text.size())});
    require(columns.size() == 3, "vertical Smart Merge uses the minimum three columns");
    if (columns.size() != 3)
        return;
    const auto rectFor = [](const ScreenshotTextAnnotationFragment& cell) {
        return cell.localToSource.mapRect(cell.rect);
    };
    const auto first = rectFor(columns.first());
    const auto second = rectFor(columns[1]);
    const auto third = rectFor(columns.last());
    require(first.left() > second.left() && second.left() > third.left() &&
                first.top() == second.top() && third.top() == first.top() &&
                first.height() == second.height() &&
                std::abs(3 * second.height() - 4 * third.height()) < 0.001,
            "eleven cells are balanced 4, 4, 3 from the right edge with equal top alignment");
    const QRectF paintedBox = transform.mapRect(first.united(second).united(third));
    require(std::abs(transform.mapRect(first).center().x() - 164) < 0.001 &&
                std::abs(transform.mapRect(second).center().x() - 77.5) < 0.001 &&
                std::abs(transform.mapRect(third).left() - 20) < 0.001 &&
                std::abs(paintedBox.top() - 20) < 0.001 &&
                std::abs(transform.mapRect(first).width() - 20) < 0.001 &&
                paintedBox.bottom() <= 158.001,
            "columns retain source centers, clamping the leftmost ink inside the paragraph");
    require(columns[1].range.start == 4 && columns[1].range.end == 13 &&
                layout.rangeFragments({5, 6}).size() == 1 &&
                layout.cursorPositionAt(second.topLeft() + QPointF(second.width() / 2, 0)) == 4,
            "vertical cells preserve offsets and identify the clicked column");
    const auto withWhitespace = paint(layout, transform);
    line.text = QStringLiteral("HHHHH HHHHH");
    require(configure() && paint(layout, transform) == withWhitespace,
            "vertical whitespace collapses to one ordinary blank cell");
    line.text = QStringLiteral("HH");
    require(configure(), "a short vertical translation must configure");
    const auto shortColumn = layout.rangeFragments({0, 2});
    require(shortColumn.size() == 1 &&
                std::abs(transform.mapRect(rectFor(shortColumn.first())).center().x() - 164) <
                    0.001,
            "a short vertical translation begins in the rightmost source column");
}

void smartMergeKeepsVerticalSourceFontSize() {
    ScreenshotOcrLine original;
    original.direction = ScreenshotOcrTextDirection::Vertical;
    original.text = QStringLiteral("HHHHHHHH");
    original.quad = quad(QRectF(20, 16, 44, 155));
    const auto font = QGuiApplication::font();
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    const auto inkWidth = [&](const ScreenshotOcrLine& line) {
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &size),
                "render a vertical source or translated column");
        QRect ink;
        for (const auto& row : paintedRows(paint(layout, transform)))
            ink = ink.united(row);
        return ink.width();
    };
    const int sourceWidth = inkWidth(original);
    const qreal sourceSize = size;
    QVector<ScreenshotOcrLine> overlay{original};
    prepareScreenshotOcrTranslationLayout(overlay, {original}, {{0}}, font, true);
    overlay[0].text = QStringLiteral("图");
    const int translatedWidth = inkWidth(overlay[0]);
    require(sourceWidth > 0 && sourceWidth < 30 && translatedWidth > 0 &&
                translatedWidth <= original.quad.boundingRect().width() &&
                std::abs(size - sourceSize) < 0.01,
            "a fitting upright glyph keeps the font size of its rotated source");
}

void invisibleRunsDoNotIncreaseOcrInkHeight() {
    QFont font = QGuiApplication::font();
    font.setPixelSize(64);
    ScreenshotOcrTextLayout layout;
    const auto height = [&](const QString& text) {
        layout.configure(text, font, Qt::black, {}, ScreenshotOcrTextDirection::Horizontal, 0,
                         false);
        return layout.sourceTextMetrics().inkThicknessEm;
    };
    const auto reference = height(QStringLiteral("HH"));
    // Isolating the space forces a separate shaping run even on systems without a CJK font.
    require(reference > 0 &&
                std::abs(height(QStringLiteral("H\u2067 \u2069H")) - reference) < 0.001,
            "a whitespace-only run between visible glyphs must not add a font line box");
}

void sourceTextFillsWideQuadsAtFullHeight() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Readable text: Agyp");
    line.quad = quad(QRectF(20, 30, 800, 30));
    QFont font = QGuiApplication::font();
    font.setLetterSpacing(QFont::AbsoluteSpacing, 12);
    font.setWordSpacing(20);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(
        configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform, &size),
        "source text must configure");
    const QRectF fitted = transform.mapRect(layout.boundingRect());
    require(std::abs(fitted.height() - 30) < 0.001 && std::abs(fitted.left() - 20) < 0.001,
            "source text must use the full estimated ink height and align to the left edge");
    require(std::abs(fitted.right() - 820) < 1,
            "source text must reach the end of a wide detection quad");
    const qreal spacingEm = layout.sourceTextMetrics().spacingEm;
    line.quad = quad(QRectF(20, 30, 900, 30));
    qreal widerSize = 0;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                             &widerSize),
            "wider source text must configure");
    const QRectF wider = transform.mapRect(layout.boundingRect());
    require(std::abs(size - widerSize) < 0.001 && std::abs(wider.left() - fitted.left()) < 0.001 &&
                std::abs(wider.right() - 920) < 1 &&
                layout.sourceTextMetrics().spacingEm > spacingEm,
            "increasing the target width must add spacing while preserving the size and anchor");
    line.quad = quad(QRectF(20, 30, 60, 30));
    qreal narrowerSize = 0;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                             &narrowerSize),
            "narrow source text must configure");
    require(narrowerSize < size && transform.mapRect(layout.boundingRect()).width() <= 60.001,
            "source text must shrink uniformly only when its natural width overflows");
    const QPointF start = transform.map(QPointF());
    const QPointF x = transform.map(QPointF(1, 0)) - start;
    const QPointF y = transform.map(QPointF(0, 1)) - start;
    require(std::abs(std::hypot(x.x(), x.y()) - std::hypot(y.x(), y.y())) < 0.001,
            "width-constrained glyphs must retain their aspect ratio");

    line.quad = quad(QRectF(20, 30, 1.0e12, 30));
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform) &&
                layout.sourceTextMetrics().spacingEm == 0,
            "a width beyond Qt's text coordinate range must retain natural spacing");
}

void sourceTextFillsModeratelyWiderQuads() {
    const QFont font = QGuiApplication::font();
    const auto check = [&](const QString& text, qreal extraWidthEm) {
        ScreenshotOcrLine line;
        line.text = text;
        ScreenshotOcrTextLayout layout;
        QTransform transform;
        line.quad = quad(QRectF(20, 30, 800, 30));
        qreal fullSize = 0;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &fullSize),
                "source text must configure at full height");
        line.quad = quad(QRectF(20, 30, 30, 30));
        qreal constrainedSize = 0;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &constrainedSize) &&
                    constrainedSize > 0 && constrainedSize < fullSize,
                "a narrow quad must uniformly scale the text with its natural spacing");
        if (constrainedSize <= 0)
            return;
        const qreal naturalWidth = 30 * fullSize / constrainedSize;
        const qreal targetWidth = naturalWidth + extraWidthEm * fullSize;
        line.quad = quad(QRectF(20, 30, targetWidth, 30));
        qreal fittedSize = 0;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &fittedSize),
                "source text must configure in a moderately wider quad");
        const QRectF fitted = transform.mapRect(layout.boundingRect());
        require(std::abs(fitted.left() - 20) < 0.001 && std::abs(fittedSize - fullSize) < 0.001,
                "added spacing must preserve the left anchor and font size");
        require(fitted.width() <= targetWidth + 0.001 &&
                    fitted.width() >= targetWidth - 0.03 * fullSize,
                "added spacing must approach the requested width without overflowing");
    };
    check(QStringLiteral("Agyp Agyp"), 0.125);
    check(QStringLiteral("\u6bcf\u884c14\u7ef4\u51e0\u4f55\u4fe1\u606f"), 0.75);
}

void sourceRowsKeepTheirBoxesAndSelection() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Agyp Agyp Agyp Agyp Agyp Agyp Agyp Agyp");
    line.paragraph = true;
    line.quad = quad(QRectF(20, 20, 824, 80));
    line.sourceLineQuads = {quad(QRectF(20, 20, 800, 30)), quad(QRectF(44, 70, 800, 30))};
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const QFont font = QGuiApplication::font();
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform) &&
                layout.usesSourceRows(),
            "short source rows must retain their original slots with added spacing");
    const auto fragments = layout.rangeFragments({0, static_cast<int>(line.text.size())});
    require(fragments.size() == 2, "selected source text must retain both visual rows");
    const auto baseline = paint(layout, transform);
    for (const auto& quad : line.sourceLineQuads) {
        const QRect bounds = quad.boundingRect().toRect();
        const auto hasInk = [&](int left, int right) {
            for (int x = left; x < right; ++x) {
                for (int y = bounds.top(); y <= bounds.bottom(); ++y) {
                    if (qAlpha(baseline.pixel(x, y)) > 32)
                        return true;
                }
            }
            return false;
        };
        require(hasInk(bounds.left(), bounds.left() + 3) &&
                    hasInk(bounds.right() - 2, bounds.right() + 1),
                "each paragraph row must paint near both ends of its original slot");
    }
    layout.setSelection({0, static_cast<int>(line.text.size())});
    layout.setSelection({});
    require(paint(layout, transform) == baseline, "selection must not alter source glyph layout");
}

void verticalSourceTextDoesNotStretchItsSpacing() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("\u7530\u7530");
    line.direction = ScreenshotOcrTextDirection::Vertical;
    line.quad = quad(QRectF(20, 20, 24, 120));
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const QFont font = QGuiApplication::font();
    qreal size = 0;
    require(
        configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform, &size),
        "vertical source text must configure");
    const auto original = paint(layout, transform);
    const auto originalSize = size;
    line.quad = quad(QRectF(20, 20, 24, 150));
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                             &size) &&
                std::abs(size - originalSize) < 0.001 && paint(layout, transform) == original,
            "unused column height must not stretch vertical glyph spacing or change font size");
}

void translationRetainsSourceSizeAndBaseline() {
    ScreenshotOcrLine source;
    source.text = QStringLiteral("Readable text with descenders Agyp");
    source.quad = quad(QRectF(20, 30, 800, 30));
    QVector<ScreenshotOcrLine> translation{source};
    translation[0].text = QStringLiteral("Agyp");
    const QFont font = QGuiApplication::font();
    prepareScreenshotOcrTranslationLayout(translation, {source}, {{0}}, font);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(configureScreenshotOcrTextLayout(layout, translation[0], {}, font, Qt::black, {},
                                             &transform, &size),
            "short translation must configure");
    const auto shortSize = size;
    translation[0].text = source.text;
    require(configureScreenshotOcrTextLayout(layout, translation[0], {}, font, Qt::black, {},
                                             &transform, &size) &&
                std::abs(size - shortSize) < 0.001,
            "short and fitting translations must preserve the source font cap");
    require(layout.sourceTextMetrics().spacingEm == 0,
            "translation must retain natural spacing after source fitting changes");
}

void originalBoxAllowsTheBaselineToMoveBeforeShrinking() {
    QFont font = QGuiApplication::font();
    font.setPixelSize(32);
    ScreenshotOcrLine source;
    source.text = QStringLiteral("gggggggg");
    source.quad = quad(QRectF(20, 20, QFontMetricsF(font).horizontalAdvance(source.text), 32));
    QVector<ScreenshotOcrLine> translated{source};
    prepareScreenshotOcrTranslationLayout(translated, {source}, {{0}}, font);
    auto& line = translated.first();
    line.text = QStringLiteral("É");
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    const qreal sourceSize = line.fontSizeCapRatio.value_or(0) * 32;
    for (const auto state :
         {ScreenshotOcrTextState::Translated, ScreenshotOcrTextState::StreamingTranslation}) {
        line.textState = state;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &size) &&
                    sourceSize > 0 && std::abs(size - sourceSize) < 0.01,
                "a fitting accent can use the space previously occupied by source descenders");
        const auto rows = paintedRows(paint(layout, transform));
        require(!rows.isEmpty() &&
                    source.quad.boundingRect().toRect().contains(rows.first().united(rows.last())),
                "the translated accent stays inside the original box");
    }
    line.text.prepend(u'\n');
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                             &size) &&
                size < sourceSize * 0.8,
            "an explicit blank row still consumes space when fitting the translation");
}

void longSingleLineTranslationWrapsAtEveryZoom() {
    ScreenshotOcrLine source;
    source.text = QStringLiteral("OCR source");
    source.quad = quad(QRectF(20, 30, 150, 32));
    const QFont font = QGuiApplication::font();
    QVector<ScreenshotOcrLine> translation{source};
    prepareScreenshotOcrTranslationLayout(translation, {source}, {{0}}, font);
    auto& line = translation.front();
    line.text = QStringLiteral("Long translation ").repeated(6).trimmed();
    const auto length = static_cast<int>(line.text.size());
    ScreenshotOcrTextLayout layout;
    for (const auto state :
         {ScreenshotOcrTextState::Translated, ScreenshotOcrTextState::StreamingTranslation}) {
        line.textState = state;
        for (const qreal zoom : {0.5, 1.0, 2.0}) {
            QTransform transform;
            qreal size = 0;
            const auto output = QTransform::fromScale(zoom, zoom);
            require(configureScreenshotOcrTextLayout(layout, line, output, font, Qt::black, {},
                                                     &transform, &size),
                    "long translation must configure at every zoom");
            const auto rows = layout.rangeFragments({0, length});
            require(rows.size() >= 2 && rows.first().baseline < rows.last().baseline &&
                        size > 6 * zoom,
                    "a translation requiring tiny single-line text must wrap at a larger size");
            if (!rows.isEmpty()) {
                const auto last = rows.last();
                const auto start = QPointF(last.rect.left(), last.rect.center().y());
                require(layout.cursorPositionAt(last.localToSource.map(start)) >= last.range.start,
                        "clicking a wrapped row must locate its text");
            }
        }
    }
}

void originalBoxUsesAvailableHeightBeforeShrinking(QFont font) {
    ScreenshotOcrLine source;
    source.text = QStringLiteral("MMMMMM");
    font.setPixelSize(24);
    const QFontMetricsF metrics(font);
    const qreal width = metrics.horizontalAdvance(source.text);
    const qreal height = 4 * metrics.height();
    source.quad = quad(QRectF(20, 20, width, height));
    QVector<ScreenshotOcrLine> translated{source};
    prepareScreenshotOcrTranslationLayout(translated, {source}, {{0}}, font);
    auto& line = translated.front();
    line.text = QStringLiteral("MMMMM MMMMM");
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    for (const auto state :
         {ScreenshotOcrTextState::StreamingTranslation, ScreenshotOcrTextState::Translated}) {
        line.textState = state;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &size) &&
                    std::abs(size - line.fontSizeCapRatio.value_or(0) * height) < 0.01 &&
                    paintedRows(paint(layout, transform)).size() >= 2,
                "a single source box with ample height must wrap at the source font size");
    }
    line.quad = quad(QRectF(20, 20, width, 10));
    line.fontSizeCapRatio = size / 10;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform) &&
                paintedRows(paint(layout, transform)).size() == 1,
            "keep one row when wrapping yields a smaller font");
}

void smallOcrFragmentsDoNotSetTheParagraphFont() {
    const QFont font = QGuiApplication::font();
    for (const bool vertical : {false, true}) {
        const auto box = [&](qreal along, qreal across, qreal length, qreal thickness) {
            return quad(vertical ? QRectF(across, along, thickness, length)
                                 : QRectF(along, across, length, thickness));
        };
        ScreenshotOcrLine body;
        body.quad = box(0, 0, 155, 25);
        body.direction = vertical ? ScreenshotOcrTextDirection::Vertical
                                  : ScreenshotOcrTextDirection::Horizontal;
        body.text = QStringLiteral("Body type");
        QVector<ScreenshotOcrLine> source{body};
        for (const int offset : {160, 172, 184}) {
            auto marker = body;
            marker.quad = box(offset, 0, 8, 8);
            marker.text = QStringLiteral("3");
            source.push_back(marker);
        }
        ScreenshotOcrLine paragraph = body;
        paragraph.paragraph = true;
        paragraph.quad = box(0, 0, 200, 65);
        paragraph.text = QStringLiteral("正文");
        for (const auto& row : source)
            paragraph.sourceLineQuads.push_back(row.quad);
        QVector<ScreenshotOcrLine> translated{paragraph};
        prepareScreenshotOcrTranslationLayout(translated, source, {{0, 1, 2, 3}}, font, true);
        ScreenshotOcrTextLayout layout;
        QTransform transform;
        qreal expected = 0;
        qreal size = 0;
        require(configureScreenshotOcrTextLayout(layout, body, {}, font, Qt::black, {}, &transform,
                                                 &expected) &&
                    configureScreenshotOcrTextLayout(layout, translated.front(), {}, font,
                                                     Qt::black, {}, &transform, &size) &&
                    std::abs(size - expected) < 0.01,
                "small OCR fragments must not outweigh the body of a translated row or column");
    }
}

void originalVerticalBoxUsesAvailableWidthBeforeShrinking() {
    ScreenshotOcrLine source;
    source.direction = ScreenshotOcrTextDirection::Vertical;
    source.quad = quad(QRectF(20, 20, 100, 96));
    source.text = QStringLiteral("原文排版");
    const QFont font = QGuiApplication::font();
    QVector<ScreenshotOcrLine> translated{source};
    prepareScreenshotOcrTranslationLayout(translated, {source}, {{0}}, font);
    auto& line = translated.first();
    line.text = QStringLiteral("一二三四五六七八九十");
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    for (const auto state :
         {ScreenshotOcrTextState::StreamingTranslation, ScreenshotOcrTextState::Translated}) {
        line.textState = state;
        require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                 &size) &&
                    std::abs(size - *line.fontSizeCapRatio * 100) < 0.01,
                "an original vertical box must use spare width before shrinking");
        const auto columns = layout.rangeFragments({0, static_cast<int>(line.text.size())});
        const auto cell = [](const ScreenshotTextAnnotationFragment& column) {
            return column.localToSource.mapRect(column.rect);
        };
        require(
            columns.size() >= 2 && cell(columns.first()).left() > cell(columns.last()).left() &&
                layout.cursorPositionAt(cell(columns.last()).topLeft()) ==
                    columns.last().range.start &&
                source.quad.boundingRect()
                    .adjusted(-0.01, -0.01, 0.01, 0.01)
                    .contains(transform.mapRect(layout.boundingRect())),
            "wrapped vertical text must fit the box with right-to-left selection and hit testing");
    }
}

void outputTransformsPreserveReferenceAndTranslatedLayout() {
    const QFont font = QGuiApplication::font();
    for (const bool vertical : {false, true}) {
        ScreenshotOcrLine original;
        original.direction = vertical ? ScreenshotOcrTextDirection::Vertical
                                      : ScreenshotOcrTextDirection::Horizontal;
        original.quad = quad(vertical ? QRectF(17, 11, 25, 142) : QRectF(17, 11, 143, 26));
        original.text = QStringLiteral("Testing a source row");
        QVector<ScreenshotOcrLine> translated{original};
        prepareScreenshotOcrTranslationLayout(translated, {original}, {{0}}, font);
        translated.front().text = QStringLiteral("混合排版 8K 文本与标点。");
        for (const auto& line : {original, translated.front()}) {
            ScreenshotOcrTextLayout layout;
            QTransform reference;
            require(
                configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &reference),
                "fit the source-space reference");
            const auto bounds = layout.boundingRect();
            const auto em = layout.fontPixelSize();
            for (const auto& output : {QTransform::fromScale(0.4, 0.4), QTransform::fromScale(2, 2),
                                       QTransform().translate(19, 26).rotate(23).scale(2, 1.5)}) {
                QTransform fitted;
                require(
                    configureScreenshotOcrTextLayout(layout, line, output, font, Qt::black, {},
                                                     &fitted) &&
                        layout.fontPixelSize() == em && layout.boundingRect() == bounds &&
                        fitted == reference * output,
                    "zoom and export transforms must map the same OCR and translation geometry");
            }
        }
    }
}

void narrowTranslationKeepsLineBreaksAtEveryZoom() {
    ScreenshotOcrLine source;
    source.text = QStringLiteral("Short label");
    source.quad = quad(QRectF(20, 30, 73, 9));
    const QFont font = QGuiApplication::font();
    QVector<ScreenshotOcrLine> translation{source};
    prepareScreenshotOcrTranslationLayout(translation, {source}, {{0}}, font);
    auto& line = translation.front();
    line.text = QStringLiteral("The same text flows after a transform");
    const auto length = static_cast<int>(line.text.size());
    ScreenshotOcrTextLayout layout;
    QVector<QPair<int, int>> originalRanges;
    qreal originalSize = 0;
    for (const qreal zoom : {1.0, 0.5, 1.25, 2.0}) {
        QTransform transform;
        qreal size = 0;
        require(configureScreenshotOcrTextLayout(layout, line, QTransform::fromScale(zoom, zoom),
                                                 font, Qt::black, {}, &transform, &size),
                "a narrow translation must configure at every zoom");
        QVector<QPair<int, int>> ranges;
        for (const auto& fragment : layout.rangeFragments({0, length}))
            ranges.push_back({fragment.range.start, fragment.range.end});
        if (zoom == 1.0) {
            originalRanges = ranges;
            originalSize = size;
        }
        require(!originalRanges.isEmpty() && ranges == originalRanges &&
                    std::abs(size / zoom - originalSize) < 0.001,
                "zoom must preserve the break positions and source-space font size");
    }
}

void translationKeepsHardBreaksAndCompactsOverflowingRows() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("First row\r\nSecond row\nThird row");
    const auto length = static_cast<int>(line.text.size());
    const QFont font = QGuiApplication::font();
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const auto checkRows = [&] {
        const auto rows = layout.rangeFragments({0, length});
        require(rows.size() == 3 && rows[0].range.start == 0 && rows[1].range.start == 11 &&
                    rows[2].range.start == 22 && rows[0].baseline < rows[1].baseline &&
                    rows[1].baseline < rows[2].baseline && rows[2].range.end == length,
                "explicit CRLF and LF must create rows and preserve selection offsets");
    };
    line.quad = quad(QRectF(20, 20, 300, 70));
    line.fontSizeCapRatio = 16.0 / 70;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "a single source box with explicit translation breaks must configure");
    checkRows();

    line.paragraph = true;
    line.quad = quad(QRectF(20, 20, 300, 120));
    line.sourceLineQuads = {quad(QRectF(20, 20, 300, 24)), quad(QRectF(20, 116, 300, 24))};
    line.fontSizeCapRatio = 16.0 / 120;
    qreal size = 0;
    require(
        configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform, &size),
        "a merged translation with widely spaced source rows must configure");
    checkRows();
    require(std::abs(size - 16) < 0.01,
            "additional translated rows should tighten spacing before shrinking the font");
}

int coloredPixels(const QImage& image, const QColor& color, const QRect& area) {
    int count = 0;
    const QRect bounds = area.intersected(image.rect());
    for (int y = bounds.top(); y <= bounds.bottom(); ++y)
        for (int x = bounds.left(); x <= bounds.right(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.alpha() >= 180 && std::abs(pixel.red() - color.red()) <= 3 &&
                std::abs(pixel.green() - color.green()) <= 3 &&
                std::abs(pixel.blue() - color.blue()) <= 3)
                ++count;
        }
    return count;
}

void sourceColorsPaintWithoutChangingSelectionOrShaping() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Colored readable text");
    line.quad = quad(QRectF(20, 20, 700, 30));
    line.backgroundFillColor = Qt::white;
    line.sourceTextColor = QColor(20, 40, 190);
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const QFont font = QGuiApplication::font();
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "colored source text must configure");
    auto image = paint(layout, transform);
    require(coloredPixels(image, line.sourceTextColor, image.rect()) > 30,
            "estimated ink must override the black/white contrast fallback");
    const auto bounds = layout.boundingRect();
    line.sourceTextColor = QColor(190, 30, 25);
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "a color-only update must configure");
    image = paint(layout, transform);
    require(coloredPixels(image, line.sourceTextColor, image.rect()) > 30 &&
                layout.boundingRect() == bounds,
            "cached shaping must accept a new color without moving glyphs");
    layout.setSelection({0, static_cast<int>(line.text.size())});
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setTransform(transform);
        layout.paint(&painter, Qt::yellow, Qt::green);
    }
    require(coloredPixels(image, Qt::green, image.rect()) > 30 &&
                coloredPixels(image, line.sourceTextColor, image.rect()) == 0,
            "selection foreground must still override source ink");
    layout.setSelection({});
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setTransform(transform);
        layout.paint(&painter, Qt::yellow, Qt::green,
                     ScreenshotOcrTextLayout::PaintMode::SelectionOnly);
    }
    require(coloredPixels(image, line.sourceTextColor, image.rect()) == 0,
            "selection-only overlays must never reveal estimated text");
    line.sourceTextColor = QColor();
    line.backgroundFillColor = Qt::black;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "uncertain source text must configure");
    image = paint(layout, transform);
    require(coloredPixels(image, Qt::white, image.rect()) > 30,
            "uncertain text must retain the existing dark-background fallback");
}

void lowContrastInkFallsBackAgainstTheRenderedFill() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Readable caption");
    line.quad = quad(QRectF(20, 20, 360, 40));
    line.sourceTextColor = Qt::white;
    line.backgroundFillColor = QColor(253, 253, 253);
    line.smartMergeTranslation = true;
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const auto paints = [&](const QColor& expected) {
        if (!configureScreenshotOcrTextLayout(layout, line, {}, QGuiApplication::font(), Qt::red,
                                              {}, &transform))
            return false;
        const auto image = paint(layout, transform);
        return coloredPixels(image, expected, image.rect()) > 30;
    };
    require(paints(Qt::black), "near-white fills must not hide white merged translations");
    line.smartMergeTranslation = false;
    line.sourceTextColor = QColor(27, 32, 40);
    line.backgroundFillColor = line.sourceTextColor;
    require(paints(Qt::white), "dark ink matching the fill must render white");
    line.backgroundFillColor = QColor(238, 240, 245);
    require(paints(line.sourceTextColor), "a fill change must restore readable source ink");
    line.backgroundFillColor = Qt::white;
    line.sourceTextColor = QColor(148, 148, 148);
    require(paints(line.sourceTextColor), "ink just above 3:1 must retain its source color");
    line.sourceTextColor = QColor(149, 149, 149);
    require(paints(line.sourceTextColor), "crossing 3:1 on a flat fill must not turn gray black");
    line.sourceTextColor = QColor(196, 198, 200);
    const auto adjusted = line.readableInk(line.sourceTextColor, Qt::black);
    require(adjusted.red() > 175 && adjusted.red() < adjusted.blue() &&
                adjusted.blue() < line.sourceTextColor.blue() && paints(adjusted),
            "faint colored ink should darken just enough while retaining its tint");
    line.backgroundFillColor = Qt::black;
    line.sourceTextColor = QColor(75, 75, 75);
    require(paints(line.sourceTextColor), "muted light strokes must also survive a dark fill");
    line.sourceTextColor = QColor(52, 52, 52);
    const auto lighter = line.readableInk(line.sourceTextColor, Qt::black);
    require(lighter == QColor(64, 64, 64) && paints(lighter),
            "faint strokes on black should brighten to the first gray above 2:1");
    line.backgroundFillColor = QColor();
    require(paints(line.sourceTextColor), "an unknown background must preserve source ink");
    line.blurredBackground = {0.85, 0.97};
    line.sourceTextColor = QColor(141, 142, 143);
    require(paints(line.sourceTextColor), "a slight blur shadow must not erase muted source ink");
    require(line.readableInk({}, line.sourceTextColor) == Qt::black,
            "a theme color without source evidence still needs full contrast");
    line.blurredBackground = {0.25, 0.8};
    line.sourceTextColor = Qt::blue;
    require(paints(Qt::black), "contrast must be sufficient even on the darker side of the blur");
    line.blurredBackground = {0.4, 0.8};
    require(paints(Qt::blue), "a readable colored caption must keep its original ink on blur");
    line.sourceTextColor = QColor();
    require(paints(Qt::black), "a low-contrast theme color must also adapt to a light blur");
}

void strengtheningFaintInkKeepsItsPolarity() {
    const auto gray = [](int value) { return QColor(value, value, value); };
    require(screenshotOcrContrastingTextColor(gray(127), gray(175)) == gray(184),
            "light ink on mid-gray must brighten even when black has greater contrast");
    require(screenshotOcrContrastingTextColor(gray(110), gray(73)) == gray(65),
            "dark ink on mid-gray must darken even when white has greater contrast");
    require(screenshotOcrContrastingTextColor(gray(188), gray(251)) == Qt::black,
            "when even white is too faint, use the stronger fallback");
}

void wordColorsCanArriveAfterSourceRowFitting() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Colored text Colored text Colored text Colored text");
    line.paragraph = true;
    line.quad = quad(QRectF(20, 20, 800, 80));
    line.sourceLineQuads = {quad(QRectF(20, 70, 800, 30)), quad(QRectF(20, 20, 300, 30)),
                            quad(QRectF(330, 20, 490, 30))};
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    require(configureScreenshotOcrTextLayout(layout, line, {}, QGuiApplication::font(), Qt::black,
                                             {}, &transform) &&
                layout.usesSourceRows(),
            "word grouping must not require ink estimates");
    line.sourceLineTextColors = {Qt::blue, Qt::red, QColor()};
    require(layout.updateColors(line, Qt::black) &&
                coloredPixels(paint(layout, transform), Qt::red, QRect(0, 0, 1000, 60)) > 30,
            "the smaller word must supply the row ink while the larger is unknown");
    line.sourceLineTextColors[2] = Qt::green;
    require(layout.updateColors(line, Qt::black) &&
                coloredPixels(paint(layout, transform), Qt::green, QRect(0, 0, 1000, 60)) > 30,
            "the larger word must take precedence when its ink becomes known");
    line.sourceLineTextColors[1] = Qt::blue;
    require(!layout.updateColors(line, Qt::black),
            "an unused word color must not invalidate glyphs");
}

void sourceRowsKeepTheirColorsAfterSorting() {
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Colored text Colored text Colored text Colored text");
    line.paragraph = true;
    line.quad = quad(QRectF(20, 20, 800, 80));
    line.sourceLineQuads = {quad(QRectF(20, 70, 800, 30)), quad(QRectF(20, 20, 800, 30))};
    line.sourceTextColor = Qt::blue;
    line.sourceLineTextColors = {Qt::red, Qt::blue};
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const QFont font = QGuiApplication::font();
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform) &&
                layout.usesSourceRows(),
            "colored source rows must configure");
    auto image = paint(layout, transform);
    require(coloredPixels(image, Qt::blue, QRect(0, 0, 1000, 60)) > 30 &&
                coloredPixels(image, Qt::red, QRect(0, 60, 1000, 120)) > 30,
            "normalizing row order must preserve color/geometry associations");
    line.sourceLineTextColors = {Qt::green, Qt::red};
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "source-row colors must update through the shaping cache");
    image = paint(layout, transform);
    require(coloredPixels(image, Qt::red, QRect(0, 0, 1000, 60)) > 30 &&
                coloredPixels(image, Qt::green, QRect(0, 60, 1000, 120)) > 30,
            "cached source rows must paint updated colors");
    const auto bounds = layout.boundingRect();
    line.blurredBackground = {0.01, 0.05};
    require(layout.updateColors(line, Qt::black) && !layout.updateColors(line, Qt::black) &&
                layout.boundingRect() == bounds,
            "a source-row contrast change must update paint once without reshaping");
    const auto recolored = paint(layout, transform);
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "source rows over blur must configure");
    image = paint(layout, transform);
    require(image == recolored, "a color-only update must match full row configuration");
    require(coloredPixels(image, Qt::white, QRect(0, 0, 1000, 60)) > 30 &&
                coloredPixels(image, Qt::green, QRect(0, 60, 1000, 120)) > 30,
            "dark blur must only replace the low-contrast source row");
    line.backgroundFillColor = Qt::white;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "source rows with a shared fill must configure");
    image = paint(layout, transform);
    require(coloredPixels(image, Qt::red, QRect(0, 0, 1000, 60)) > 30 &&
                coloredPixels(image, Qt::black, QRect(0, 60, 1000, 120)) > 30,
            "only the low-contrast row must switch to black on a light fill");
    line.fontSizeCapRatio = 0.8;
    require(configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform),
            "translated paragraphs must configure with source color");
    image = paint(layout, transform);
    require(coloredPixels(image, Qt::blue, image.rect()) > 30 &&
                coloredPixels(image, Qt::red, image.rect()) == 0 &&
                coloredPixels(image, Qt::green, image.rect()) == 0,
            "reflowed translations must use the representative color, not stale row mappings");
}

using snow_shot::presentation::analyzeTranslationSpace;
using snow_shot::presentation::TranslationFitter;

ScreenshotOcrLine label(QRectF rect, const QString& text, bool merge = false) {
    ScreenshotOcrLine line;
    line.text = text;
    line.quad = quad(rect);
    line.smartMergeTranslation = merge;
    line.fontSizeCapRatio = 0.8;
    line.sourceTextColor = Qt::black;
    line.textState = ScreenshotOcrTextState::Translated;
    return line;
}

qreal fitted(const ScreenshotOcrLine& line) {
    QTransform transform;
    ScreenshotOcrTextLayout layout;
    qreal size = 0;
    require(configureScreenshotOcrTextLayout(layout, line, {}, QGuiApplication::font(), Qt::black,
                                             {}, &transform, &size),
            "measure the translated label");
    return size;
}

ScreenshotOcrPresentation expanded(const QImage& image, QVector<ScreenshotOcrLine> lines,
                                   QRectF canvas = {}) {
    ScreenshotOcrPresentation result;
    result.lines = std::move(lines);
    result.prepareForRendering();
    if (canvas.isEmpty())
        canvas = image.rect();
    result.translationSpace = analyzeTranslationSpace(image, canvas, result.lines);
    (void)result.applyTranslationRects(TranslationFitter(result.translationSpace)
                                           .fit(result.lines, QGuiApplication::font(), Qt::black));
    return result;
}

void expandAgainstDivider() {
    QImage image(312, 32, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.fillRect(28, 0, 1, 32, QColor(135, 135, 135));
    painter.fillRect(230, 0, 1, 32, Qt::black);
    painter.fillRect(184, 9, 20, 14, Qt::black);
    painter.end();
    for (bool merge : {false, true}) {
        auto line = label(QRectF(180, 4, 44, 24), QStringLiteral("Einstellungen"), merge);
        auto result = expanded(image, {line});
        const auto& displayed = result.lines.first();
        const auto bounds = displayed.displayQuad().boundingRect();
        require(
            displayed.quad == line.quad && bounds.left() < 165 && bounds.right() < 230 &&
                bounds.left() > 28 && bounds.top() >= 0 && bounds.bottom() <= 32,
            "borrow space to the left without moving the OCR quad or crossing a one-pixel divider");
        require(fitted(displayed) > fitted(line) + 1 && fitted(displayed) <= 19.201,
                "a longer label uses its original font cap in both modes");
        const auto hit = QPointF(bounds.left() + 3, bounds.center().y());
        require(result.lineAt(hit) == 0 && result.lineAt({25, 15}) == -1,
                "selection follows the new position without claiming unused space");
        result.beginLineBoxSelection(hit);
        result.updateLineBoxSelection(QRectF(hit, QSizeF(3, 4)));
        result.finishLineBoxSelection();
        require(result.selectedText() == line.text, "select the complete label from its extension");
        result.setLineText(0, QStringLiteral("I"), ScreenshotOcrTextState::Translated);
        (void)result.applyTranslationRects(
            TranslationFitter(result.translationSpace)
                .fit(result.lines, QGuiApplication::font(), Qt::black));
        require(result.lines[0].translationRect.isEmpty() && result.lineAt(hit) == -1 &&
                    result.selectedText() == QStringLiteral("I"),
                "a short replacement returns to the original geometry and retains selection");
    }
}

void wrappedPlacementReleasesUnusedSpace() {
    QImage image(242, 310, QImage::Format_RGB32);
    image.fill(Qt::white);
    ScreenshotOcrLine source;
    source.text = QStringLiteral("Label");
    source.quad = quad({70, 145, 60, 24});
    source.sourceTextColor = Qt::black;
    QVector<ScreenshotOcrLine> lines{source};
    prepareScreenshotOcrTranslationLayout(lines, {source}, {{0}}, QGuiApplication::font(), false);
    lines[0].text = QStringLiteral("Show more information about this");
    lines[0].textState = ScreenshotOcrTextState::Translated;
    const auto result = expanded(image, lines);
    const auto& displayed = result.lines.first();
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(configureScreenshotOcrTextLayout(layout, displayed, {}, QGuiApplication::font(),
                                             Qt::black, {}, &transform, &size),
            "measure the rewrapped translation");
    const auto used = layout.translationExtent() * (size / layout.fontPixelSize());
    const auto bounds = displayed.displayQuad().boundingRect();
    auto tighter = displayed;
    tighter.translationRect = {0, 0, std::max(1.0, (used.width() + 0.25) / 60),
                               std::max(1.0, (used.height() + 0.25) / 24)};
    require(!displayed.translationRect.isEmpty() && size > fitted(lines.first()),
            "the wrapped label benefits from borrowing space");
    if (fitted(tighter) >= size - 0.001) {
        require(bounds.width() <= std::max(60.0, used.width() + 0.5),
                "rewrapping releases horizontal slack without losing font size");
        require(result.lineAt({bounds.left() + std::max(60.0, used.width()) + 1, 160}) == -1,
                "unused space beside the wrapped label is not selectable");
    }
}

void placementDuringBoxSelection() {
    QImage image(400, 36, QImage::Format_RGB32);
    image.fill(Qt::white);
    const auto text = QStringLiteral("Show all information");
    auto overlay = expanded(image, {label({16, 6, 64, 24}, text, true)});
    const auto extended = overlay.lines[0].translationRect;
    const QRectF drag(105, 2, 8, 17);
    require(overlay.lineAt(drag.center()) == 0 && overlay.lineAt(drag.topLeft()) == -1,
            "the stationary drag starts outside and intersects only the extension");
    overlay.beginLineBoxSelection(drag.topLeft());
    overlay.updateLineBoxSelection(drag);
    (void)overlay.clearTranslationRects({0});
    require(overlay.lineSelectionPreview(0) == ScreenshotOcrLineSelectionPreview::None,
            "a shrinking translation immediately leaves the selection preview");
    overlay.updateLineBoxSelection(drag);
    overlay.finishLineBoxSelection();
    require(!overlay.hasTextSelection(), "releasing a stationary drag cannot select a stale box");

    overlay.beginLineBoxSelection(drag.topLeft());
    overlay.updateLineBoxSelection(drag);
    const auto moved = overlay.applyTranslationRects({extended});
    require(moved == QVector<int>{0}, "the placement batch reports the changed text box");
    overlay.finishLineBoxSelection();
    require(overlay.selectedText() == text, "a box that grows under the drag joins the selection");

    ScreenshotOcrPresentation batch;
    batch.lines = {label({16, 6, 64, 24}, text), label({16, 46, 64, 24}, text)};
    batch.beginLineBoxSelection(drag.topLeft());
    batch.updateLineBoxSelection({105, 2, 8, 60});
    const auto revision = batch.selectionRevision();
    const auto indices = batch.applyTranslationRects({extended, extended});
    const auto* changes = batch.selectionChangesSince(revision);
    require(indices == QVector<int>{0, 1} && changes && *changes == indices,
            "all moves in a batch share one incremental selection revision");
    ScreenshotOcrPresentation mapped;
    mapped.lines = {label({36, 6, 64, 24}, text), label({36, 46, 64, 24}, text)};
    mapped.prepareForRendering();
    mapped.beginLineBoxSelection({125, 2});
    mapped.updateLineBoxSelection({125, 2, 8, 60});
    const auto mappedRevision = mapped.selectionRevision();
    mapped.copyTranslationRects(batch, indices);
    const auto* mappedChanges = mapped.selectionChangesSince(mappedRevision);
    require(mappedChanges && *mappedChanges == indices && mapped.lineAt({125, 15}) == 0 &&
                mapped.lineAt({125, 55}) == 1,
            "mapped placements update both hit boxes in one selection revision");
    const auto clearRevision = mapped.selectionRevision();
    require(mapped.clearTranslationRects(indices) == indices &&
                mapped.selectionChangesSince(clearRevision) &&
                mapped.lineSelectionPreview(0) == ScreenshotOcrLineSelectionPreview::None &&
                mapped.lineSelectionPreview(1) == ScreenshotOcrLineSelectionPreview::None,
            "clearing mapped placements refreshes the stationary drag once");
    mapped.copyTranslationRects(batch, indices);
    mapped.finishLineBoxSelection();
    require(mapped.lineSelected(0) && mapped.lineSelected(1),
            "mapped drag selects both translated extensions");
    batch.finishLineBoxSelection();
    require(batch.lineSelected(0) && batch.lineSelected(1),
            "a stationary drag commits every newly covered line");
}

void contrastUsesOnlyTheExtension() {
    QImage flat(430, 24, QImage::Format_RGB32);
    flat.fill(Qt::white);
    auto line = label({0, 0, 64, 24}, QStringLiteral("Settings panel"), true);
    line.sourceTextColor = QColor(100, 100, 100);
    line.backgroundFillColor = Qt::white;
    const auto reference = expanded(flat, {line}).lines[0];
    auto gradient = flat;
    for (int y = 0; y < gradient.height(); ++y)
        for (int x = 245; x < gradient.width(); ++x) {
            const int v = 255 - (x - 245);
            gradient.setPixel(x, y, qRgb(v, v, v));
        }
    const auto actual = expanded(gradient, {line}).lines[0];
    require(fitted(reference) > fitted(line) &&
                reference.displayQuad().boundingRect().right() < 245 &&
                actual.translationRect == reference.translationRect,
            "a distant gradient cannot reject a shorter readable extension");
    line.text = QString(64, u'W');
    const auto clipped = expanded(gradient, {line}).lines[0].displayQuad().boundingRect();
    require(clipped.right() > 200 && clipped.right() < 320,
            "a longer label stops where the gradient loses contrast with its actual ink");
}

void protectImageDetails() {
    const auto line = label({6, 3, 50, 24}, QString(65, u'M'));
    QImage image(320, 30, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const int v = 240 - x / 5 + (x * 3 + y * 2) % 4;
            image.setPixel(x, y, qRgb(v, v, v));
        }
    }
    const auto right = [&](const QImage& pixels) {
        return expanded(pixels, {line}).lines[0].displayQuad().boundingRect().right();
    };
    require(right(image) > 290, "a smooth gradient with mild noise admits growth");
    for (auto color : {qRgb(130, 245, 150), qRgb(205, 205, 205), qRgba(0, 0, 0, 0)}) {
        auto detail = image;
        detail.setPixel(135, 15, color);
        const auto limit = right(detail);
        require(limit > 110 && limit < 135,
                "a thin color edge or transparent pixel blocks the entire strip");
    }
    QImage detail(image.size(), QImage::Format_RGB32);
    detail.fill(Qt::white);
    QPainter(&detail).fillRect(140, 0, 1, image.height(), QColor(249, 249, 249));
    require(right(detail) > 105 && right(detail) < 140,
            "a faint connected rule is distinct from capture noise");
    for (int y = 0; y < detail.height(); ++y)
        for (int x = 95; x < detail.width(); ++x) {
            const int v = 165 + (x * 17 + y * 31) % 80;
            detail.setPixel(x, y, qRgb(v, v, v));
        }
    require(right(detail) < 95, "a textured patch must stop growth before the first detail");
    auto dark = image;
    for (int y = 0; y < dark.height(); ++y)
        for (int x = 0; x < dark.width(); ++x) {
            const int v = std::max(0, 245 - x);
            dark.setPixel(x, y, qRgb(v, v, v));
        }
    require(right(dark) < 165, "a gradual transition to dark cannot hide black ink");
    QImage icon(260, 125, QImage::Format_RGB32);
    icon.fill(Qt::white);
    QPainter(&icon).fillRect(125, 45, 22, 15, Qt::blue);
    auto corner = expanded(icon, {line});
    require(!corner.lines[0].displayQuad().boundingRect().intersects(QRectF(125, 45, 22, 15)) &&
                fitted(corner.lines[0]) > fitted(line),
            "combined growth checks corners as well as axes");
    auto offset = line;
    offset.quad = QTransform().translate(12, 9).scale(0.5, 0.5).map(line.quad);
    const auto mapped = expanded(icon, {offset}, QRectF(12, 9, 130, 62.5));
    require(!mapped.lines[0].displayQuad().boundingRect().intersects(QRectF(74.5, 31.5, 11, 7.5)) &&
                !mapped.lines[0].translationRect.isEmpty(),
            "image checks use the native pixel mapping");
    require(!analyzeTranslationSpace(icon, icon.rect(), {line}, [] { return true; }),
            "a cancelled scan cannot publish");
}

void adaptiveTranslationGap() {
    QImage image(182, 26, QImage::Format_RGB32);
    image.fill(Qt::white);
    for (bool merge : {false, true}) {
        const QFont font = QGuiApplication::font();
        const auto left = label({0, 1, 60, 24}, QString(7, u'W'), merge);
        const auto right = label({122, 1, 60, 24}, QStringLiteral("It"), merge);
        auto layout = expanded(image, {left, right});
        TranslationFitter fitter(layout.translationSpace);
        const auto refit = [&](const QSet<int>& pending = {}) {
            (void)layout.applyTranslationRects(fitter.fit(layout.lines, font, Qt::black, pending));
        };
        const auto finalRect = layout.lines[0].translationRect;
        const auto finalSize = fitted(layout.lines[0]);
        require(layout.lines[0].displayQuad().boundingRect().right() > 100 &&
                    layout.lines[0].displayQuad().boundingRect().right() <= 120.001 &&
                    layout.lines[1].translationRect.isEmpty(),
                "an overflowing label borrows only unused room");
        for (int first : {0, 1}) {
            refit({1 - first});
            require(layout.lines[0].displayQuad().boundingRect().right() <= 90.001 &&
                        fitted(layout.lines[0]) < finalSize,
                    "reserve an equal share while either translation is pending");
            refit();
            require(layout.lines[0].translationRect == finalRect,
                    "either completion order gives identical placement");
        }
        layout.setLineText(1, QString(16, u'W'), ScreenshotOcrTextState::Translated);
        refit();
        require(layout.lines[0].displayQuad().boundingRect().right() + 1.99 <=
                    layout.lines[1].displayQuad().boundingRect().left(),
                "two long labels keep a visible gap");
    }
}

void competingTranslationsAndContrast() {
    QImage image(300, 32, QImage::Format_RGB32);
    image.fill(Qt::white);
    const auto a = label({0, 4, 48, 24}, QString(7, u'W'));
    const auto b = label({125, 4, 48, 24}, QString(9, u'W'));
    const auto c = label({252, 4, 48, 24}, QString(10, u'W'));
    auto result = expanded(image, {a, b, c});
    const auto font = QGuiApplication::font();
    TranslationFitter fitter(result.translationSpace);
    const auto refit = [&](const QSet<int>& pending = {}) {
        const auto rects = fitter.fit(result.lines, font, Qt::black, pending);
        require(rects == TranslationFitter(result.translationSpace)
                             .fit(result.lines, font, Qt::black, pending),
                "warm and fresh placement agree on every update");
        (void)result.applyTranslationRects(rects);
    };
    const auto separated = [&] {
        for (int i : {0, 1})
            require(result.lines[i].displayQuad().boundingRect().right() + 1.99 <=
                        result.lines[i + 1].displayQuad().boundingRect().left(),
                    "competing neighbors retain padding");
    };
    separated();
    const auto original = result.lines[0].translationRect;
    result.setLineText(1, QStringLiteral("I"), ScreenshotOcrTextState::Translated);
    refit({1});
    const auto reserved = result.lines[0].translationRect;
    separated();
    refit();
    separated();
    require(result.lines[0].translationRect.width() > reserved.width(),
            "the shorter middle label releases space");
    refit({1});
    require(result.lines[0].translationRect == reserved,
            "a retry takes back an equal share before new text arrives");
    result.setLineText(1, b.text, b.textState);
    refit();
    require(result.lines[0].translationRect == original,
            "retrying the same translations is deterministic");
    result.lines[0].sourceTextColor = Qt::white;
    result.lines[0].backgroundFillColor = Qt::black;
    refit();
    require(result.lines[0].translationRect.isEmpty(),
            "white text cannot borrow space from a white background");
    result.lines[0].backgroundFillColor = Qt::white;
    refit();
    require(result.lines[0].translationRect == original,
            "contrast changes reuse the image analysis");
    result.lines[0].sourceTextColor = QColor{};
    result.lines[0].backgroundFillColor = QColor{};
    require(fitter.fit(result.lines, font, Qt::white).first().isEmpty() &&
                fitter.fit(result.lines, font, Qt::black).first() == original,
            "a theme fallback change must invalidate the fit when OCR ink is unknown");
    using snow_shot::presentation::matchesTranslationSpace;
    const auto& space = *result.translationSpace;
    require(matchesTranslationSpace(space, image, image.rect(), result.lines) &&
                !matchesTranslationSpace(space, image.copy(), image.rect(), result.lines) &&
                !matchesTranslationSpace(space, image, QRectF(1, 0, 300, 32), result.lines),
            "cached geometry belongs only to its source pixels and canvas mapping");
    auto changed = result.lines;
    changed[1].quad.translate(1, 0);
    require(!matchesTranslationSpace(space, image, image.rect(), changed) &&
                fitter.fit(changed, font, Qt::black).isEmpty(),
            "same-size geometry changes cannot reuse occupied regions");
    changed = result.lines;
    changed[0].sourceLineQuads = {changed[0].quad};
    require(!matchesTranslationSpace(space, image, image.rect(), changed),
            "a different source grouping requires a new scan");
    require(fitter.fit(result.lines, font, Qt::black, {}, [] { return true; }).isEmpty(),
            "a cancelled fit cannot publish partial placement");
}

void expandRowsColumnsAndRotatedText() {
    QImage image(210, 210, QImage::Format_RGB32);
    image.fill(Qt::white);
    for (bool merge : {false, true}) {
        auto vertical = label({110, 12, 22, 28}, QString(12, QChar(0x7530)), merge);
        vertical.direction = ScreenshotOcrTextDirection::Vertical;
        const auto column = expanded(image, {vertical}).lines[0];
        require(fitted(column) > fitted(vertical) &&
                    column.displayQuad().boundingRect().height() > 50 &&
                    column.displayQuad().boundingRect().width() > 22,
                "vertical writing adds height and new columns");
        auto row = label({40, 10, 72, 20}, QStringLiteral("One\nTwo\nThree"), merge);
        const auto paragraph = expanded(image, {row}).lines[0];
        require(paragraph.displayQuad().boundingRect().height() > 40 &&
                    fitted(paragraph) > fitted(row) && paragraph.text == row.text,
                "explicit breaks can use height outside the original row");
        row.quad = QTransform().translate(35, 12).rotate(25).map(row.quad);
        const auto rotated = expanded(image, {row}).lines[0];
        require(fitted(rotated) > fitted(row) &&
                    QRectF(image.rect()).contains(rotated.displayQuad().boundingRect()),
                "rotated text grows in its own axes within the image");
    }
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    wrappedPlacementReleasesUnusedSpace();
    placementDuringBoxSelection();
    contrastUsesOnlyTheExtension();
    expandAgainstDivider();
    protectImageDetails();
    adaptiveTranslationGap();
    competingTranslationsAndContrast();
    expandRowsColumnsAndRotatedText();
    sourceTextFillsWideQuadsAtFullHeight();
    sourceTextFillsModeratelyWiderQuads();
    sourceRowsKeepTheirBoxesAndSelection();
    verticalSourceTextDoesNotStretchItsSpacing();
    translationRetainsSourceSizeAndBaseline();
    originalBoxAllowsTheBaselineToMoveBeforeShrinking();
    longSingleLineTranslationWrapsAtEveryZoom();
    originalBoxUsesAvailableHeightBeforeShrinking(QGuiApplication::font());
    originalBoxUsesAvailableHeightBeforeShrinking(
        QFontDatabase::systemFont(QFontDatabase::FixedFont));
    originalVerticalBoxUsesAvailableWidthBeforeShrinking();
    smallOcrFragmentsDoNotSetTheParagraphFont();
    outputTransformsPreserveReferenceAndTranslatedLayout();
    narrowTranslationKeepsLineBreaksAtEveryZoom();
    translationKeepsHardBreaksAndCompactsOverflowingRows();
    smartMergeReflowsMoreRowsAtTheAverageInkHeight();
    smartMergeKeepsAlignmentAndBlankRows();
    smartMergeMatchesPaintedSourceTypeAcrossScripts();
    smartMergeFitsInkAtDifferentHeights();
    smartMergeBalancesVerticalColumnsAndWhitespace();
    smartMergeKeepsVerticalSourceFontSize();
    invisibleRunsDoNotIncreaseOcrInkHeight();
    sourceColorsPaintWithoutChangingSelectionOrShaping();
    lowContrastInkFallsBackAgainstTheRenderedFill();
    strengtheningFaintInkKeepsItsPolarity();
    wordColorsCanArriveAfterSourceRowFitting();
    sourceRowsKeepTheirColorsAfterSorting();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
