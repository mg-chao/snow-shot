// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshottranslationdocument.h"
#include "previewrenderer.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QPainter>
#include <QTextDocument>
#include <cmath>
#include <limits>

ScreenshotTranslationDocumentStyle ScreenshotTranslationDocumentStyle::applicationDefault() {
    ScreenshotTranslationDocumentStyle style;
    style.font = QApplication::font();
    style.palette = QApplication::palette();
    style.background = style.palette.window().color();
    return style;
}

QImage
ScreenshotTranslationDocumentStyle::render(const QString& text,
                                           const std::function<bool(qint64)>& reserveBytes) const {
    if (text.isEmpty() || width <= 0 || !std::isfinite(devicePixelRatio) || devicePixelRatio <= 0)
        return {};
    QTextDocument document;
    document.setUndoRedoEnabled(false);
    document.setDefaultFont(font);
    document.setDefaultTextOption(textOption);
    document.setDocumentMargin(margin);
    document.setPlainText(text);
    document.setTextWidth(width);
    const auto extent = document.documentLayout()->documentSize() * devicePixelRatio;
    if (!std::isfinite(extent.width()) || !std::isfinite(extent.height()) ||
        extent.width() > std::numeric_limits<int>::max() ||
        extent.height() > std::numeric_limits<int>::max() || extent.isEmpty())
        return {};
    const QSize pixels(qCeil(extent.width()), qCeil(extent.height()));
    if (!snow_shot::presentation::previewFitsRaster(pixels, 1.0) ||
        (reserveBytes && !reserveBytes(qint64(pixels.width()) * pixels.height() * 4)))
        return {};
    QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.setDevicePixelRatio(devicePixelRatio);
    image.fill(background);
    QPainter painter(&image);
    QAbstractTextDocumentLayout::PaintContext context;
    context.palette = palette;
    document.documentLayout()->draw(&painter, context);
    return image;
}
