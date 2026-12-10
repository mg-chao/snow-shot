#pragma once

#include <QFont>
#include <QHash>
#include <QColor>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTextDocument>
#include <QTextLayout>
#include <QTransform>
#include <QVector>

#include <memory>
#include <optional>

#include "snow_draw_engine.h"

namespace snow_canvas_text_layout {

struct FontResolution {
    QFont font;
    double scale = 1.0;
};

struct DocumentLayout {
    double safeZoom = 1.0;
    double itemWidth = 1.0;
    double itemHeight = 1.0;
    double topOffset = 0.0;
    double documentToCanvasScale = 1.0;
    std::shared_ptr<QTextDocument> document;

    double documentToViewScale() const {
        return documentToCanvasScale * safeZoom;
    }
    QTextDocument& textDocument() {
        return *document;
    }
    const QTextDocument& textDocument() const {
        return *document;
    }
};

struct SingleLineLayout {
    FontResolution resolution;
    std::unique_ptr<QTextLayout> layout;
    QRectF layoutBounds;
    QRectF visualBounds;

    QTextLayout& textLayout() {
        return *layout;
    }
    const QTextLayout& textLayout() const {
        return *layout;
    }
};

// Qt is the exact text layout authority. Rust owns layout intent and stores the
// returned rectangle, but all glyph metrics, wrapping, cursor geometry, and
// editor range geometry are resolved here.
FontResolution resolveFont(QFont baseFont, const SnowSceneDisplayItem& item, double zoom);
QFont fontForItem(QFont baseFont, const SnowSceneDisplayItem& item, double zoom);
void applyFontPixelSize(QFont& font, double pixelSize);

// A text measurement in canvas units: the stored layout rectangle (wrap or natural width plus
// the auto-resize safety margin, document height) together with the painted
// ink box (widest laid-out line, document height). Serial connectors and dirty
// regions anchor to the ink box aligned inside the layout rectangle, so both
// must travel together.
struct TextMeasuredLayout {
    QSizeF layout;
    QSizeF content;
};

// Thread-confined editable document. View projection and paint styles never invalidate shaping.
class RetainedDocument {
  public:
    std::shared_ptr<QTextDocument> prepare(const SnowSceneDisplayItem& item, const QFont& font,
                                           double width, const QString& text);
    double unwrappedWidth(const QString& text, const QFont& font);
    void clear();

  private:
    std::shared_ptr<QTextDocument> m_document;
    QString m_text;
    QFont m_widthFont;
    QHash<QString, double> m_paragraphWidths;
};

QSizeF measureNaturalText(const QString& text, const QFont& baseFont,
                          const SnowSceneDisplayItem& item);
TextMeasuredLayout measureNaturalTextLayout(const QString& text, const QFont& baseFont,
                                            const SnowSceneDisplayItem& item);
// Resolves natural width and optional wrapping with one QTextDocument layout.
TextMeasuredLayout measureAutomaticTextLayout(const QString& text, const QFont& baseFont,
                                              const SnowSceneDisplayItem& item,
                                              std::optional<double> maximumWidth = std::nullopt,
                                              RetainedDocument* retained = nullptr);
QSizeF measureWrappedText(const QString& text, const QFont& baseFont,
                          const SnowSceneDisplayItem& item, double width);
TextMeasuredLayout measureWrappedTextLayout(const QString& text, const QFont& baseFont,
                                            const SnowSceneDisplayItem& item, double width,
                                            RetainedDocument* retained = nullptr);
double measureMinimumWrappedWidth(const QFont& baseFont, const SnowSceneDisplayItem& item);

struct GraphemeMetrics {
    double minimumWidth = 1.0;
    double inkReserve = 0.0;
};
GraphemeMetrics measureGraphemeMetrics(const QString& text, const QFont& baseFont,
                                       const SnowSceneDisplayItem& item);

DocumentLayout createDocumentLayout(const SnowSceneDisplayItem& item, const QFont& baseFont,
                                    double zoom, const QString& text, bool substituteEmptyText,
                                    RetainedDocument* retained = nullptr);
QTransform documentToViewTransform(const SnowSceneDisplayItem& item, const QPointF& centerView,
                                   const DocumentLayout& layout);
void drawDocument(QPainter& painter, const DocumentLayout& layout,
                  const QColor& textColor = QColor());
QRectF documentRectToLocalItemRect(const QRectF& documentRect, const DocumentLayout& layout);
QVector<QRectF> rangeRectsInDocument(const QTextDocument& document, int rangeStart, int rangeEnd);
QRectF cursorRectInDocument(const QTextDocument& document, int cursorPosition);
QRectF caretPaintRectInDocument(const DocumentLayout& layout, int cursorPosition);
SingleLineLayout createSingleLineLayout(const QString& text, const QFont& baseFont,
                                        const SnowSceneDisplayItem& item, double zoom);

} // namespace snow_canvas_text_layout
