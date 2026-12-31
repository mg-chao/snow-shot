#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRPRESENTATION_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRPRESENTATION_H

#include "snow_shot/presentation/screenshotocrtextedit.h"

#include <QHash>
#include <QColor>
#include <QFont>
#include <QPolygonF>
#include <QRect>
#include <QString>
#include <QTransform>
#include <QVector>
#include <atomic>
#include <optional>
#include <memory>

namespace snow_shot::presentation {
struct TranslationSpace;
} // namespace snow_shot::presentation

class QImage;

enum class ScreenshotOcrTextDirection {
    Horizontal,
    Vertical,
};

// Measurements of the rendered source row, in units of its fitted font size.
struct ScreenshotOcrSourceTextMetrics {
    qreal spacingEm = 0; // Extra letter spacing for a row, cell advance for a vertical column.
    qreal inkAscentEm = 0;
    qreal inkDescentEm = 0;
    qreal inkThicknessEm = 0;            // Painted row height or column width.
    std::optional<QFont> measuredFont{}; // Set when caching the source metrics for a translation.
    bool operator==(const ScreenshotOcrSourceTextMetrics&) const = default;
};

// Measured on the rendered blur and tint. An empty range means no opaque samples.
struct ScreenshotOcrLuminanceRange {
    double minimum = 1;
    double maximum = 0;
    bool operator==(const ScreenshotOcrLuminanceRange&) const = default;
    [[nodiscard]] static ScreenshotOcrLuminanceRange
    sample(const QImage& filtered, const QRectF& canvasRect, const QPolygonF& quad);
    void include(double luminance);
    // Strict contrast for theme colors and translations extending outside the source box.
    [[nodiscard]] bool readable(double ink) const;
    [[nodiscard]] QColor contrastingTextColor(const QColor& source,
                                              const QColor& fallback = {}) const;
};

// An overlay starts with source text. Translated output can be identical to its source.
enum class ScreenshotOcrTextState { Source, StreamingTranslation, Translated };

struct ScreenshotOcrLine {
    QString text;
    qreal confidence = 0.0;
    QPolygonF quad;
    ScreenshotOcrTextDirection direction = ScreenshotOcrTextDirection::Horizontal;
    QVector<QPolygonF> sourceLineQuads{};
    bool paragraph = false;
    QColor backgroundFillColor{};
    // Derived translation-only limit: effective font size / quad cross-axis size.
    // Kept independent of translated text and reconstructed from source OCR on restore.
    std::optional<qreal> fontSizeCapRatio{};
    ScreenshotOcrTextState textState = ScreenshotOcrTextState::Source;
    std::optional<ScreenshotOcrSourceTextMetrics> sourceTextMetrics{};
    // Derived from original pixels. Invalid means insufficient evidence; never a render default.
    QColor sourceTextColor{};
    // Aligned with sourceLineQuads, including separate word boxes on the same visual row.
    QVector<QColor> sourceLineTextColors{};
    // Derived translation provenance; never produced by OCR recognition.
    QVector<int> sourceLineIndices{};
    bool smartMergeTranslation = false;
    ScreenshotOcrLuminanceRange blurredBackground{};

    // Unit coordinates of the original quad. Erasure, OCR and persistence always use quad.
    // An empty rectangle means that the source fit is unchanged.
    QRectF translationRect{};
    [[nodiscard]] QPolygonF displayQuad() const;
    [[nodiscard]] QColor readableInk(const QColor& ink, const QColor& fallback) const;

    [[nodiscard]] bool hasTranslationOutput() const {
        return textState != ScreenshotOcrTextState::Source;
    }
    [[nodiscard]] bool translationStreaming() const {
        return textState == ScreenshotOcrTextState::StreamingTranslation;
    }
};

struct ScreenshotOcrTextPosition {
    int lineIndex = -1;
    int characterIndex = 0;

    [[nodiscard]] bool valid() const {
        return lineIndex >= 0 && characterIndex >= 0;
    }
};

// Preserve distinct source ink on a solid fill and strengthen faint strokes toward black or white.
[[nodiscard]] QColor screenshotOcrContrastingTextColor(const QColor& background,
                                                       const QColor& source = {});

enum class ScreenshotOcrLineSelectionPreview { None, Select, Deselect };

class ScreenshotOcrPresentation;

// Copy with the lines into worker snapshots. Reuse requires the original image,
// canvas mapping and exclusion geometry, even for rows without detectable ink.
class ScreenshotOcrColorCache final {
    friend void prepareScreenshotOcrTextColors(ScreenshotOcrPresentation&, const QImage&,
                                               const QRectF&, const std::atomic_bool*);
    friend void prepareScreenshotOcrFillColors(ScreenshotOcrPresentation&, const QImage&,
                                               const QRectF&, bool, const std::atomic_bool*);
    // Immutable after sampling. Grouped translations share these rows in original order.
    struct SourceRow {
        QPolygonF quad;
        QColor ink;
        qreal area;
    };
    struct FillGeometry {
        QPolygonF quad;
        bool solid;
        QColor sourceTextColor;
        QColor fill;
    };
    qint64 m_textColorImageKey = 0;
    QRectF m_textColorCanvasRect;
    QVector<SourceRow> m_sourceRows;
    qint64 m_fillColorImageKey = 0;
    QRectF m_fillColorCanvasRect;
    QVector<FillGeometry> m_fillColorGeometry;

    bool matchesSourceRows(const QVector<ScreenshotOcrLine>& lines) const;
    enum class RowOrder { Fresh, Cached, Reordered };
    void applyTextColors(QVector<ScreenshotOcrLine>& lines, RowOrder order) const;
};

class ScreenshotOcrPresentation final {
  public:
    QRect selection;
    QVector<ScreenshotOcrLine> lines;
    ScreenshotOcrColorCache colorCache;
    std::shared_ptr<const snow_shot::presentation::TranslationSpace> translationSpace;
    // Explicit policy: missing color evidence must never select Blur in Background Fill mode.
    bool solidBackgroundFill = false;

    void prepareForRendering();
    // Publish worker-prepared colors without replacing live text or selection state.
    bool applyPreparedColors(const ScreenshotOcrPresentation& source,
                             QVector<int>* changedLines = nullptr);
    void setLineText(int lineIndex, const QString& text,
                     ScreenshotOcrTextState state = ScreenshotOcrTextState::Source);
    void copyTranslationRects(const ScreenshotOcrPresentation& source, const QVector<int>& indices);
    [[nodiscard]] QVector<int> clearTranslationRects(const QVector<int>& indices);
    [[nodiscard]] QVector<int> applyTranslationRects(const QVector<QRectF>& rects);
    [[nodiscard]] bool empty() const;
    [[nodiscard]] int lineAt(const QPointF& canvasPosition) const;
    [[nodiscard]] ScreenshotOcrTextPosition textPositionAt(const QPointF& canvasPosition,
                                                           bool useClosestLine = false) const;
    [[nodiscard]] bool hasTextSelection() const;
    [[nodiscard]] bool textSelectionActive() const;
    [[nodiscard]] quint64 selectionRevision() const;
    [[nodiscard]] quint64 lineSelectionRevision(int lineIndex) const;
    // Null means the reader skipped a revision and must check individual line revisions.
    [[nodiscard]] const QVector<int>* selectionChangesSince(quint64 revision) const;
    [[nodiscard]] ScreenshotOcrTextPosition selectionAnchor() const;
    [[nodiscard]] ScreenshotOcrTextPosition selectionFocus() const;
    [[nodiscard]] QString selectedText() const;
    [[nodiscard]] bool lineSelected(int lineIndex) const;
    [[nodiscard]] ScreenshotOcrTextRange textSelectionForLine(int lineIndex) const;
    // Map committed preview positions to the newline-separated source. A stale
    // presentation must never turn a failed mapping into a whole-document edit.
    [[nodiscard]] std::optional<ScreenshotOcrTextSelection>
    textSelectionIn(QStringView source) const;
    [[nodiscard]] bool lineBoxSelectionActive() const;
    [[nodiscard]] bool hasBoxSelectableText(const QRectF& visibleRect, bool translatedOnly);
    [[nodiscard]] QRectF lineBoxSelectionRect() const;
    [[nodiscard]] ScreenshotOcrLineSelectionPreview lineSelectionPreview(int lineIndex) const;

    void clearTextSelection();
    void selectAll();
    void beginTextSelection(const QPointF& canvasPosition);
    void beginTextSelection(const ScreenshotOcrTextPosition& position);
    void updateTextSelection(const QPointF& canvasPosition);
    void updateTextSelection(const ScreenshotOcrTextPosition& position);
    void finishTextSelection();
    void beginLineBoxSelection(const QPointF& origin);
    void updateLineBoxSelection(const QRectF& rectangle);
    void finishLineBoxSelection();
    void cancelLineBoxSelection();
    void copyCommittedSelectionFrom(const ScreenshotOcrPresentation& source);

  private:
    struct CachedLineGeometry {
        QRectF bounds;
        QTransform canvasToNormalized;
        QVector<int> graphemeBoundaries;
        bool hasNormalizedTransform = false;
        bool hasPositiveQuadArea = false;
        bool axisAlignedQuad = false;
    };

    void indexLine(int lineIndex, bool replacing);
    template <typename Indices, typename RectAt>
    QVector<int> updateTranslationRects(const Indices& indices, RectAt rectAt);
    struct LineSelection {
        ScreenshotOcrTextRange range;
        bool fullLine = false;
    };

    [[nodiscard]] int closestLine(const QPointF& canvasPosition) const;
    [[nodiscard]] ScreenshotOcrTextPosition
    normalizedTextPosition(const ScreenshotOcrTextPosition& position) const;
    void beginSelectionChange();
    void markSelectionLineChanged(int lineIndex);
    void markCommittedSelectionChanged();
    void clearLineBoxPreview();
    void materializeSparseSelection();
    [[nodiscard]] bool lineFullySelected(int lineIndex) const;
    void refreshLineBoxPreview();
    void findLinesIntersectingRectangle(const QRectF& rectangle);

    ScreenshotOcrTextPosition m_selectionAnchor;
    ScreenshotOcrTextPosition m_selectionFocus;
    QVector<CachedLineGeometry> m_cachedLineGeometry;
    QHash<quint64, QVector<int>> m_linesByCell;
    QVector<int> m_unindexedLines;
    QVector<int> m_wholeGeometryBoxCandidates;
    QHash<int, LineSelection> m_sparseSelection;
    QVector<quint8> m_boxDeselectAtPress;
    QVector<ScreenshotOcrLineSelectionPreview> m_boxPreviewActions;
    QVector<int> m_boxCandidates;
    QVector<int> m_boxCandidateScratch;
    QVector<quint64> m_lineSelectionRevisions;
    QVector<quint64> m_hitTestVisitRevisions;
    QVector<int> m_changedSelectionLines;
    QRectF m_lineBoxRectangle;
    QRectF m_lineGeometryBounds;
    quint64 m_selectionRevision = 0;
    quint64 m_previousSelectionRevision = 0;
    quint64 m_hitTestVisitRevision = 0;
    bool m_dragging = false;
    bool m_lineBoxDragging = false;
    bool m_sparseSelectionActive = false;
    bool m_allTextSelected = false;
    bool m_geometryPrepared = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOCRPRESENTATION_H
