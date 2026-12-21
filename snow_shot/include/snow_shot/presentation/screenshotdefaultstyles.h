#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTDEFAULTSTYLES_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTDEFAULTSTYLES_H

#include "snow_draw_qt/snow_canvas_types.h"

#include <QColor>
#include <QHash>
#include <QSet>
#include <QStringList>

namespace snow_shot::presentation {
inline SnowCanvasStyleDefaults screenshotCanvasStyleDefaults() {
    const QColor red(0xf5, 0x22, 0x2d, 255);
    const QColor redAccent(0xf4, 0x21, 0x2c, 255);
    const QColor highlight(0xff, 0x78, 0x75, 255);
    const QColor fill(0xff, 0xcc, 0xc7, 255);
    const QColor transparent(0xff, 0xff, 0xff, 0);

    SnowCanvasStyleDefaults defaults;
    defaults.rectangle.fill = fill;
    defaults.rectangle.fillStyle = SnowCanvasFillStyle::Border;
    defaults.rectangle.stroke = red;
    defaults.rectangle.strokeWidth = 2.0;
    defaults.rectangle.strokeStyle = SnowCanvasStrokeStyle::Solid;
    defaults.rectangle.cornerRadii = {6.0, 6.0, 6.0, 6.0};

    defaults.speechBubble = defaults.rectangle;

    defaults.arrow = defaults.rectangle;
    defaults.arrow.startArrowhead = SnowCanvasArrowhead::None;
    defaults.arrow.endArrowhead = SnowCanvasArrowhead::Arrow;
    defaults.arrow.arrowType = SnowCanvasArrowType::Curve;

    defaults.distance.stroke = red;
    defaults.distance.strokeWidth = 2.0;
    defaults.angle.stroke = red;
    defaults.angle.strokeWidth = 2.0;
    defaults.bracket.stroke = red;
    defaults.bracket.strokeWidth = 2.0;
    defaults.magnifier.stroke = red;
    defaults.magnifier.strokeWidth = 2.0;

    defaults.line.fill = fill;
    defaults.line.fillStyle = SnowCanvasFillStyle::Border;
    defaults.line.stroke = red;
    defaults.line.strokeWidth = 2.0;
    defaults.line.strokeStyle = SnowCanvasStrokeStyle::Solid;
    defaults.line.startArrowhead = SnowCanvasArrowhead::None;
    defaults.line.endArrowhead = SnowCanvasArrowhead::None;
    defaults.line.opacity = 1.0;

    defaults.freeDraw = defaults.line;
    defaults.freeDraw.stroke = red;
    defaults.line.arrowType = SnowCanvasArrowType::Curve;

    defaults.rectangleHighlight.fill = highlight;
    defaults.rectangleHighlight.fillStyle = SnowCanvasFillStyle::Solid;
    defaults.rectangleHighlight.stroke = redAccent;
    defaults.rectangleHighlight.strokeWidth = 0.0;
    defaults.rectangleHighlight.strokeStyle = SnowCanvasStrokeStyle::Solid;
    defaults.rectangleHighlight.opacity = 1.0;
    defaults.rectangleHighlight.highlightShape = SnowCanvasHighlightShape::Rectangle;

    defaults.penHighlight.fill = transparent;
    defaults.penHighlight.fillStyle = SnowCanvasFillStyle::Solid;
    defaults.penHighlight.stroke = highlight;
    defaults.penHighlight.strokeWidth = 30.0;
    defaults.penHighlight.strokeStyle = SnowCanvasStrokeStyle::Solid;
    defaults.penHighlight.opacity = 1.0;

    defaults.rectangleFilter = {
        SnowCanvasFilterType::Mosaic,
        0.5,
        1.0,
        2.0,
    };
    defaults.penFilter = defaults.rectangleFilter;
    defaults.penFilter.strokeWidth = 30.0;
    defaults.brushEraser.strokeWidth = 30.0;

    defaults.text.color = red;
    defaults.text.fontSize = 30.0;
    defaults.text.fontFamily.clear();
    defaults.text.fill = fill;
    defaults.text.fillStyle = SnowCanvasFillStyle::Border;
    defaults.text.stroke = QColor(0xff, 0xcc, 0xc7, 255);
    defaults.text.strokeWidth = 0.0;
    defaults.text.cornerRadii = {6.0, 6.0, 6.0, 6.0};
    defaults.text.horizontalAlign = SnowCanvasTextHorizontalAlign::Left;
    defaults.text.verticalAlign = SnowCanvasTextVerticalAlign::Center;
    defaults.text.opacity = 1.0;

    defaults.serialNumber.number = 1;
    defaults.serialNumber.type = SnowCanvasSerialNumberType::OutlinedCircle;
    defaults.serialNumber.color = red;
    defaults.serialNumber.fill = fill;
    defaults.serialNumber.fillStyle = SnowCanvasFillStyle::Border;
    defaults.serialNumber.fontSize = 24.0;
    defaults.serialNumber.fontFamily.clear();
    defaults.serialNumber.strokeWidth = 2.0;
    defaults.serialNumber.strokeStyle = SnowCanvasStrokeStyle::Solid;
    defaults.serialNumber.opacity = 1.0;

    defaults.watermark.color = QColor(0, 0, 0, 255);
    defaults.watermark.text.clear();
    defaults.watermark.fontSize = 16.0;
    defaults.watermark.fontFamily.clear();
    defaults.watermark.angle = 30.0;
    defaults.watermark.gap = 56.0;
    defaults.watermark.opacity = 0.16;

    defaults.spotlight.color = QColor(0, 0, 0, 255);
    defaults.spotlight.opacity = 0.64;
    defaults.spotlightCornerRadii = {6.0, 6.0, 6.0, 6.0};
    defaults.materializeBoundStyles();
    return defaults;
}

inline QSet<SnowCanvasTool> screenshotDrawingTools(const QStringList& toolIds) {
    QSet<SnowCanvasTool> tools;
    const QHash<QString, SnowCanvasTool> toolsById{
        {QStringLiteral("shape"), SnowCanvasTool::Shape},
        {QStringLiteral("speech-bubble"), SnowCanvasTool::SpeechBubble},
        {QStringLiteral("arrow"), SnowCanvasTool::Arrow},
        {QStringLiteral("distance"), SnowCanvasTool::Distance},
        {QStringLiteral("angle"), SnowCanvasTool::Angle},
        {QStringLiteral("bracket"), SnowCanvasTool::Bracket},
        {QStringLiteral("line"), SnowCanvasTool::Line},
        {QStringLiteral("free-draw"), SnowCanvasTool::FreeDraw},
        {QStringLiteral("rectangle-highlight"), SnowCanvasTool::RectangleHighlight},
        {QStringLiteral("pen-highlight"), SnowCanvasTool::PenHighlight},
        {QStringLiteral("spotlight"), SnowCanvasTool::Spotlight},
        {QStringLiteral("magnifier"), SnowCanvasTool::Magnifier},
        {QStringLiteral("rectangle-filter"), SnowCanvasTool::RectangleFilter},
        {QStringLiteral("pen-filter"), SnowCanvasTool::PenFilter},
        {QStringLiteral("text"), SnowCanvasTool::Text},
        {QStringLiteral("serial-number"), SnowCanvasTool::SerialNumber},
        {QStringLiteral("eraser"), SnowCanvasTool::Eraser},
        {QStringLiteral("watermark"), SnowCanvasTool::Watermark},
    };
    for (const QString& toolId : toolIds) {
        const auto it = toolsById.constFind(toolId);
        if (it != toolsById.cend()) {
            tools.insert(*it);
            if (*it == SnowCanvasTool::RectangleFilter)
                tools.insert(SnowCanvasTool::SmartEraser);
        }
    }
    return tools;
}
inline QSet<SnowCanvasTool> screenshotQuickSelectionDisabledTools(const QStringList& toolIds) {
    return screenshotDrawingTools(toolIds);
}
} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTDEFAULTSTYLES_H
