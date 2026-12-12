// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "snow_shot/image/screenshotresultcompositor.h"
#include "widgets/checkerboard.h"

#include <QPainter>

void ScreenshotSelectionShadowRenderer::renderPreview(
    QPainter& painter, const QRectF& selectionBounds, qreal cornerRadius, qreal shadowWidth,
    const QColor& shadowColor, qreal devicePixelRatio, const QWidget* widget) {
    if (shadowWidth <= 0)
        return;
    const QRectF outer =
        selectionBounds.adjusted(-shadowWidth, -shadowWidth, shadowWidth, shadowWidth);
    painter.save();
    painter.setClipRegion(QRegion(outer.toAlignedRect()), Qt::IntersectClip);
    QPainterPath perimeter;
    perimeter.setFillRule(Qt::OddEvenFill);
    perimeter.addRect(outer);
    perimeter.addPath(screenshotSelectionPath(selectionBounds, {}, cornerRadius));
    painter.fillPath(perimeter, adqt::widgets::themedCheckerboardBrush(widget));
    painter.restore();
    renderResultShadow(painter, selectionBounds, cornerRadius, shadowWidth, shadowColor,
                       devicePixelRatio);
}
