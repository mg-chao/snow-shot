#ifndef SNOW_SHOT_APP_MCP_MCPSTYLEPATCH_H
#define SNOW_SHOT_APP_MCP_MCPSTYLEPATCH_H
#include "snow_shot/presentation/screenshotcanvastoolmapping.h"
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QColor>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <type_traits>
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_export_types.h"

namespace snow_shot::app::mcp {
// Capture image geometry once per annotation. Rendering scale and monitor DPI are independent.
template <typename Source = CanvasExportSource>
inline QSizeF mcpDistancePixelScale(const QList<Source>& sources, const QRectF& selection) {
    QSizeF result(1.0, 1.0);
    bool found = false;
    for (const auto& source : sources) {
        if (source.image.isNull() || source.canvasRect.isEmpty() ||
            !source.canvasRect.intersects(selection))
            continue;
        const QSizeF scale(source.image.width() / source.canvasRect.width(),
                           source.image.height() / source.canvasRect.height());
        if (!std::isfinite(scale.width()) || !std::isfinite(scale.height()) || scale.width() <= 0 ||
            scale.height() <= 0)
            continue;
        if (!found) {
            result = scale;
            found = true;
        } else {
            result.setWidth(std::max(result.width(), scale.width()));
            result.setHeight(std::max(result.height(), scale.height()));
        }
    }
    return result;
}

inline QJsonObject mcpDistanceAnnotationsWithPixelScale(QJsonObject payload, const QSizeF& scale) {
    QJsonArray operations = payload.value(QStringLiteral("operations")).toArray();
    for (qsizetype index = 0; index < operations.size(); ++index) {
        QJsonObject operation = operations.at(index).toObject();
        if (operation.value(QStringLiteral("type")) != QStringLiteral("distance"))
            continue;
        operation.insert(QStringLiteral("pixel_scale"), QJsonArray{scale.width(), scale.height()});
        operations[index] = operation;
    }
    payload.insert(QStringLiteral("operations"), operations);
    return payload;
}

inline const QHash<QString, SnowCanvasTool>& mcpCanvasTools() {
    static const auto tools = [] {
        QHash<QString, SnowCanvasTool> result;
        for (const auto& tool : snow_shot::presentation::screenshotCanvasActiveTools)
            result.insert(tool.automationId, tool.canvasTool);
        return result;
    }();
    return tools;
}
template <class Commands, class Canvas>
inline bool mcpStylePatch(Commands& commands, Canvas& canvas, const QJsonObject& params) {
    const auto target = params.value(QStringLiteral("target")).toString();
    const auto patch = params.value(QStringLiteral("style")).toObject();
    if (patch.isEmpty())
        return false;
    const QStringList units =
        target == QStringLiteral("angle")
            ? QStringList{QStringLiteral("degrees"), QStringLiteral("radians")}
            : QStringList{QStringLiteral("px"), QStringLiteral("cm"), QStringLiteral("m"),
                          QStringLiteral("km"), QStringLiteral("mm"), QStringLiteral("pt"),
                          QStringLiteral("in"), QStringLiteral("ft"), QStringLiteral("um")};
    QStringList shapes{QStringLiteral("rectangle"), QStringLiteral("ellipse"),
                       QStringLiteral("diamond")};
    if (target == QStringLiteral("speech_bubble"))
        shapes.append(QStringLiteral("thought_bubble"));
    const QHash<QString, QStringList> enums{
        {QStringLiteral("unit"), units},
        {QStringLiteral("symbol_type"),
         {QStringLiteral("bracket"), QStringLiteral("check_mark"), QStringLiteral("cross")}},
        {QStringLiteral("angle_type"), {QStringLiteral("directed"), QStringLiteral("interior")}},
        {QStringLiteral("connection_type"),
         {QStringLiteral("none"), QStringLiteral("leader_line"), QStringLiteral("gradient")}},
        {QStringLiteral("shape"), shapes},
        {QStringLiteral("fill_style"),
         {QStringLiteral("line"), QStringLiteral("cross_line"), QStringLiteral("solid"),
          QStringLiteral("border")}},
        {QStringLiteral("stroke_style"),
         {QStringLiteral("solid"), QStringLiteral("dashed"), QStringLiteral("dotted")}},
        {QStringLiteral("stroke_rendering_style"),
         {QStringLiteral("architect"), QStringLiteral("artist"), QStringLiteral("cartoonist")}},
        {QStringLiteral("arrow_type"),
         {QStringLiteral("straight"), QStringLiteral("curve"), QStringLiteral("elbow")}},
        {QStringLiteral("arrow_shaft_type"), {QStringLiteral("plain"), QStringLiteral("tapered")}},
        {QStringLiteral("horizontal_align"),
         {QStringLiteral("left"), QStringLiteral("center"), QStringLiteral("right")}},
        {QStringLiteral("vertical_align"),
         {QStringLiteral("top"), QStringLiteral("center"), QStringLiteral("bottom")}},
        {QStringLiteral("numeric_type"),
         {QStringLiteral("arabic"), QStringLiteral("roman"), QStringLiteral("lowercase_letters"),
          QStringLiteral("uppercase_letters"), QStringLiteral("chinese")}},
        {QStringLiteral("serial_type"),
         {QStringLiteral("outlined_circle"), QStringLiteral("solid_circle"),
          QStringLiteral("outlined_square"), QStringLiteral("solid_square"),
          QStringLiteral("circle")}},
        {QStringLiteral("filter"),
         {QStringLiteral("mosaic"), QStringLiteral("gaussian_blur"), QStringLiteral("grayscale"),
          QStringLiteral("inversion"), QStringLiteral("emboss"), QStringLiteral("smart_erase"),
          QStringLiteral("brightness")}},
        {QStringLiteral("start_arrowhead"),
         {QStringLiteral("none"), QStringLiteral("arrow"), QStringLiteral("bar"),
          QStringLiteral("dot"), QStringLiteral("circle"), QStringLiteral("circle_outline"),
          QStringLiteral("triangle"), QStringLiteral("triangle_outline"), QStringLiteral("diamond"),
          QStringLiteral("diamond_outline"), QStringLiteral("crowfoot_one"),
          QStringLiteral("crowfoot_many"), QStringLiteral("crowfoot_one_or_many"),
          QStringLiteral("indented_triangle")}}};
    const QStringList colors{QStringLiteral("arrow_outline_color"), QStringLiteral("stroke"),
                             QStringLiteral("fill"), QStringLiteral("color")};
    const QStringList textFields{QStringLiteral("text"), QStringLiteral("font_family")};
    const QStringList numbers{QStringLiteral("symbol_width"),
                              QStringLiteral("arrow_outline_width"),
                              QStringLiteral("stroke_width"),
                              QStringLiteral("font_size"),
                              QStringLiteral("opacity"),
                              QStringLiteral("corner_radius"),
                              QStringLiteral("strength"),
                              QStringLiteral("angle"),
                              QStringLiteral("gap"),
                              QStringLiteral("arrow_ratio"),
                              QStringLiteral("number"),
                              QStringLiteral("factor"),
                              QStringLiteral("decimal_places"),
                              QStringLiteral("endpoint_scale")};
    QStringList allowed;
    if (target == QStringLiteral("text"))
        allowed = {QStringLiteral("color"),
                   QStringLiteral("font_size"),
                   QStringLiteral("font_family"),
                   QStringLiteral("opacity"),
                   QStringLiteral("fill"),
                   QStringLiteral("stroke"),
                   QStringLiteral("stroke_width"),
                   QStringLiteral("fill_style"),
                   QStringLiteral("corner_radius"),
                   QStringLiteral("corner_radii"),
                   QStringLiteral("horizontal_align"),
                   QStringLiteral("vertical_align")};
    else if (target == QStringLiteral("serial_number"))
        allowed = {QStringLiteral("color"),       QStringLiteral("font_size"),
                   QStringLiteral("font_family"), QStringLiteral("opacity"),
                   QStringLiteral("fill"),        QStringLiteral("stroke_width"),
                   QStringLiteral("fill_style"),  QStringLiteral("stroke_style"),
                   QStringLiteral("serial_type"), QStringLiteral("numeric_type"),
                   QStringLiteral("number")};
    else if (target == QStringLiteral("watermark"))
        allowed = {QStringLiteral("color"),       QStringLiteral("font_size"),
                   QStringLiteral("font_family"), QStringLiteral("opacity"),
                   QStringLiteral("text"),        QStringLiteral("angle"),
                   QStringLiteral("gap")};
    else if (target == QStringLiteral("spotlight"))
        allowed = {QStringLiteral("color"), QStringLiteral("opacity")};
    else if (target == QStringLiteral("brush_eraser"))
        allowed = {QStringLiteral("stroke_width")};
    else if (target == QStringLiteral("rectangle_filter") || target == QStringLiteral("pen_filter"))
        allowed = {QStringLiteral("filter"), QStringLiteral("strength"), QStringLiteral("opacity"),
                   QStringLiteral("stroke_width")};
    else if (target == QStringLiteral("rectangle") || target == QStringLiteral("speech_bubble"))
        allowed = {QStringLiteral("fill"),          QStringLiteral("stroke"),
                   QStringLiteral("stroke_width"),  QStringLiteral("fill_style"),
                   QStringLiteral("stroke_style"),  QStringLiteral("shape"),
                   QStringLiteral("corner_radius"), QStringLiteral("corner_radii")};
    else if (target == QStringLiteral("distance"))
        allowed = {QStringLiteral("stroke"),         QStringLiteral("stroke_width"),
                   QStringLiteral("factor"),         QStringLiteral("unit"),
                   QStringLiteral("decimal_places"), QStringLiteral("endpoint_scale"),
                   QStringLiteral("endpoint_style")};
    else if (target == QStringLiteral("bracket"))
        allowed = {QStringLiteral("symbol_width"), QStringLiteral("symbol_type"),
                   QStringLiteral("stroke"), QStringLiteral("stroke_width")};
    else if (target == QStringLiteral("angle"))
        allowed = {QStringLiteral("stroke"), QStringLiteral("stroke_width"), QStringLiteral("unit"),
                   QStringLiteral("decimal_places"), QStringLiteral("angle_type")};
    else if (target == QStringLiteral("magnifier"))
        allowed = {QStringLiteral("shape"),
                   QStringLiteral("stroke"),
                   QStringLiteral("stroke_width"),
                   QStringLiteral("factor"),
                   QStringLiteral("connection_type"),
                   QStringLiteral("source_outline"),
                   QStringLiteral("sharp_magnification"),
                   QStringLiteral("leader_arrowhead"),
                   QStringLiteral("arrow_ratio"),
                   QStringLiteral("corner_radius"),
                   QStringLiteral("corner_radii")};
    else if (target == QStringLiteral("arrow"))
        allowed = {QStringLiteral("stroke"),
                   QStringLiteral("stroke_width"),
                   QStringLiteral("stroke_style"),
                   QStringLiteral("start_arrowhead"),
                   QStringLiteral("end_arrowhead"),
                   QStringLiteral("arrow_type"),
                   QStringLiteral("arrow_shaft_type"),
                   QStringLiteral("arrow_ratio"),
                   QStringLiteral("arrow_outline_color"),
                   QStringLiteral("arrow_outline_width")};
    else if (target == QStringLiteral("line") || target == QStringLiteral("freehand")) {
        allowed = {QStringLiteral("fill"),         QStringLiteral("stroke"),
                   QStringLiteral("stroke_width"), QStringLiteral("fill_style"),
                   QStringLiteral("stroke_style"), QStringLiteral("opacity")};
        if (target == QStringLiteral("line"))
            allowed.append(QStringLiteral("arrow_type"));
    } else if (target == QStringLiteral("rectangle_highlight"))
        allowed = {QStringLiteral("fill"), QStringLiteral("stroke"),
                   QStringLiteral("stroke_width")};
    else if (target == QStringLiteral("pen_highlight"))
        allowed = {QStringLiteral("stroke"), QStringLiteral("stroke_width")};
    else
        return false;
    if (target == QStringLiteral("rectangle") || target == QStringLiteral("speech_bubble") ||
        target == QStringLiteral("arrow") || target == QStringLiteral("line") ||
        target == QStringLiteral("serial_number")) {
        allowed.append(QStringLiteral("stroke_rendering_style"));
    }
    if (patch.contains(QStringLiteral("corner_radius")) &&
        patch.contains(QStringLiteral("corner_radii")))
        return false;
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        if (!allowed.contains(it.key()))
            return false;
        if (colors.contains(it.key())) {
            const auto array = it->toArray();
            if (array.size() != 4)
                return false;
            for (auto v : array)
                if (!v.isDouble() || v.toDouble() < 0 || v.toDouble() > 255 ||
                    std::floor(v.toDouble()) != v.toDouble())
                    return false;
        } else if (it.key() == QStringLiteral("corner_radii")) {
            const auto radii = it->toArray();
            if (radii.size() != 4)
                return false;
            for (const auto radius : radii)
                if (!radius.isDouble() || !std::isfinite(radius.toDouble()) ||
                    radius.toDouble() < 0 || radius.toDouble() > 8192)
                    return false;
        } else if (it.key() == QStringLiteral("source_outline") ||
                   it.key() == QStringLiteral("sharp_magnification")) {
            if (!it->isBool())
                return false;
        } else if (textFields.contains(it.key())) {
            if (!it->isString() || it->toString().toUtf8().size() > 65536)
                return false;
        } else if (numbers.contains(it.key())) {
            const auto value = it->toDouble(-1);
            const double maximum =
                it.key() == QStringLiteral("opacity") || it.key() == QStringLiteral("strength") ? 1
                : it.key() == QStringLiteral("number") ? 9007199254740991.0
                                                       : 8192;
            if (!it->isDouble() || !std::isfinite(value) || value > maximum ||
                value < (it.key() == QStringLiteral("angle") ? -360 : 0))
                return false;
            if (it.key() == QStringLiteral("symbol_width") && (value < 6 || value > 512))
                return false;
            if (it.key() == QStringLiteral("arrow_outline_width") && value > 72)
                return false;
            if (it.key() == QStringLiteral("number") && std::floor(value) != value)
                return false;
            if ((it.key() == QStringLiteral("arrow_ratio") ||
                 it.key() == QStringLiteral("endpoint_scale")) &&
                (value < 0.5 || value > 3))
                return false;
            if (it.key() == QStringLiteral("factor") && (value < 0.01 || value > 1000))
                return false;
            if (target == QStringLiteral("magnifier") &&
                ((it.key() == QStringLiteral("factor") && (value < 1 || value > 10)) ||
                 (it.key() == QStringLiteral("stroke_width") && value > 72)))
                return false;
            if (it.key() == QStringLiteral("decimal_places") &&
                (value > 3 || std::floor(value) != value))
                return false;
            if ((target == QStringLiteral("distance") || target == QStringLiteral("bracket") ||
                 target == QStringLiteral("angle")) &&
                it.key() == QStringLiteral("stroke_width") && (value < 1 || value > 72))
                return false;
        } else {
            const auto key = (it.key() == QStringLiteral("end_arrowhead") ||
                              it.key() == QStringLiteral("endpoint_style") ||
                              it.key() == QStringLiteral("leader_arrowhead"))
                                 ? QStringLiteral("start_arrowhead")
                                 : it.key();
            if (!enums.value(key).contains(it->toString()))
                return false;
        }
    }
    const auto color = [&](const char* name, QColor fallback) {
        const auto v = patch.value(QLatin1String(name));
        if (v.isUndefined())
            return fallback;
        const auto c = v.toArray();
        return QColor(c[0].toInt(), c[1].toInt(), c[2].toInt(), c[3].toInt());
    };
    const auto number = [&](const char* name, double fallback) {
        return patch.value(QLatin1String(name)).toDouble(fallback);
    };
    const auto enumeration = [&](const char* name, int fallback) {
        const auto value = patch.value(QLatin1String(name));
        const auto key = (QString::fromLatin1(name) == QStringLiteral("end_arrowhead") ||
                          QString::fromLatin1(name) == QStringLiteral("endpoint_style") ||
                          QString::fromLatin1(name) == QStringLiteral("leader_arrowhead"))
                             ? QStringLiteral("start_arrowhead")
                             : QString::fromLatin1(name);
        return value.isUndefined() ? fallback : enums.value(key).indexOf(value.toString());
    };
    const auto state = canvas.canvasStyleToolbarState();
    const auto dispatch = [](auto&& operation) {
        if constexpr (std::is_void_v<decltype(operation())>) {
            operation();
            return true;
        } else {
            return operation();
        }
    };
    const auto cornerRadii = [&](SnowCanvasCornerRadii fallback) {
        if (patch.contains(QStringLiteral("corner_radius"))) {
            const auto r = number("corner_radius", 0);
            return SnowCanvasCornerRadii{r, r, r, r};
        }
        if (patch.contains(QStringLiteral("corner_radii"))) {
            const auto radii = patch.value(QStringLiteral("corner_radii")).toArray();
            return SnowCanvasCornerRadii{radii[0].toDouble(), radii[1].toDouble(),
                                         radii[2].toDouble(), radii[3].toDouble()};
        }
        return fallback;
    };
    if (target == QStringLiteral("magnifier")) {
        auto style = state.magnifierStyle;
        style.cornerRadii = cornerRadii(style.cornerRadii);
        style.shape = static_cast<SnowCanvasRectangleShape>(
            enumeration("shape", static_cast<int>(style.shape)));
        style.stroke = color("stroke", style.stroke);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.factor = number("factor", style.factor);
        style.connectionType = static_cast<SnowCanvasMagnifierConnectionType>(
            enumeration("connection_type", static_cast<int>(style.connectionType)));
        style.sharpMagnification =
            patch.value(QStringLiteral("sharp_magnification")).toBool(style.sharpMagnification);
        style.sourceOutline =
            patch.value(QStringLiteral("source_outline")).toBool(style.sourceOutline);
        style.leaderArrowhead = static_cast<SnowCanvasArrowhead>(
            enumeration("leader_arrowhead", static_cast<int>(style.leaderArrowhead)));
        style.arrowRatio = number("arrow_ratio", style.arrowRatio);
        const QHash<QString, quint32> properties{
            {QStringLiteral("shape"), SnowCanvasMagnifierStylePropertyShape},
            {QStringLiteral("stroke"), SnowCanvasMagnifierStylePropertyStrokeColor},
            {QStringLiteral("stroke_width"), SnowCanvasMagnifierStylePropertyStrokeWidth},
            {QStringLiteral("factor"), SnowCanvasMagnifierStylePropertyFactor},
            {QStringLiteral("connection_type"), SnowCanvasMagnifierStylePropertyConnectionType},
            {QStringLiteral("source_outline"), SnowCanvasMagnifierStylePropertySourceOutline},
            {QStringLiteral("sharp_magnification"),
             SnowCanvasMagnifierStylePropertySharpMagnification},
            {QStringLiteral("leader_arrowhead"), SnowCanvasMagnifierStylePropertyLeaderArrowhead},
            {QStringLiteral("arrow_ratio"), SnowCanvasMagnifierStylePropertyArrowRatio}};
        const quint32 cornerProperties = patch.contains(QStringLiteral("corner_radius")) ||
                                                 patch.contains(QStringLiteral("corner_radii"))
                                             ? SnowCanvasMagnifierStylePropertyCornerRadius
                                             : 0;
        quint32 flags = cornerProperties;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        const bool creationDefaults =
            state.source != SnowCanvasStyleToolbarSource::SelectedMagnifier;
        const auto editTarget = creationDefaults ? SnowCanvasStyleEditTarget::Creation
                                                 : SnowCanvasStyleEditTarget::Selection;
        if constexpr (requires {
                          canvas.commitStyleEdit(SnowCanvasMagnifierEdit{style, flags, editTarget});
                      })
            return canvas.commitStyleEdit(SnowCanvasMagnifierEdit{style, flags, editTarget});
        else
            return canvas.setMagnifierStyleFromToolbar(style, flags, creationDefaults);
    } else if (target == QStringLiteral("bracket")) {
        auto style = state.bracketStyle;
        style.symbolWidth = number("symbol_width", style.symbolWidth);
        style.symbolType = static_cast<SnowCanvasSymbolType>(
            enumeration("symbol_type", static_cast<int>(style.symbolType)));
        style.stroke = color("stroke", style.stroke);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        const quint32 flags = (patch.contains(QStringLiteral("stroke")) ? 1u : 0u) |
                              (patch.contains(QStringLiteral("stroke_width")) ? 2u : 0u) |
                              (patch.contains(QStringLiteral("symbol_type")) ? 4u : 0u) |
                              (patch.contains(QStringLiteral("symbol_width")) ? 8u : 0u);
        const auto editTarget = state.source == SnowCanvasStyleToolbarSource::SelectedBracket
                                    ? SnowCanvasStyleEditTarget::Selection
                                    : SnowCanvasStyleEditTarget::Creation;
        if constexpr (requires {
                          canvas.commitStyleEdit(
                              SnowCanvasBracketStyleEdit{style, flags, editTarget});
                      })
            return canvas.commitStyleEdit(SnowCanvasBracketStyleEdit{style, flags, editTarget});
        else
            return canvas.setBracketStyleFromToolbar(style, flags);
    } else if (target == QStringLiteral("angle")) {
        auto style = state.angleStyle;
        style.angleType = static_cast<SnowCanvasAngleType>(
            enumeration("angle_type", static_cast<int>(style.angleType)));
        style.stroke = color("stroke", style.stroke);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.unit =
            static_cast<SnowCanvasAngleUnit>(enumeration("unit", static_cast<int>(style.unit)));
        style.decimalPlaces = static_cast<quint32>(number("decimal_places", style.decimalPlaces));
        const QHash<QString, quint32> properties{
            {QStringLiteral("stroke"), static_cast<quint32>(SnowCanvasAngleStyleProperty::Stroke)},
            {QStringLiteral("stroke_width"),
             static_cast<quint32>(SnowCanvasAngleStyleProperty::StrokeWidth)},
            {QStringLiteral("unit"), static_cast<quint32>(SnowCanvasAngleStyleProperty::Unit)},
            {QStringLiteral("angle_type"),
             static_cast<quint32>(SnowCanvasAngleStyleProperty::Type)},
            {QStringLiteral("decimal_places"),
             static_cast<quint32>(SnowCanvasAngleStyleProperty::DecimalPlaces)}};
        quint32 flags = 0;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        const auto editTarget = state.source == SnowCanvasStyleToolbarSource::SelectedAngle
                                    ? SnowCanvasStyleEditTarget::Selection
                                    : SnowCanvasStyleEditTarget::Creation;
        if constexpr (requires {
                          canvas.commitStyleEdit(
                              SnowCanvasAngleStyleEdit{style, flags, editTarget});
                      })
            return canvas.commitStyleEdit(SnowCanvasAngleStyleEdit{style, flags, editTarget});
        else
            return canvas.setAngleStyleFromToolbar(style, flags);
    } else if (target == QStringLiteral("distance")) {
        auto style = state.distanceStyle;
        style.stroke = color("stroke", style.stroke);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.factor = number("factor", style.factor);
        style.unit =
            static_cast<SnowCanvasDistanceUnit>(enumeration("unit", static_cast<int>(style.unit)));
        style.decimalPlaces = static_cast<int>(number("decimal_places", style.decimalPlaces));
        style.endpointScale = number("endpoint_scale", style.endpointScale);
        style.endpointStyle = static_cast<SnowCanvasArrowhead>(
            enumeration("endpoint_style", static_cast<int>(style.endpointStyle)));
        const QHash<QString, quint32> properties{
            {QStringLiteral("stroke"), SnowCanvasDistanceStylePropertyStrokeColor},
            {QStringLiteral("stroke_width"), SnowCanvasDistanceStylePropertyStrokeWidth},
            {QStringLiteral("factor"), SnowCanvasDistanceStylePropertyFactor},
            {QStringLiteral("unit"), SnowCanvasDistanceStylePropertyUnit},
            {QStringLiteral("decimal_places"), SnowCanvasDistanceStylePropertyDecimalPlaces},
            {QStringLiteral("endpoint_scale"), SnowCanvasDistanceStylePropertyEndpointScale},
            {QStringLiteral("endpoint_style"), SnowCanvasDistanceStylePropertyEndpointStyle}};
        quint32 flags = 0;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        if constexpr (requires { canvas.commitStyleEdit(SnowCanvasDistanceEdit{style, flags}); })
            return canvas.commitStyleEdit(SnowCanvasDistanceEdit{style, flags});
        else
            return canvas.setDistanceStyleFromToolbar(style, flags);
    } else if (target == QStringLiteral("brush_eraser")) {
        SnowCanvasBrushEraserStyle style{
            number("stroke_width", state.brushEraserStyle.strokeWidth)};
        if (style.strokeWidth < 1.0 || style.strokeWidth > 72.0)
            return false;
        if constexpr (requires { canvas.setCanvasBrushEraserCreationStyle(style); })
            return canvas.setCanvasBrushEraserCreationStyle(style);
        else
            return canvas.setBrushEraserCreationStyle(style);
    } else if (target == QStringLiteral("watermark")) {
        auto style = canvas.canvasWatermarkConfig();
        style.color = color("color", style.color);
        style.fontSize = number("font_size", style.fontSize);
        style.opacity = number("opacity", style.opacity);
        style.angle = number("angle", style.angle);
        style.gap = number("gap", style.gap);
        if (patch.contains(QStringLiteral("text"))) {
            style.text = patch.value(QStringLiteral("text")).toString();
            style.templateValue = style.text;
        }
        if (patch.contains(QStringLiteral("font_family")))
            style.fontFamily = patch.value(QStringLiteral("font_family")).toString();
        return dispatch([&] { return commands.setWatermarkConfigFromToolbar(style); });
    } else if (target == QStringLiteral("spotlight")) {
        auto style = canvas.canvasSpotlightConfig();
        style.color = color("color", style.color);
        style.opacity = number("opacity", style.opacity);
        return dispatch([&] { return commands.setSpotlightConfigFromToolbar(style); });
    } else if (target == QStringLiteral("text")) {
        auto style = state.textStyle;
        style.color = color("color", style.color);
        style.fill = color("fill", style.fill);
        style.stroke = color("stroke", style.stroke);
        style.fontSize = number("font_size", style.fontSize);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.opacity = number("opacity", style.opacity);
        if (patch.contains(QStringLiteral("font_family")))
            style.fontFamily = patch.value(QStringLiteral("font_family")).toString();
        style.cornerRadii = cornerRadii(style.cornerRadii);
        style.horizontalAlign = static_cast<SnowCanvasTextHorizontalAlign>(
            enumeration("horizontal_align", static_cast<int>(style.horizontalAlign)));
        style.verticalAlign = static_cast<SnowCanvasTextVerticalAlign>(
            enumeration("vertical_align", static_cast<int>(style.verticalAlign)));
        style.fillStyle = static_cast<SnowCanvasFillStyle>(
            enumeration("fill_style", static_cast<int>(style.fillStyle)));
        const QHash<QString, quint32> properties{
            {QStringLiteral("color"), SnowCanvasTextStyleMixedColor},
            {QStringLiteral("font_size"), SnowCanvasTextStyleMixedFontSize},
            {QStringLiteral("font_family"), SnowCanvasTextStyleMixedFontFamily},
            {QStringLiteral("fill"), SnowCanvasTextStyleMixedFill},
            {QStringLiteral("fill_style"), SnowCanvasTextStyleMixedFillStyle},
            {QStringLiteral("stroke"), SnowCanvasTextStyleMixedStroke},
            {QStringLiteral("stroke_width"), SnowCanvasTextStyleMixedStrokeWidth},
            {QStringLiteral("corner_radius"), SnowCanvasTextStyleMixedCornerRadii},
            {QStringLiteral("corner_radii"), SnowCanvasTextStyleMixedCornerRadii},
            {QStringLiteral("horizontal_align"), SnowCanvasTextStyleMixedHorizontalAlign},
            {QStringLiteral("vertical_align"), SnowCanvasTextStyleMixedVerticalAlign},
            {QStringLiteral("opacity"), SnowCanvasTextStyleMixedOpacity}};
        quint32 flags = 0;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        return dispatch([&] { return commands.setTextStyleFromToolbar(style, flags); });
    } else if (target == QStringLiteral("serial_number")) {
        auto style = state.serialNumberStyle;
        if (patch.contains(QStringLiteral("number")))
            style.number = patch.value(QStringLiteral("number")).toInteger();
        style.numericType = static_cast<SnowCanvasSerialNumberNumericType>(
            enumeration("numeric_type", static_cast<int>(style.numericType)));
        style.type = static_cast<SnowCanvasSerialNumberType>(
            enumeration("serial_type", static_cast<int>(style.type)));
        style.color = color("color", style.color);
        style.fill = color("fill", style.fill);
        style.fontSize = number("font_size", style.fontSize);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.opacity = number("opacity", style.opacity);
        if (patch.contains(QStringLiteral("font_family")))
            style.fontFamily = patch.value(QStringLiteral("font_family")).toString();
        style.fillStyle = static_cast<SnowCanvasFillStyle>(
            enumeration("fill_style", static_cast<int>(style.fillStyle)));
        style.strokeStyle = static_cast<SnowCanvasStrokeStyle>(
            enumeration("stroke_style", static_cast<int>(style.strokeStyle)));
        style.strokeRenderingStyle = static_cast<SnowCanvasStrokeRenderingStyle>(
            enumeration("stroke_rendering_style", static_cast<int>(style.strokeRenderingStyle)));
        const QHash<QString, quint32> properties{
            {QStringLiteral("number"), SnowCanvasSerialNumberStyleMixedNumber},
            {QStringLiteral("serial_type"), SnowCanvasSerialNumberStyleMixedType},
            {QStringLiteral("numeric_type"), SnowCanvasSerialNumberStyleMixedNumericType},
            {QStringLiteral("color"), SnowCanvasSerialNumberStyleMixedColor},
            {QStringLiteral("fill"), SnowCanvasSerialNumberStyleMixedFill},
            {QStringLiteral("fill_style"), SnowCanvasSerialNumberStyleMixedFillStyle},
            {QStringLiteral("font_size"), SnowCanvasSerialNumberStyleMixedFontSize},
            {QStringLiteral("font_family"), SnowCanvasSerialNumberStyleMixedFontFamily},
            {QStringLiteral("stroke_width"), SnowCanvasSerialNumberStyleMixedStrokeWidth},
            {QStringLiteral("stroke_style"), SnowCanvasSerialNumberStyleMixedStrokeStyle},
            {QStringLiteral("stroke_rendering_style"),
             SnowCanvasSerialNumberStyleMixedStrokeRenderingStyle},
            {QStringLiteral("opacity"), SnowCanvasSerialNumberStyleMixedOpacity}};
        quint32 flags = 0;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        if constexpr (requires { canvas.applyStyleEdit(SnowCanvasSerialNumberEdit{style, flags}); })
            return canvas.applyStyleEdit(SnowCanvasSerialNumberEdit{style, flags});
        else if constexpr (requires { commands.setSequenceNumberStyleFromToolbar(style, flags); })
            return dispatch(
                [&] { return commands.setSequenceNumberStyleFromToolbar(style, flags); });
        else
            return dispatch([&] { return commands.setSerialNumberStyleFromToolbar(style, flags); });
    } else if (target.endsWith(QStringLiteral("filter"))) {
        auto style = state.filterStyle;
        style.type =
            static_cast<SnowCanvasFilterType>(enumeration("filter", static_cast<int>(style.type)));
        style.strength = number("strength", style.strength);
        style.opacity = number("opacity", style.opacity);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        quint32 flags = 0;
        if (patch.contains(QStringLiteral("filter"))) {
            style.solidFill = false;
            flags |= SnowCanvasFilterStylePropertyType;
        }
        if (patch.contains(QStringLiteral("strength")))
            flags |= SnowCanvasFilterStylePropertyStrength;
        if (patch.contains(QStringLiteral("opacity")))
            flags |= SnowCanvasFilterStylePropertyOpacity;
        if (patch.contains(QStringLiteral("stroke_width")))
            flags |= SnowCanvasFilterStylePropertyStrokeWidth;
        return dispatch([&] { return commands.setFilterStyleFromToolbar(style, flags); });
    } else {
        auto style = state.shapeStyle;
        style.fill = color("fill", style.fill);
        style.stroke = color("stroke", style.stroke);
        style.strokeWidth = number("stroke_width", style.strokeWidth);
        style.opacity = number("opacity", style.opacity);
        style.shape = static_cast<SnowCanvasRectangleShape>(
            enumeration("shape", static_cast<int>(style.shape)));
        if (target == QStringLiteral("rectangle_highlight")) {
            if (style.shape == SnowCanvasRectangleShape::Diamond)
                return false;
            style.highlightShape = style.shape == SnowCanvasRectangleShape::Ellipse
                                       ? SnowCanvasHighlightShape::Ellipse
                                       : SnowCanvasHighlightShape::Rectangle;
        }
        style.fillStyle = static_cast<SnowCanvasFillStyle>(
            enumeration("fill_style", static_cast<int>(style.fillStyle)));
        style.strokeStyle = static_cast<SnowCanvasStrokeStyle>(
            enumeration("stroke_style", static_cast<int>(style.strokeStyle)));
        style.startArrowhead = static_cast<SnowCanvasArrowhead>(
            enumeration("start_arrowhead", static_cast<int>(style.startArrowhead)));
        style.strokeRenderingStyle = static_cast<SnowCanvasStrokeRenderingStyle>(
            enumeration("stroke_rendering_style", static_cast<int>(style.strokeRenderingStyle)));
        style.endArrowhead = static_cast<SnowCanvasArrowhead>(
            enumeration("end_arrowhead", static_cast<int>(style.endArrowhead)));
        style.arrowType = static_cast<SnowCanvasArrowType>(
            enumeration("arrow_type", static_cast<int>(style.arrowType)));
        style.arrowShaftType = static_cast<SnowCanvasArrowShaftType>(
            enumeration("arrow_shaft_type", static_cast<int>(style.arrowShaftType)));
        style.arrowOutlineColor = color("arrow_outline_color", style.arrowOutlineColor);
        style.arrowOutlineWidth = number("arrow_outline_width", style.arrowOutlineWidth);
        style.arrowRatio = number("arrow_ratio", style.arrowRatio);
        style.cornerRadii = cornerRadii(style.cornerRadii);
        const QHash<QString, quint32> properties{
            {QStringLiteral("fill"), SnowCanvasShapeStylePropertyFillColor},
            {QStringLiteral("stroke"), SnowCanvasShapeStylePropertyStrokeColor},
            {QStringLiteral("stroke_width"), SnowCanvasShapeStylePropertyStrokeWidth},
            {QStringLiteral("fill_style"), SnowCanvasShapeStylePropertyFillStyle},
            {QStringLiteral("stroke_style"), SnowCanvasShapeStylePropertyStrokeStyle},
            {QStringLiteral("stroke_rendering_style"),
             SnowCanvasShapeStylePropertyStrokeRenderingStyle},
            {QStringLiteral("opacity"), SnowCanvasShapeStylePropertyOpacity},
            {QStringLiteral("corner_radius"), SnowCanvasShapeStylePropertyCornerRadius},
            {QStringLiteral("corner_radii"), SnowCanvasShapeStylePropertyCornerRadius},
            {QStringLiteral("shape"), SnowCanvasShapeStylePropertyShape},
            {QStringLiteral("start_arrowhead"), SnowCanvasShapeStylePropertyStartArrowhead},
            {QStringLiteral("end_arrowhead"), SnowCanvasShapeStylePropertyEndArrowhead},
            {QStringLiteral("arrow_type"), SnowCanvasShapeStylePropertyArrowType},
            {QStringLiteral("arrow_shaft_type"), SnowCanvasShapeStylePropertyArrowShaftType},
            {QStringLiteral("arrow_outline_color"), SnowCanvasShapeStylePropertyArrowOutlineColor},
            {QStringLiteral("arrow_outline_width"), SnowCanvasShapeStylePropertyArrowOutlineWidth},
            {QStringLiteral("arrow_ratio"), SnowCanvasShapeStylePropertyArrowRatio}};
        quint32 flags = 0;
        for (auto it = patch.begin(); it != patch.end(); ++it)
            flags |= properties.value(it.key());
        const QHash<QString, SnowCanvasShapeKind> kinds{
            {QStringLiteral("rectangle"), SnowCanvasShapeKind::Rectangle},
            {QStringLiteral("speech_bubble"), SnowCanvasShapeKind::SpeechBubble},
            {QStringLiteral("arrow"), SnowCanvasShapeKind::Arrow},
            {QStringLiteral("line"), SnowCanvasShapeKind::Line},
            {QStringLiteral("freehand"), SnowCanvasShapeKind::FreeDraw},
            {QStringLiteral("rectangle_highlight"), SnowCanvasShapeKind::RectangleHighlight},
            {QStringLiteral("pen_highlight"), SnowCanvasShapeKind::PenHighlight},
        };
        if (!kinds.contains(target))
            return false;
        return dispatch(
            [&] { return commands.setShapeStyleFromToolbar(style, flags, kinds.value(target)); });
    }
}
} // namespace snow_shot::app::mcp
#endif
