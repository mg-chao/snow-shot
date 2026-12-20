#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTLAYOUT_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTLAYOUT_H

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshottextannotationgeometry.h"
#include <QFont>
#include <QTextLayout>
#include <memory>
#include <vector>

class QPainter;

// Owns text-shaping data on the calling thread; independent of widgets and theme state.
class ScreenshotOcrTextLayout final {
  public:
    enum class PaintMode { TextAndSelection, SelectionOnly, TextOnly };

    // Available space at the source font size. Shared by previews and completed translations.
    struct TranslationLayout {
        qreal width;
        qreal height;
        qreal firstLineIndent;
        qreal lineAdvance;
        std::optional<ScreenshotOcrSourceTextMetrics> source;
        bool operator==(const TranslationLayout&) const = default;
    };

    struct SmartMergeLayout {
        QSizeF box;
        // Determines spacing and supplies a size estimate when the fitted source font is unknown.
        qreal sourceInkThickness;
        std::optional<qreal> sourceFontSize;
        QVector<qreal> sourceCenters;
        qreal sourceAdvance;
        Qt::Alignment horizontalAlignment;
        bool operator==(const SmartMergeLayout&) const = default;
    };

    struct SourceRows {
        QVector<QRectF> bounds;
        // Several detector boxes can share one fitted row. Keep them in row order
        // so recoloring can pick the largest known ink without repeating geometry work.
        struct Word {
            qsizetype index;
            qsizetype row;
            qreal area;
        };
        QVector<Word> words;
    };

    void configure(const QString& text, const QFont& font, const QColor& textColor,
                   const ScreenshotOcrTextRange& selection, ScreenshotOcrTextDirection direction,
                   qreal targetAspectRatio, bool paragraph, const SourceRows& sourceRows = {},
                   std::optional<qreal> fontSizeCapRatio = {},
                   std::optional<TranslationLayout> translation = {},
                   std::optional<SmartMergeLayout> smartMerge = {});
    // Update paint colors without changing glyph placement or selection.
    bool updateColors(const ScreenshotOcrLine& line, const QColor& defaultTextColor);
    void setSelection(const ScreenshotOcrTextRange& selection);
    [[nodiscard]] int cursorPositionAt(const QPointF& itemPosition) const;
    [[nodiscard]] QVector<ScreenshotTextAnnotationFragment>
    rangeFragments(const ScreenshotOcrTextRange& range) const;

    [[nodiscard]] bool usesSourceRows() const {
        return !m_fittedRows.empty();
    }

    [[nodiscard]] bool glyphRasterCacheable() const {
        return m_glyphRasterCacheable;
    }

    [[nodiscard]] QRectF boundingRect() const;
    // Font size in layout coordinates, including the internal source-row transform.
    [[nodiscard]] qreal fontPixelSize() const {
        return m_font.pixelSize() * m_sourceRowScale;
    }
    [[nodiscard]] ScreenshotOcrSourceTextMetrics sourceTextMetrics() const;
    // The row selection spans the full paragraph width, even when the letters do not.
    [[nodiscard]] QSizeF translationExtent() const {
        return {m_reflowRows.isEmpty() ? m_bounds.width() : m_reflowWidth, m_bounds.height()};
    }
    [[nodiscard]] Qt::Alignment translationAlignment() const {
        return m_smartMerge ? m_smartMerge->horizontalAlignment : Qt::AlignLeft;
    }
    [[nodiscard]] qreal smartMergeScale() const {
        return m_smartMergeScale;
    }
    [[nodiscard]] QRectF glyphRasterBounds() const {
        return m_glyphRasterBounds;
    }
    void paint(QPainter* painter, const QColor& selectionBackground = {},
               const QColor& selectionForeground = {},
               PaintMode mode = PaintMode::TextAndSelection) const;

  private:
    struct FittedRow {
        int textStart = 0;
        int textLength = 0;
        std::unique_ptr<QTextLayout> layout;
        QTransform transform;
        QRectF bounds;
    };
    bool fitSourceRows(qreal aspectRatio);
    void fitSmartMerge(const SmartMergeLayout& geometry);
    void positionVerticalColumns(const QVector<qreal>& lefts, qreal columnWidth);
    void updateGlyphRasterCacheability();

    struct VerticalGlyph {
        int textStart = 0;
        int textLength = 0;
        bool rotated = false;
        std::unique_ptr<QTextLayout> layout;
        QRectF inkBounds;
        QRectF cell{};
    };
    struct VerticalColumn {
        int start;
        int length;
    };
    [[nodiscard]] QRectF verticalCell(std::size_t index) const;

    QString m_text;
    QFont m_font;
    QColor m_textColor;
    ScreenshotOcrTextRange m_selection;
    ScreenshotOcrTextDirection m_direction = ScreenshotOcrTextDirection::Horizontal;
    std::unique_ptr<QTextLayout> m_layout;
    QTextLine m_line;
    std::vector<VerticalGlyph> m_verticalGlyphs;
    std::vector<FittedRow> m_fittedRows;
    QVector<QRectF> m_sourceRows;
    QVector<SourceRows::Word> m_sourceWords;
    QVector<QColor> m_sourceRowColors;
    QVector<int> m_graphemeBoundaries;
    qreal m_verticalCellAdvance = 0.0;
    qreal m_targetAspectRatio = 0.0;
    qreal m_sourceRowScale = 1.0;
    std::optional<qreal> m_fontSizeCapRatio;
    std::optional<TranslationLayout> m_translation;
    std::optional<SmartMergeLayout> m_smartMerge;
    qreal m_smartMergeScale = 0;
    QVector<QRectF> m_reflowRows;
    qreal m_reflowWidth = 0;
    QVector<VerticalColumn> m_verticalColumns;
    bool m_paragraph = false;
    bool m_glyphRasterCacheable = true;
    QPointF m_layoutOrigin;
    QRectF m_bounds;
    QRectF m_glyphRasterBounds;
};

[[nodiscard]] bool
configureScreenshotOcrTextLayout(ScreenshotOcrTextLayout& layout, const ScreenshotOcrLine& line,
                                 const QTransform& canvasToOutput, QFont font,
                                 const QColor& textColor, const ScreenshotOcrTextRange& selection,
                                 QTransform* textToOutput, qreal* fittedFontPixelSize = nullptr);

// Capture rendered OCR metrics before replacing the source text with its translation.
void prepareScreenshotOcrTranslationLayout(QVector<ScreenshotOcrLine>& translation,
                                           const QVector<ScreenshotOcrLine>& source,
                                           const QVector<QVector<int>>& sourceIndices,
                                           const QFont& font, bool smartMerge = false);

#endif
