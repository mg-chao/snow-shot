#pragma once

#include "snow_canvas_text.h"
#include "snow_canvas_text_paint_cache.h"
#include "snow_canvas_text_render.h"

#include <QApplication>
#include <QFontDatabase>
#include <QPainter>

namespace outlined_text_fixture {

inline void installFonts() {
#if defined(Q_OS_WIN)
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/arial.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
#endif
}

struct Fixture {
    SnowCanvasSceneItem item;
    QFont font{QStringLiteral("Microsoft YaHei")};
    QPointF position{320, 190};
    double angle = 0;
    double zoom = 1;
    double dpr = 1;
    QStringList lines{QStringLiteral("Outlined Latin text"), QStringLiteral("第二行中文输入"),
                      QStringLiteral("مرحبا بالعالم"), QStringLiteral("Final line")};

    Fixture() {
        item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
        item.element_id = {3, 1};
        item.width = 480;
        item.height = 255;
        item.font_size = 32;
        item.stroke_width = 4;
        item.opacity = 1;
        item.text_color = {38, 72, 136, 255};
        item.stroke = {228, 84, 36, 255};
        item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_TOP;
        updateText();
    }
    void updateText() {
        snow_canvas_text::copyTextToSceneItem(item, lines.join(QLatin1Char('\n')));
    }
    QImage frame(snow_canvas_text_render::PaintCache* cache,
                 snow_canvas_text_render::PaintQuality quality =
                     snow_canvas_text_render::PaintQuality::Exact) {
        QImage image(QSize(qRound(680 * dpr), qRound(410 * dpr)),
                     QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setClipRect(QRectF(0, 0, 680, 410));
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(position);
        painter.rotate(angle);
        if (item.text_mirrored)
            painter.scale(-1, 1);
        painter.setOpacity(item.opacity);
        const QRectF local(-item.width * zoom / 2, -item.height * zoom / 2, item.width * zoom,
                           item.height * zoom);
        if (cache) {
            cache->beginFrame(quality);
            cache->paint(painter, item, font, local, zoom);
        } else {
            snow_canvas_text_render::drawBackground(painter, item, font, local, zoom);
            snow_canvas_text_render::drawStroke(painter, item, font, local, zoom);
            snow_canvas_text_render::drawContents(painter, item, font, local, zoom);
        }
        return image;
    }
};

} // namespace outlined_text_fixture
