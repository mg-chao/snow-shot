#include "snow_canvas_text_layout.h"

#include "snow_canvas_text.h"

#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QPainter>
#include <QRawFont>
#include <QScreen>
#include <QSet>
#include <QStringList>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextLine>
#include <QTextOption>
#include <QTextBoundaryFinder>

#include <cmath>
#include <limits>

namespace snow_canvas_text_layout {
namespace {

constexpr double kRadiansToDegrees = 180.0 / 3.14159265358979323846;
constexpr double kTextCursorWidth = 1.2;
constexpr double kExcalidrawBoundTextPadding = 5.0;
constexpr double kAutoResizeTextWidthSafetyEm = 0.06;
constexpr double kFallbackLogicalDpi = 96.0;

Qt::Alignment horizontalAlignmentForItem(const SnowSceneDisplayItem& item) {
    switch (item.text_horizontal_align) {
    case SNOW_TEXT_HORIZONTAL_ALIGN_CENTER:
        return Qt::AlignHCenter;
    case SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT:
        return Qt::AlignRight;
    case SNOW_TEXT_HORIZONTAL_ALIGN_LEFT:
    default:
        return Qt::AlignLeft;
    }
}

double verticalTextOffsetForItem(const SnowSceneDisplayItem& item, double containerHeight,
                                 double textHeight) {
    const double available = qMax(0.0, containerHeight - textHeight);
    switch (item.text_vertical_align) {
    case SNOW_TEXT_VERTICAL_ALIGN_TOP:
        return 0.0;
    case SNOW_TEXT_VERTICAL_ALIGN_BOTTOM:
        return available;
    case SNOW_TEXT_VERTICAL_ALIGN_CENTER:
    default:
        return available / 2.0;
    }
}

QTextOption wrappedTextOptionForItem(const SnowSceneDisplayItem& item) {
    QTextOption option;
    option.setAlignment(horizontalAlignmentForItem(item));
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setUseDesignMetrics(true);
    return option;
}

QTextOption singleLineTextOption() {
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    option.setUseDesignMetrics(true);
    return option;
}

double logicalDpiYForFontSizing() {
    if (QGuiApplication::instance() != nullptr) {
        if (const QScreen* screen = QGuiApplication::primaryScreen()) {
            const double dpi = screen->logicalDotsPerInchY();
            if (std::isfinite(dpi) && dpi > 0.0) {
                return dpi;
            }
        }
    }
    return kFallbackLogicalDpi;
}

void applyFontFamily(QFont& font, const SnowSceneDisplayItem& item) {
    if (item.kind == SNOW_SCENE_DISPLAY_ITEM_TEXT) {
        font.setBold(item.text_bold != 0);
        font.setItalic(item.text_italic != 0);
    } else if (item.kind == SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER) {
        // Serial labels center and fit glyph ink. Ambient text decorations have
        // no serial style property and would paint beyond those measured bounds.
        font.setUnderline(false);
        font.setOverline(false);
        font.setStrikeOut(false);
    }
    const QString family = snow_canvas_text::fontFamilyFromSceneItem(item);
    if (!family.isEmpty()) {
        font.setFamily(family);
    }
}

double autoResizeTextWidthSafety(const QFont& font) {
    const double pixelSize = font.pixelSize() > 0 ? static_cast<double>(font.pixelSize())
                                                  : qMax(1.0, QFontMetricsF(font).height());
    return qMax(1.0, pixelSize * kAutoResizeTextWidthSafetyEm);
}

void configureTextDocument(QTextDocument& document, const SnowSceneDisplayItem& item,
                           const QFont& font, double textWidth, const QString& text,
                           bool substituteEmptyText) {
    document.setDocumentMargin(0.0);
    document.setDefaultFont(font);
    document.setDefaultTextOption(wrappedTextOptionForItem(item));
    document.setPlainText(substituteEmptyText && text.isEmpty() ? QStringLiteral(" ") : text);
    document.setTextWidth(qMax(1.0, textWidth));
}

double documentInkWidth(const QTextDocument& document);

QSizeF automaticTextLayoutSize(const QString& text, const QFont& font,
                               const SnowSceneDisplayItem& item, std::optional<double> maximumWidth,
                               double* outInkWidth, RetainedDocument& retained) {
    const QString measuredText = text.isEmpty() ? QStringLiteral(" ") : text;
    const double maxWidth = retained.unwrappedWidth(measuredText, font);
    const double naturalWidth = qMax(1.0, maxWidth + autoResizeTextWidthSafety(font));
    const double measuredWidth =
        maximumWidth.has_value() ? qMin(naturalWidth, qMax(1.0, *maximumWidth)) : naturalWidth;
    // QTextLine::height() can differ substantially from QTextDocument's line
    // height for variable font faces. Painting uses QTextDocument, so it must
    // also be the height authority for the stored element rectangle.
    const auto document = retained.prepare(item, font, measuredWidth, measuredText);
    const QSizeF documentSize = document->size();
    if (outInkWidth != nullptr) {
        *outInkWidth = measuredWidth < naturalWidth ? documentInkWidth(*document) : maxWidth;
    }
    return QSizeF(measuredWidth, qMax(1.0, static_cast<double>(documentSize.height())));
}

// Widest laid-out line of a wrapped document, in document (unwrapped ink)
// units. The painted per-line pills span each line's natural text width, so
// this is the width of their union regardless of the text alignment.
double documentInkWidth(const QTextDocument& document) {
    double widest = 1.0;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const QTextLayout* blockLayout = block.layout();
        if (blockLayout == nullptr) {
            continue;
        }
        for (int index = 0; index < blockLayout->lineCount(); ++index) {
            const QTextLine line = blockLayout->lineAt(index);
            if (line.isValid()) {
                widest = qMax(widest, static_cast<double>(line.naturalTextWidth()));
            }
        }
    }
    return widest;
}

QRectF layoutSingleLineText(QTextLayout& layout) {
    layout.setTextOption(singleLineTextOption());
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (line.isValid()) {
        line.setLineWidth(std::numeric_limits<qreal>::max() / 4.0);
        line.setPosition(QPointF(0.0, 0.0));
    }
    layout.endLayout();
    if (!line.isValid()) {
        return {};
    }

    QRectF bounds = layout.boundingRect();
    if (!bounds.isValid() || bounds.isEmpty()) {
        bounds = QRectF(0.0, 0.0, qMax<qreal>(1.0, line.naturalTextWidth()),
                        qMax<qreal>(1.0, line.height()));
    }
    return bounds;
}

QRectF uniteValidBounds(const QRectF& current, const QRectF& candidate, bool* hasBounds) {
    if (hasBounds == nullptr || !candidate.isValid() || candidate.isEmpty()) {
        return current;
    }
    if (!*hasBounds) {
        *hasBounds = true;
        return candidate;
    }
    return current.united(candidate);
}

QRectF glyphRunInkBounds(const QGlyphRun& run) {
    // QGlyphRun::boundingRect() describes the logical run box, which can be
    // substantially taller than the painted glyphs for variable font faces.
    const QRawFont rawFont = run.rawFont();
    if (rawFont.isValid()) {
        const QList<quint32> glyphIndexes = run.glyphIndexes();
        const QList<QPointF> positions = run.positions();
        const qsizetype count = qMin(glyphIndexes.size(), positions.size());
        QRectF bounds;
        bool hasBounds = false;
        for (qsizetype index = 0; index < count; ++index) {
            const QRectF glyphBounds =
                rawFont.boundingRect(glyphIndexes[index]).translated(positions[index]);
            bounds = uniteValidBounds(bounds, glyphBounds, &hasBounds);
        }
        if (hasBounds) {
            return bounds;
        }
    }

    const QRectF runBounds = run.boundingRect();
    return runBounds.isValid() && !runBounds.isEmpty() ? runBounds : QRectF();
}

QRectF layoutInkBounds(const QTextLayout& layout) {
    QRectF bounds;
    bool hasBounds = false;
    const QList<QGlyphRun> glyphRuns = layout.glyphRuns();
    for (const QGlyphRun& run : glyphRuns) {
        bounds = uniteValidBounds(bounds, glyphRunInkBounds(run), &hasBounds);
    }
    return hasBounds ? bounds : QRectF();
}

qreal documentCursorX(const QTextLine& line, const QRectF& blockRect, int blockCursorPosition) {
    // QTextLine positions are block-relative even on wrapped lines, and
    // cursorToX() already includes the line's horizontal position/alignment.
    return blockRect.left() + line.cursorToX(blockCursorPosition);
}

} // namespace

FontResolution resolveFont(QFont baseFont, const SnowSceneDisplayItem& item, double zoom) {
    applyFontFamily(baseFont, item);
    const double safeZoom = qMax(0.0001, zoom);
    const double targetPixelSize =
        std::isfinite(item.font_size * safeZoom) ? qMax(1.0, item.font_size * safeZoom) : 1.0;
    const int rasterPixelSize = qMax(1, static_cast<int>(std::ceil(targetPixelSize)));
    baseFont.setPixelSize(rasterPixelSize);
    baseFont.setHintingPreference(QFont::PreferNoHinting);
    return FontResolution{
        baseFont,
        targetPixelSize / static_cast<double>(rasterPixelSize),
    };
}

QFont fontForItem(QFont baseFont, const SnowSceneDisplayItem& item, double zoom) {
    applyFontFamily(baseFont, item);
    applyFontPixelSize(baseFont, item.font_size * zoom);
    return baseFont;
}

void applyFontPixelSize(QFont& font, double pixelSize) {
    const double safePixelSize = std::isfinite(pixelSize) ? qMax(1.0, pixelSize) : 1.0;
    const double pointSize = safePixelSize * 72.0 / logicalDpiYForFontSizing();
    if (std::isfinite(pointSize) && pointSize > 0.0) {
        font.setPointSizeF(pointSize);
        font.setHintingPreference(QFont::PreferNoHinting);
    } else {
        font.setPixelSize(1);
    }
}

QSizeF measureNaturalText(const QString& text, const QFont& baseFont,
                          const SnowSceneDisplayItem& item) {
    return measureNaturalTextLayout(text, baseFont, item).layout;
}

TextMeasuredLayout measureNaturalTextLayout(const QString& text, const QFont& baseFont,
                                            const SnowSceneDisplayItem& item) {
    return measureAutomaticTextLayout(text, baseFont, item);
}

TextMeasuredLayout measureAutomaticTextLayout(const QString& text, const QFont& baseFont,
                                              const SnowSceneDisplayItem& item,
                                              std::optional<double> maximumWidth,
                                              RetainedDocument* retained) {
    RetainedDocument transient;
    const FontResolution resolution = resolveFont(baseFont, item, 1.0);
    double inkWidth = 1.0;
    const double toCanvas = resolution.scale;
    const auto documentMaximum =
        maximumWidth.has_value() ? std::optional<double>(*maximumWidth / toCanvas) : std::nullopt;
    const QSizeF documentSize = automaticTextLayoutSize(
        text, resolution.font, item, documentMaximum, &inkWidth, retained ? *retained : transient);
    TextMeasuredLayout measured;
    measured.layout = QSizeF(qMax(1.0, documentSize.width() * toCanvas),
                             qMax(1.0, documentSize.height() * toCanvas));
    if (maximumWidth.has_value()) {
        measured.layout.setWidth(qMin(measured.layout.width(), qMax(1.0, *maximumWidth)));
    }
    measured.content = QSizeF(qMax(1.0, inkWidth * toCanvas), measured.layout.height());
    return measured;
}

QSizeF measureWrappedText(const QString& text, const QFont& baseFont,
                          const SnowSceneDisplayItem& item, double width) {
    return measureWrappedTextLayout(text, baseFont, item, width).layout;
}

TextMeasuredLayout measureWrappedTextLayout(const QString& text, const QFont& baseFont,
                                            const SnowSceneDisplayItem& item, double width,
                                            RetainedDocument* retained) {
    RetainedDocument transient;
    const FontResolution resolution = resolveFont(baseFont, item, 1.0);
    const auto document = (retained ? retained : &transient)
                              ->prepare(item, resolution.font, qMax(1.0, width) / resolution.scale,
                                        text.isEmpty() ? QStringLiteral(" ") : text);
    const QSizeF size = document->size();
    const double inkWidth = documentInkWidth(*document);
    const double toCanvas = resolution.scale;
    TextMeasuredLayout result;
    result.layout = QSizeF(qMax(1.0, size.width() * toCanvas), qMax(1.0, size.height() * toCanvas));
    result.content = QSizeF(qMax(1.0, inkWidth * toCanvas), result.layout.height());
    return result;
}

double measureMinimumWrappedWidth(const QFont& baseFont, const SnowSceneDisplayItem& item) {
    const FontResolution resolution = resolveFont(baseFont, item, 1.0);
    const double canvasWidth =
        QFontMetricsF(resolution.font).horizontalAdvance(QStringLiteral(" ")) * resolution.scale +
        kExcalidrawBoundTextPadding * 2.0;
    return qMax(1.0, canvasWidth);
}

GraphemeMetrics measureGraphemeMetrics(const QString& text, const QFont& baseFont,
                                       const SnowSceneDisplayItem& item) {
    const FontResolution resolution = resolveFont(baseFont, item, 1.0);
    const QFontMetricsF fontMetrics(resolution.font);
    GraphemeMetrics result;
    result.minimumWidth = text.isEmpty() ? fontMetrics.horizontalAdvance(QStringLiteral("M"))
                                         : fontMetrics.horizontalAdvance(QStringLiteral(" "));
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    QSet<QString> measuredClusters;
    qsizetype start = 0;
    while (true) {
        const qsizetype end = finder.toNextBoundary();
        if (end < 0) {
            break;
        }
        const QString cluster = text.mid(start, end - start);
        start = end;
        if (cluster == QStringLiteral("\n") || cluster == QStringLiteral("\r\n") ||
            cluster == QStringLiteral("\r")) {
            continue;
        }
        if (measuredClusters.contains(cluster)) {
            continue;
        }
        measuredClusters.insert(cluster);
        QTextLayout layout(cluster, resolution.font);
        layout.setTextOption(singleLineTextOption());
        const QRectF logical = layoutSingleLineText(layout);
        const QRectF ink = layoutInkBounds(layout);
        const double advance = logical.width();
        result.minimumWidth = qMax(result.minimumWidth, qMax(advance, ink.width()));
        result.inkReserve =
            qMax(result.inkReserve, qMax(qMax(0.0, -ink.left()), qMax(0.0, ink.right() - advance)));
        result.inkReserve =
            qMax(result.inkReserve, qMax(qMax(0.0, logical.top() - ink.top()),
                                         qMax(0.0, ink.bottom() - logical.bottom())));
    }
    result.minimumWidth = qMax(
        1.0, (result.minimumWidth + autoResizeTextWidthSafety(resolution.font)) * resolution.scale);
    result.inkReserve = result.inkReserve * resolution.scale + 1.2;
    return result;
}

double RetainedDocument::unwrappedWidth(const QString& text, const QFont& font) {
    if (m_widthFont != font) {
        m_paragraphWidths.clear();
        m_widthFont = font;
    }
    // Discard widths of removed paragraphs, including each superseded typing draft.
    QHash<QString, double> current;
    double widest = 1;
    for (auto paragraph : QStringView(text).tokenize(QLatin1Char('\n'))) {
        const auto lineText = paragraph.isEmpty() ? QStringLiteral(" ") : paragraph.toString();
        auto cached = m_paragraphWidths.constFind(lineText);
        double width = 0;
        if (cached != m_paragraphWidths.cend()) {
            width = cached.value();
        } else {
            QTextLayout layout(lineText, font);
            layout.setTextOption(singleLineTextOption());
            layout.beginLayout();
            auto line = layout.createLine();
            if (line.isValid()) {
                line.setLineWidth(std::numeric_limits<qreal>::max() / 4);
                width = line.naturalTextWidth();
            }
            layout.endLayout();
        }
        widest = qMax(widest, width);
        current.insert(lineText, width);
    }
    m_paragraphWidths = std::move(current);
    return widest;
}

void RetainedDocument::clear() {
    m_paragraphWidths.clear();
    m_document.reset();
    m_text.clear();
}

std::shared_ptr<QTextDocument> RetainedDocument::prepare(const SnowSceneDisplayItem& item,
                                                         const QFont& font, double width,
                                                         const QString& text) {
    if (!m_document) {
        m_document = std::make_shared<QTextDocument>();
        m_document->setUndoRedoEnabled(false);
        configureTextDocument(*m_document, item, font, width, text, false);
        m_text = text;
        return m_document;
    }
    if (m_document->defaultFont() != font)
        m_document->setDefaultFont(font);
    if (m_document->defaultTextOption().alignment() != horizontalAlignmentForItem(item))
        m_document->setDefaultTextOption(wrappedTextOptionForItem(item));
    if (m_text != text) {
        // CRLF is one Qt document position. Preserve Qt's normalization on those edits.
        if (m_text.contains(QLatin1Char('\r')) || text.contains(QLatin1Char('\r'))) {
            m_document->setPlainText(text);
        } else {
            qsizetype start = 0;
            const qsizetype common = qMin(text.size(), m_text.size());
            while (start < common && text[start] == m_text[start])
                ++start;
            qsizetype end = text.size();
            qsizetype oldEnd = m_text.size();
            while (end > start && oldEnd > start && text[end - 1] == m_text[oldEnd - 1]) {
                --end;
                --oldEnd;
            }
            if (start > 0 && start < text.size() && text[start].isLowSurrogate())
                --start;
            if (end < text.size() && text[end].isLowSurrogate()) {
                ++end;
                ++oldEnd;
            }
            QTextCursor cursor(m_document.get());
            cursor.setPosition(static_cast<int>(start));
            cursor.setPosition(static_cast<int>(oldEnd), QTextCursor::KeepAnchor);
            cursor.insertText(text.mid(start, end - start));
        }
        m_text = text;
    }
    if (m_document->textWidth() != width)
        m_document->setTextWidth(width);
    return m_document;
}

DocumentLayout createDocumentLayout(const SnowSceneDisplayItem& item, const QFont& baseFont,
                                    double zoom, const QString& text, bool substituteEmptyText,
                                    RetainedDocument* retained) {
    DocumentLayout layout;
    layout.safeZoom = qMax(0.0001, zoom);
    const double canvasWidth = qMax(1.0, item.width);
    const double canvasHeight = qMax(1.0, item.height);
    layout.itemWidth = canvasWidth * layout.safeZoom;
    layout.itemHeight = canvasHeight * layout.safeZoom;
    // Font advances can change nonlinearly with pixel size, especially for variable fonts.
    // Use the same font and wrap width as measurement, and apply zoom only to the result.
    const FontResolution resolution = resolveFont(baseFont, item, 1.0);
    layout.documentToCanvasScale = resolution.scale;
    const double width = qMax(1.0, canvasWidth / resolution.scale);
    if (retained != nullptr) {
        layout.document =
            retained->prepare(item, resolution.font, width,
                              substituteEmptyText && text.isEmpty() ? QStringLiteral(" ") : text);
    } else {
        layout.document = std::make_shared<QTextDocument>();
        configureTextDocument(*layout.document, item, resolution.font, width, text,
                              substituteEmptyText);
    }
    const double textHeight = layout.document->size().height() * resolution.scale;
    layout.topOffset = verticalTextOffsetForItem(item, canvasHeight, textHeight) * layout.safeZoom;
    return layout;
}

QTransform documentToViewTransform(const SnowSceneDisplayItem& item, const QPointF& centerView,
                                   const DocumentLayout& layout) {
    QTransform transform;
    transform.translate(centerView.x(), centerView.y());
    transform.rotate(item.rotation * kRadiansToDegrees);
    if (item.text_mirrored)
        transform.scale(-1, 1);
    transform.translate(-layout.itemWidth / 2.0, -layout.itemHeight / 2.0 + layout.topOffset);
    transform.scale(layout.documentToViewScale(), layout.documentToViewScale());
    return transform;
}

void drawDocument(QPainter& painter, const DocumentLayout& layout, const QColor& textColor) {
    // The layout rectangle controls wrapping, not paint coverage: glyph overhang,
    // outlines, and antialiasing may extend beyond it. Draw directly so Qt preserves
    // the painter's exposed repaint region and editor selection clips, without
    // imposing a second document-frame clip inside the engine's paint bounds.
    QAbstractTextDocumentLayout::PaintContext context;
    if (textColor.isValid()) {
        context.palette.setColor(QPalette::Text, textColor);
    }
    painter.save();
    layout.textDocument().documentLayout()->draw(&painter, context);
    painter.restore();
}

QRectF documentRectToLocalItemRect(const QRectF& documentRect, const DocumentLayout& layout) {
    const double scale = layout.documentToViewScale();
    return QRectF(-layout.itemWidth / 2.0 + documentRect.left() * scale,
                  -layout.itemHeight / 2.0 + layout.topOffset + documentRect.top() * scale,
                  documentRect.width() * scale, documentRect.height() * scale);
}

QVector<QRectF> rangeRectsInDocument(const QTextDocument& document, int rangeStart, int rangeEnd) {
    QVector<QRectF> rects;
    if (document.documentLayout() == nullptr) {
        return rects;
    }

    const int documentEnd = qMax(0, document.characterCount() - 1);
    const int selectionStart = qBound(0, qMin(rangeStart, rangeEnd), documentEnd);
    const int selectionEnd = qBound(selectionStart, qMax(rangeStart, rangeEnd), documentEnd);
    if (selectionStart >= selectionEnd) {
        return rects;
    }

    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        QTextLayout* layout = block.layout();
        if (layout == nullptr) {
            continue;
        }
        const int blockPosition = block.position();
        const QRectF blockRect = document.documentLayout()->blockBoundingRect(block);
        for (int index = 0; index < layout->lineCount(); ++index) {
            const QTextLine line = layout->lineAt(index);
            if (!line.isValid()) {
                continue;
            }

            const int lineStart = blockPosition + line.textStart();
            const int lineEnd = lineStart + line.textLength();
            const int rangeLineStart = qMax(selectionStart, lineStart);
            const int rangeLineEnd = qMin(selectionEnd, lineEnd);
            if (rangeLineStart >= rangeLineEnd) {
                continue;
            }

            const qreal startX = documentCursorX(line, blockRect, rangeLineStart - blockPosition);
            const qreal endX = documentCursorX(line, blockRect, rangeLineEnd - blockPosition);
            const qreal left = qMin(startX, endX);
            const qreal width = qMax<qreal>(1.0, std::abs(endX - startX));
            rects.push_back(QRectF(left, blockRect.top() + line.y(), width, line.height()));
        }
    }

    return rects;
}

QRectF cursorRectInDocument(const QTextDocument& document, int cursorPosition) {
    if (document.documentLayout() == nullptr) {
        return {};
    }

    const int documentEnd = qMax(0, document.characterCount() - 1);
    const int boundedPosition = qBound(0, cursorPosition, documentEnd);
    QTextBlock block = document.findBlock(boundedPosition);
    if (!block.isValid()) {
        block = document.lastBlock();
    }
    if (!block.isValid()) {
        return {};
    }

    QTextLayout* layout = block.layout();
    const QRectF blockRect = document.documentLayout()->blockBoundingRect(block);
    if (layout == nullptr || layout->lineCount() == 0) {
        const QFontMetricsF metrics(document.defaultFont());
        return QRectF(blockRect.left(), blockRect.top(), kTextCursorWidth,
                      qMax<qreal>(1.0, metrics.height()));
    }

    const int blockPosition = block.position();
    const int relativePosition =
        qBound(0, boundedPosition - blockPosition, qMax(0, block.length() - 1));
    QTextLine targetLine = layout->lineAt(layout->lineCount() - 1);
    for (int index = 0; index < layout->lineCount(); ++index) {
        const QTextLine line = layout->lineAt(index);
        if (!line.isValid()) {
            continue;
        }
        const int lineStart = line.textStart();
        const int lineEnd = lineStart + line.textLength();
        if (relativePosition >= lineStart && relativePosition <= lineEnd) {
            targetLine = line;
            break;
        }
    }

    if (!targetLine.isValid()) {
        const QFontMetricsF metrics(document.defaultFont());
        return QRectF(blockRect.left(), blockRect.top(), kTextCursorWidth,
                      qMax<qreal>(1.0, metrics.height()));
    }

    const int lineStart = targetLine.textStart();
    const int lineEnd = lineStart + targetLine.textLength();
    const int blockCursor = qBound(lineStart, relativePosition, lineEnd);
    const qreal x = documentCursorX(targetLine, blockRect, blockCursor);
    return QRectF(x, blockRect.top() + targetLine.y(), kTextCursorWidth,
                  qMax<qreal>(1.0, targetLine.height()));
}

QRectF caretPaintRectInDocument(const DocumentLayout& layout, int cursorPosition) {
    QRectF rect = cursorRectInDocument(layout.textDocument(), cursorPosition);
    if (rect.isEmpty()) {
        rect.setHeight(qMax(1.0, QFontMetricsF(layout.textDocument().defaultFont()).height()));
    }
    // A flat-cap caret stroke is centered on the insertion position. Painting
    // and invalidation must use the same zoom-scaled width on both sides of it.
    const double width =
        qMax(1.0, kTextCursorWidth * layout.safeZoom) / layout.documentToViewScale();
    return QRectF(rect.left() - width / 2.0, rect.top(), width, rect.height());
}

SingleLineLayout createSingleLineLayout(const QString& text, const QFont& baseFont,
                                        const SnowSceneDisplayItem& item, double zoom) {
    SingleLineLayout result;
    result.resolution = resolveFont(baseFont, item, zoom);
    result.layout = std::make_unique<QTextLayout>(text, result.resolution.font);
    result.layoutBounds = layoutSingleLineText(*result.layout);
    if (result.layoutBounds.isValid() && !result.layoutBounds.isEmpty()) {
        const QRectF inkBounds = layoutInkBounds(*result.layout);
        result.visualBounds =
            inkBounds.isValid() && !inkBounds.isEmpty() ? inkBounds : result.layoutBounds;
    }
    return result;
}

} // namespace snow_canvas_text_layout
