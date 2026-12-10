#include "snow_canvas_text_editor_overlay.h"

#include "snow_canvas_text_layout.h"

#include <QAbstractTextDocumentLayout>
#include <QBrush>
#include <QColor>
#include <QPainter>
#include <QPen>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QVector>
#include <QtMath>

namespace snow_canvas_text_editor_overlay {
namespace {

namespace text_layout = snow_canvas_text_layout;

QColor toQColor(const SnowColorRgba8& color) {
    return QColor(color.r, color.g, color.b, color.a);
}

} // namespace

void renderSelection(QPainter& painter, const SnowSceneDisplayItem& item, const QString& text,
                     int selectionStart, int selectionEnd, const QFont& baseFont,
                     const QPointF& centerView, double zoom,
                     snow_canvas_text_layout::RetainedDocument* retained) {
    if (selectionStart == selectionEnd) {
        return;
    }

    text_layout::DocumentLayout layout =
        text_layout::createDocumentLayout(item, baseFont, zoom, text, true, retained);
    const QVector<QRectF> documentRects =
        text_layout::rangeRectsInDocument(layout.textDocument(), selectionStart, selectionEnd);
    if (documentRects.isEmpty()) {
        return;
    }

    const QColor highlight(0x33, 0x99, 0xff, 0x78);

    painter.save();
    painter.translate(centerView);
    painter.rotate(qRadiansToDegrees(item.rotation));
    if (item.text_mirrored)
        painter.scale(-1, 1);
    painter.setPen(Qt::NoPen);
    painter.setBrush(highlight);
    for (const auto& rect : documentRects)
        painter.drawRect(text_layout::documentRectToLocalItemRect(rect, layout));
    painter.restore();
}

void renderSelectedText(QPainter& painter, const SnowSceneDisplayItem& item, const QString& text,
                        int selectionStart, int selectionEnd, const QFont& baseFont,
                        const QPointF& centerView, double zoom,
                        snow_canvas_text_layout::RetainedDocument* retained) {
    if (selectionStart == selectionEnd) {
        return;
    }

    QColor selectedTextColor(Qt::white);
    selectedTextColor.setAlpha(item.text_color.a);
    if (selectedTextColor.alpha() == 0) {
        return;
    }

    text_layout::DocumentLayout layout =
        text_layout::createDocumentLayout(item, baseFont, zoom, text, true, retained);
    QTextDocument& document = layout.textDocument();
    const QVector<QRectF> documentRects =
        text_layout::rangeRectsInDocument(document, selectionStart, selectionEnd);
    if (documentRects.isEmpty()) {
        return;
    }

    QAbstractTextDocumentLayout::PaintContext context;
    context.palette.setColor(QPalette::Text, Qt::transparent);
    QAbstractTextDocumentLayout::Selection selection;
    selection.cursor = QTextCursor(&document);
    const int end = document.characterCount() - 1;
    selection.cursor.setPosition(qBound(0, selectionStart, end));
    selection.cursor.setPosition(qBound(0, selectionEnd, end), QTextCursor::KeepAnchor);
    selection.format.setForeground(selectedTextColor);
    context.selections.append(selection);

    painter.save();
    painter.setTransform(text_layout::documentToViewTransform(item, centerView, layout), true);
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));
    for (const auto& rect : documentRects) {
        painter.save();
        painter.setClipRect(rect, Qt::IntersectClip);
        context.clip = rect;
        document.documentLayout()->draw(&painter, context);
        painter.restore();
    }
    painter.restore();
}

void renderCaret(QPainter& painter, const SnowSceneDisplayItem& item, const QString& text,
                 int cursorPosition, const QFont& baseFont, const QPointF& centerView, double zoom,
                 snow_canvas_text_layout::RetainedDocument* retained) {
    if (item.font_size <= 0.0) {
        return;
    }

    text_layout::DocumentLayout layout =
        text_layout::createDocumentLayout(item, baseFont, zoom, text, true, retained);
    if (layout.textDocument().documentLayout() == nullptr) {
        return;
    }

    const QRectF cursorRect = text_layout::caretPaintRectInDocument(layout, cursorPosition);

    QColor caretColor = toQColor(item.text_color);
    if (caretColor.alpha() == 0) {
        caretColor = QColor(0x1e, 0x1e, 0x1e);
    }
    QPen pen(caretColor);
    pen.setWidthF(cursorRect.width());
    pen.setCapStyle(Qt::FlatCap);

    painter.save();
    painter.setTransform(text_layout::documentToViewTransform(item, centerView, layout), true);
    painter.setPen(pen);
    painter.drawLine(QPointF(cursorRect.center().x(), cursorRect.top()),
                     QPointF(cursorRect.center().x(), cursorRect.bottom()));
    painter.restore();
}

void renderPreeditUnderline(QPainter& painter, const SnowSceneDisplayItem& item,
                            const QString& text, int preeditStart, int preeditLength,
                            const QFont& baseFont, const QPointF& centerView, double zoom,
                            snow_canvas_text_layout::RetainedDocument* retained) {
    if (preeditLength <= 0 || item.font_size <= 0.0) {
        return;
    }

    text_layout::DocumentLayout layout =
        text_layout::createDocumentLayout(item, baseFont, zoom, text, true, retained);
    const QVector<QRectF> documentRects = text_layout::rangeRectsInDocument(
        layout.textDocument(), preeditStart, preeditStart + preeditLength);
    if (documentRects.isEmpty()) {
        return;
    }

    QColor underlineColor = toQColor(item.text_color);
    if (underlineColor.alpha() == 0) {
        underlineColor = QColor(0x1e, 0x1e, 0x1e);
    }
    QPen pen(underlineColor);
    pen.setWidthF(qMax(1.0, layout.safeZoom) / layout.documentToViewScale());
    pen.setStyle(Qt::DashLine);

    painter.save();
    painter.setTransform(text_layout::documentToViewTransform(item, centerView, layout), true);
    painter.setPen(pen);
    for (const QRectF& documentRect : documentRects) {
        const qreal y = documentRect.bottom() - 1.0;
        painter.drawLine(QLineF(documentRect.left(), y, documentRect.right(), y));
    }
    painter.restore();
}

} // namespace snow_canvas_text_editor_overlay
