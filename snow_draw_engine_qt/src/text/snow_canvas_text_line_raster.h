#pragma once

#include "snow_canvas_text_paint_cache.h"

#include <QImage>
#include <QPainter>
#include <QPicture>
#include <QTextLayout>

#include <functional>
#include <map>

namespace snow_canvas_text_render {

struct LineTile {
    QImage image;
    QImage coverage;
    QRgb rgb = 0;
    quint64 lastUse = 0;
    std::size_t bytes() const;
};

struct LineLayer {
    QTransform grid;
    QRect bounds;
    qreal advance = 0;
    qreal em = 0;
    qreal opacity = 1;
    double strokeWidth = 0;
    QRgb color = 0;
    QPainter::RenderHints hints{};
    bool approximate = false;
    std::map<std::pair<int, int>, LineTile> tiles;
    std::size_t bytes = 0;
    quint64 clock = 0;
};

struct LineResources {
    LineLayer foreground;
    LineLayer outline;
    QPicture strokeShape;
    double recordedWidth = 0;
    // Signed distance in field pixels, stored in fixed point (32768 = contour, 64 units per pixel).
    QImage distance;
    QRect fieldPixels;
    qreal fieldScale = 0;
    std::size_t bytes() const;
};

struct LinePaint {
    QTextLine line;
    QPointF blockAnchor;
    QRectF ink; // Coordinates relative to the aligned baseline.
    qreal advance;
    qreal em;
    double strokeWidth; // Document units.
    double styleWidth;  // Canvas units, preserved across camera transforms.
    QColor color;
    PaintQuality quality;
    bool stroke;
};

// Painter origin is the visual line's current baseline. Returns true when its pixels
// need a final-quality repaint. The native outline line is requested only on a cache miss.
bool paintLine(QPainter& painter, const LinePaint& line, LineResources& resources,
               const std::function<QTextLine(const QColor&)>& nativeOutline,
               PaintStatistics& stats);

} // namespace snow_canvas_text_render
