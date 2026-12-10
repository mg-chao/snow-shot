#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_draw_engine_qt/snow_canvas_overlay_style.h"
#include "snow_canvas_smart_erase.h"
#include "snow_canvas_renderer.h"
#include "snow_canvas_spotlight_renderer.h"
#include "snow_canvas_background_restore.h"

#include "snow_canvas_display_item.h"
#include "snow_canvas_filter_render.h"
#include "snow_canvas_fill_render.h"
#include "snow_canvas_magnifier_renderer.h"
#include "snow_canvas_pen_mask_atlas.h"
#include "snow_canvas_pressure_mask_atlas.h"
#include "snow_canvas_render_diagnostics.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_stroke_rendering.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_text_render.h"
#include "snow_canvas_text_paint_cache.h"
#include "snow_canvas_filter_tile_cache.h"
#include "snow_draw_engine_qt/snow_canvas_custom_renderer.h"

#include <QBrush>
#include <QFont>
#include <QFontMetricsF>
#include <QFontInfo>
#include <QLineF>
#include <QPainter>
#include <QImage>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QString>
#include <QVector>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <new>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace snow_canvas_renderer {
namespace text_layout = snow_canvas_text_layout;
using snow_canvas_render_diagnostics::StageTimer;
namespace {

constexpr double kRadiansToDegrees = 180.0 / 3.14159265358979323846;
thread_local FilterRenderDiagnostics g_filterDiagnostics;

std::uint64_t filterTileHashAppend(std::uint64_t hash, std::uint64_t value) {
    hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    return hash;
}

std::uint64_t filterTileHashDouble(std::uint64_t hash, double value) {
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    return filterTileHashAppend(hash, bits);
}

std::uint64_t magnifierDependencyFingerprint(std::uint64_t hash, const SnowCanvasSceneItem& item) {
    hash = filterTileHashDouble(hash, item.magnifier.source_center_x);
    hash = filterTileHashDouble(hash, item.magnifier.source_center_y);
    hash = filterTileHashDouble(hash, item.magnifier.source_width);
    hash = filterTileHashDouble(hash, item.magnifier.source_height);
    hash = filterTileHashDouble(hash, item.magnifier.magnification_factor);
    hash = filterTileHashAppend(hash, item.magnifier.connection_type);
    hash = filterTileHashAppend(hash, item.magnifier.source_outline);
    hash = filterTileHashAppend(hash, item.magnifier.sharp_magnification);
    const auto color = static_cast<std::uint32_t>(item.stroke.r) |
                       (static_cast<std::uint32_t>(item.stroke.g) << 8) |
                       (static_cast<std::uint32_t>(item.stroke.b) << 16) |
                       (static_cast<std::uint32_t>(item.stroke.a) << 24);
    hash = filterTileHashAppend(hash, color);
    hash = filterTileHashDouble(hash, item.stroke_width);
    hash = filterTileHashAppend(hash, item.rect_shape);
    hash = filterTileHashDouble(hash, item.corner_radii.top_left);
    hash = filterTileHashDouble(hash, item.corner_radii.top_right);
    hash = filterTileHashDouble(hash, item.corner_radii.bottom_right);
    hash = filterTileHashDouble(hash, item.corner_radii.bottom_left);
    hash = filterTileHashAppend(hash, item.arrow_end_head);
    hash = filterTileHashDouble(hash, item.arrow_ratio);
    return hash;
}

std::uint64_t filterDependencyFingerprint(const SnowCanvasSceneItem* items, std::uint32_t end) {
    std::uint64_t hash = 1469598103934665603ULL;
    if (items == nullptr) {
        return hash;
    }
    for (std::uint32_t index = 0; index < end; ++index) {
        const SnowCanvasSceneItem& item = items[index];
        hash = filterTileHashAppend(hash, static_cast<std::uint64_t>(item.kind));
        hash = filterTileHashAppend(hash, item.element_id.index);
        hash = filterTileHashAppend(hash, item.element_id.generation);
        hash = filterTileHashDouble(hash, item.center_x);
        hash = filterTileHashDouble(hash, item.center_y);
        hash = filterTileHashDouble(hash, item.width);
        hash = filterTileHashDouble(hash, item.height);
        hash = filterTileHashDouble(hash, item.rotation);
        hash = filterTileHashDouble(hash, item.opacity);
        hash = filterTileHashAppend(hash, item.penFilterGeometryRevision());
        hash = filterTileHashAppend(hash, item.pathGeometryRevision());
        hash = filterTileHashAppend(hash, item.pressureGeometryRevision());
        hash = filterTileHashAppend(hash, item.stroke_rendering_style);
        hash = filterTileHashAppend(hash, item.stroke_rendering_seed);
        hash = filterTileHashAppend(hash, item.brush_mode);
        hash = filterTileHashAppend(hash, item.filter.filter_type);
        hash = filterTileHashAppend(hash, item.filter.render_phase);
        hash = filterTileHashDouble(hash, item.filter.strength);
        hash = filterTileHashDouble(hash, item.filter.mosaic_block_size);
        hash = filterTileHashDouble(hash, item.filter.blur_sigma);
        hash = filterTileHashDouble(hash, item.filter.sampling_radius);
        if (item.kind == SNOW_SCENE_DISPLAY_ITEM_MAGNIFIER) {
            hash = magnifierDependencyFingerprint(hash, item);
        }
    }
    return hash;
}

std::uint64_t filterTileDprBits(qreal dpr) {
    const double value = static_cast<double>(dpr);
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

struct ArrowRenderProjection {
    snow_canvas_render_geometry::ViewProjection view;
    QColor background;
};

using snow_canvas_render_geometry::alignedRectForBounds;
using snow_canvas_render_geometry::arrowEndpointGeometry;
using snow_canvas_render_geometry::arrowheadAngleDegrees;
using snow_canvas_render_geometry::arrowheadSize;
using snow_canvas_render_geometry::arrowPathForPoints;
using snow_canvas_render_geometry::arrowPathFromCommands;
using snow_canvas_render_geometry::arrowPointsToView;
using snow_canvas_render_geometry::canvasToView;
using snow_canvas_render_geometry::overlayItemBounds;
using snow_canvas_render_geometry::rotatePoint;
using snow_canvas_render_geometry::roundedRectPath;
using snow_canvas_render_geometry::sceneItemBounds;
using snow_canvas_render_geometry::toViewCornerRadii;

std::vector<std::uint64_t>
filterDependencyFingerprintsForRegion(const SnowCanvasSceneItem* items,
                                      const SceneExecutionPlan& plan,
                                      const SceneDisplayInfo& displayInfo, const QRectF& bounds) {
    std::vector<std::uint64_t> fingerprints;
    fingerprints.reserve(plan.passes.size());
    std::uint64_t hash = 1469598103934665603ULL;
    std::uint32_t index = 0;
    for (const auto& pass : plan.passes) {
        for (; items != nullptr && index < pass.start; ++index) {
            ++g_filterDiagnostics.dependencyItemVisits;
            const auto& item = items[index];
            if (!sceneItemBounds(displayInfo, item).intersects(bounds)) {
                continue;
            }
            hash = filterTileHashAppend(hash, index);
            hash = filterTileHashAppend(hash, static_cast<std::uint64_t>(item.kind));
            hash = filterTileHashAppend(hash, item.element_id.index);
            hash = filterTileHashAppend(hash, item.element_id.generation);
            hash = filterTileHashDouble(hash, item.center_x);
            hash = filterTileHashDouble(hash, item.center_y);
            hash = filterTileHashDouble(hash, item.width);
            hash = filterTileHashDouble(hash, item.height);
            hash = filterTileHashDouble(hash, item.rotation);
            hash = filterTileHashDouble(hash, item.opacity);
            hash = filterTileHashAppend(hash, item.penFilterGeometryRevision());
            hash = filterTileHashAppend(hash, item.pathGeometryRevision());
            hash = filterTileHashAppend(hash, item.pressureGeometryRevision());
            hash = filterTileHashAppend(hash, item.stroke_rendering_style);
            hash = filterTileHashAppend(hash, item.stroke_rendering_seed);
            hash = filterTileHashAppend(hash, item.brush_mode);
            hash = filterTileHashAppend(hash, item.filter.filter_type);
            hash = filterTileHashAppend(hash, item.filter.render_phase);
            hash = filterTileHashDouble(hash, item.filter.strength);
            hash = filterTileHashDouble(hash, item.filter.mosaic_block_size);
            hash = filterTileHashDouble(hash, item.filter.blur_sigma);
            hash = filterTileHashDouble(hash, item.filter.sampling_radius);
            if (item.kind == SNOW_SCENE_DISPLAY_ITEM_MAGNIFIER)
                hash = magnifierDependencyFingerprint(hash, item);

            const int dependencyPass = plan.passForItem[index];
            if (dependencyPass >= 0) {
                const auto id = plan.passes[static_cast<std::size_t>(dependencyPass)].id;
                hash = filterTileHashAppend(hash, id.index);
                hash = filterTileHashAppend(hash, id.generation);
            }
        }
        fingerprints.push_back(hash);
    }
    return fingerprints;
}

bool isDashedSelectionFrame(SnowOverlayRectKind kind) {
    return kind == SNOW_OVERLAY_RECT_SELECTION_MULTI_FRAME ||
           kind == SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME ||
           kind == SNOW_OVERLAY_RECT_MAGNIFIER_SELECTION_FRAME;
}

std::uint64_t filterSourceContentKey(const SceneRenderRequest& request) {
    const auto contentKey =
        request.filterTileContentKey != 0
            ? request.filterTileContentKey
            : filterDependencyFingerprint(request.sceneItems, request.sceneItemCount);
    return filterTileHashAppend(contentKey, spotlightFingerprint(request));
}

void applyArrowStrokeStyle(QPen& pen, SnowStrokeStyle style) {
    switch (style) {
    case SNOW_STROKE_STYLE_DASHED:
        pen.setStyle(Qt::DashLine);
        break;
    case SNOW_STROKE_STYLE_DOTTED:
        pen.setStyle(Qt::DotLine);
        break;
    case SNOW_STROKE_STYLE_SOLID:
    default:
        pen.setStyle(Qt::SolidLine);
        break;
    }
}

void applyFreeDrawStrokeStyle(QPen& pen, SnowStrokeStyle style) {
    switch (style) {
    case SNOW_STROKE_STYLE_DASHED:
        pen.setStyle(Qt::CustomDashLine);
        pen.setDashPattern({2.0, 2.4});
        break;
    case SNOW_STROKE_STYLE_DOTTED:
        pen.setStyle(Qt::CustomDashLine);
        pen.setDashPattern({0.0001, 1.9999});
        break;
    case SNOW_STROKE_STYLE_SOLID:
    default:
        pen.setStyle(Qt::SolidLine);
        break;
    }
}

void applyStrokeStyle(QPen& pen, SnowStrokeStyle style) {
    switch (style) {
    case SNOW_STROKE_STYLE_DASHED:
        pen.setStyle(Qt::DashLine);
        pen.setCapStyle(Qt::RoundCap);
        break;
    case SNOW_STROKE_STYLE_DOTTED:
        pen.setStyle(Qt::DotLine);
        pen.setCapStyle(Qt::RoundCap);
        break;
    case SNOW_STROKE_STYLE_SOLID:
    default:
        pen.setStyle(Qt::SolidLine);
        pen.setCapStyle(Qt::FlatCap);
        break;
    }
}

QBrush fillBrushForStyle(const SnowColorRgba8& color, SnowFillStyle style) {
    if (!snow_canvas_fill_render::hasVisibleFill(color, style)) {
        return Qt::NoBrush;
    }
    QBrush brush(toQColor(color));
    switch (style) {
    case SNOW_FILL_STYLE_LINE:
        brush.setStyle(Qt::BDiagPattern);
        break;
    case SNOW_FILL_STYLE_CROSS_LINE:
        brush.setStyle(Qt::CrossPattern);
        break;
    case SNOW_FILL_STYLE_SOLID:
    default:
        brush.setStyle(Qt::SolidPattern);
        break;
    }
    return brush;
}

bool serialNumberIsSolid(const SnowSceneDisplayItem& item) {
    return item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE ||
           item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE;
}

bool serialNumberIsSquare(const SnowSceneDisplayItem& item) {
    return item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE ||
           item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE;
}

double linearSrgbChannel(std::uint8_t channel) {
    const double srgb = static_cast<double>(channel) / 255.0;
    return srgb <= 0.04045 ? srgb / 12.92 : std::pow((srgb + 0.055) / 1.055, 2.4);
}

QColor solidSerialNumberTextColor(const SnowColorRgba8& fill) {
    const double luminance = 0.2126 * linearSrgbChannel(fill.r) +
                             0.7152 * linearSrgbChannel(fill.g) +
                             0.0722 * linearSrgbChannel(fill.b);
    constexpr double kBlackAlpha = 224.0 / 255.0;
    const double compositedBlack = (1.0 - kBlackAlpha) * luminance;
    const double whiteContrast = 1.05 / (luminance + 0.05);
    const double blackContrast = (luminance + 0.05) / (compositedBlack + 0.05);
    return whiteContrast >= blackContrast ? QColor(255, 255, 255, 255) : QColor(0, 0, 0, 224);
}

void drawSerialNumberText(QPainter& painter, const SnowSceneDisplayItem& item,
                          const QRectF& localRect, double zoom, double strokeWidth) {
    if (item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_CIRCLE) {
        return;
    }
    if ((!serialNumberIsSolid(item) && item.text_color.a == 0) || item.font_size <= 0.0) {
        return;
    }

    const QString text = item.text_utf8 != nullptr && item.text_utf8_len > 0
                             ? QString::fromUtf8(item.text_utf8, item.text_utf8_len)
                             : QString::number(qMax<std::int64_t>(0, item.serial_number));
    text_layout::SingleLineLayout layout =
        text_layout::createSingleLineLayout(text, painter.font(), item, zoom);
    const QRectF layoutBounds = layout.layoutBounds;
    if (!layoutBounds.isValid() || layoutBounds.isEmpty()) {
        return;
    }
    const QRectF visualBounds = layout.visualBounds;

    constexpr double kTextPaddingPerDiameter = 0.05;
    const double inset = qMax(0.0, strokeWidth) + localRect.width() * kTextPaddingPerDiameter;
    const QRectF contentRect = localRect.adjusted(inset, inset, -inset, -inset);
    if (contentRect.isEmpty()) {
        return;
    }
    const QSizeF contentSize = contentRect.size();
    const double resolvedScale = layout.resolution.scale;
    const double widthScale =
        contentSize.width() > 0.0
            ? contentSize.width() / qMax(1.0, visualBounds.width() * resolvedScale)
            : 1.0;
    const double heightScale =
        contentSize.height() > 0.0
            ? contentSize.height() / qMax(1.0, visualBounds.height() * resolvedScale)
            : 1.0;
    double fitScale = qMin(1.0, qMin(widthScale, heightScale));
    if (!serialNumberIsSquare(item)) {
        // Fit the glyph rectangle inside the padded circle so its corners also
        // stay clear of the border, even for wide numbers or tall fallback glyphs.
        const double diagonal =
            std::hypot(visualBounds.width(), visualBounds.height()) * resolvedScale;
        fitScale = qMin(fitScale, contentSize.width() / qMax(1.0, diagonal));
    }

    painter.save();
    painter.setPen(serialNumberIsSolid(item) ? solidSerialNumberTextColor(item.stroke)
                                             : toQColor(item.text_color));
    painter.setFont(layout.resolution.font);
    painter.translate(localRect.center());
    painter.scale(resolvedScale * fitScale, resolvedScale * fitScale);
    layout.textLayout().draw(&painter, -visualBounds.center());
    painter.restore();
}

ArrowRenderProjection arrowProjectionForScene(const SceneDisplayInfo& displayInfo) {
    return ArrowRenderProjection{
        snow_canvas_render_geometry::sceneProjection(displayInfo),
        toQColor(displayInfo.clear_color),
    };
}

ArrowRenderProjection focusConnectionProjection(const OverlayDisplayInfo& displayInfo) {
    return ArrowRenderProjection{
        snow_canvas_render_geometry::overlayProjection(displayInfo),
        QColor(Qt::white),
    };
}

void drawArrowhead(QPainter& painter, const QVector<QPointF>& points, SnowArrowType arrowType,
                   bool atStart, SnowArrowhead head, SnowStrokeStyle style, double strokeWidth,
                   double zoom, double arrowRatio, const QColor& stroke, const QColor& background) {
    if (head == SNOW_ARROWHEAD_NONE || points.size() < 2) {
        return;
    }

    QPointF endpoint;
    QPointF previous;
    QPointF direction;
    double segmentLength = 0.0;
    if (!arrowEndpointGeometry(points, arrowType, atStart, &endpoint, &previous, &direction,
                               &segmentLength)) {
        return;
    }

    const double ratio = snowCanvasNormalizeArrowRatio(arrowRatio);
    const double size = arrowheadSize(head) * zoom * ratio;
    const double lengthMultiplier =
        (head == SNOW_ARROWHEAD_DIAMOND || head == SNOW_ARROWHEAD_DIAMOND_OUTLINE) ? 0.25 : 0.5;
    const double minSize = qMin(size, segmentLength * lengthMultiplier);
    const QPointF base(endpoint.x() - direction.x() * minSize,
                       endpoint.y() - direction.y() * minSize);
    const double angle = arrowheadAngleDegrees(head) / kRadiansToDegrees;
    const QPointF wing1 = rotatePoint(base, endpoint, -angle);
    const QPointF wing2 = rotatePoint(base, endpoint, angle);

    painter.save();
    QPen pen(stroke, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    applyArrowStrokeStyle(pen, style);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    switch (head) {
    case SNOW_ARROWHEAD_DOT:
    case SNOW_ARROWHEAD_CIRCLE:
    case SNOW_ARROWHEAD_CIRCLE_OUTLINE: {
        const double strokeAdjustment = strokeWidth - 2.0;
        const double diameter = qMin((arrowheadSize(head) * zoom + strokeAdjustment) * ratio,
                                     segmentLength * lengthMultiplier + strokeAdjustment);
        const QRectF rect(endpoint.x() - diameter / 2.0, endpoint.y() - diameter / 2.0, diameter,
                          diameter);
        painter.setBrush((head == SNOW_ARROWHEAD_CIRCLE_OUTLINE) ? QBrush(background)
                                                                 : QBrush(stroke));
        painter.drawEllipse(rect);
        break;
    }
    case SNOW_ARROWHEAD_INDENTED_TRIANGLE:
    case SNOW_ARROWHEAD_TRIANGLE:
    case SNOW_ARROWHEAD_TRIANGLE_OUTLINE: {
        QPainterPath path;
        path.moveTo(endpoint);
        path.lineTo(wing1);
        if (head == SNOW_ARROWHEAD_INDENTED_TRIANGLE) {
            const QPointF midpoint = (wing1 + wing2) * 0.5;
            path.lineTo(midpoint + (endpoint - midpoint) * 0.25);
        }
        path.lineTo(wing2);
        path.closeSubpath();
        painter.setBrush((head == SNOW_ARROWHEAD_TRIANGLE_OUTLINE) ? QBrush(background)
                                                                   : QBrush(stroke));
        painter.drawPath(path);
        break;
    }
    case SNOW_ARROWHEAD_DIAMOND:
    case SNOW_ARROWHEAD_DIAMOND_OUTLINE: {
        const QPointF opposite(endpoint.x() - direction.x() * minSize * 2.0,
                               endpoint.y() - direction.y() * minSize * 2.0);
        QPainterPath path;
        path.moveTo(endpoint);
        path.lineTo(wing1);
        path.lineTo(opposite);
        path.lineTo(wing2);
        path.closeSubpath();
        painter.setBrush((head == SNOW_ARROWHEAD_DIAMOND_OUTLINE) ? QBrush(background)
                                                                  : QBrush(stroke));
        painter.drawPath(path);
        break;
    }
    case SNOW_ARROWHEAD_CROWFOOT_ONE: {
        painter.drawLine(wing1, wing2);
        break;
    }
    case SNOW_ARROWHEAD_CROWFOOT_MANY:
    case SNOW_ARROWHEAD_CROWFOOT_ONE_OR_MANY: {
        const QPointF crowWing1 = rotatePoint(endpoint, base, -angle);
        const QPointF crowWing2 = rotatePoint(endpoint, base, angle);
        painter.drawLine(crowWing1, base);
        painter.drawLine(crowWing2, base);
        if (head == SNOW_ARROWHEAD_CROWFOOT_ONE_OR_MANY) {
            painter.drawLine(wing1, wing2);
        }
        break;
    }
    case SNOW_ARROWHEAD_ARROW:
    case SNOW_ARROWHEAD_BAR:
    default:
        painter.drawLine(wing1, endpoint);
        painter.drawLine(wing2, endpoint);
        break;
    }

    painter.restore();
}

void applyArrowheadDashMode(QPen& pen, SnowArrowheadDashMode dashMode,
                            SnowStrokeStyle inheritedStyle) {
    switch (dashMode) {
    case SNOW_ARROWHEAD_DASH_SOLID:
        pen.setStyle(Qt::SolidLine);
        break;
    case SNOW_ARROWHEAD_DASH_DOTTED_CAP:
        pen.setStyle(Qt::DotLine);
        break;
    case SNOW_ARROWHEAD_DASH_INHERIT:
    default:
        applyArrowStrokeStyle(pen, inheritedStyle);
        break;
    }
}

QPointF arrowheadPointToView(const snow_canvas_render_geometry::ViewProjection& projection,
                             const SnowArrowPoint& point) {
    return canvasToView(projection, point.x, point.y);
}

void drawArrowheadPrimitive(QPainter& painter, const ArrowRenderProjection& projection,
                            const SnowArrowheadPrimitive& primitive, SnowStrokeStyle inheritedStyle,
                            const QColor& stroke, double strokeWidth) {
    if (!stroke.isValid() || stroke.alpha() == 0 || strokeWidth <= 0.0) {
        return;
    }

    QPen pen(stroke, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    applyArrowheadDashMode(pen, primitive.dash_mode, inheritedStyle);

    painter.save();
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    switch (primitive.kind) {
    case SNOW_ARROWHEAD_PRIMITIVE_LINE: {
        if (primitive.point_count < 2) {
            break;
        }
        painter.drawLine(arrowheadPointToView(projection.view, primitive.points[0]),
                         arrowheadPointToView(projection.view, primitive.points[1]));
        break;
    }
    case SNOW_ARROWHEAD_PRIMITIVE_POLYGON: {
        const std::uint32_t pointCount =
            qMin<std::uint32_t>(primitive.point_count, SNOW_ARROWHEAD_PRIMITIVE_POINT_CAPACITY);
        if (pointCount < 2) {
            break;
        }
        QPainterPath path;
        path.moveTo(arrowheadPointToView(projection.view, primitive.points[0]));
        for (std::uint32_t index = 1; index < pointCount; ++index) {
            path.lineTo(arrowheadPointToView(projection.view, primitive.points[index]));
        }
        painter.setBrush(primitive.fill_mode == SNOW_ARROWHEAD_FILL_BACKGROUND
                             ? QBrush(projection.background)
                             : QBrush(stroke));
        painter.drawPath(path);
        break;
    }
    case SNOW_ARROWHEAD_PRIMITIVE_CIRCLE: {
        const double diameter = primitive.diameter * projection.view.cameraZoom;
        if (diameter <= 0.0) {
            break;
        }
        const QPointF center = arrowheadPointToView(projection.view, primitive.center);
        painter.setBrush(primitive.fill_mode == SNOW_ARROWHEAD_FILL_BACKGROUND
                             ? QBrush(projection.background)
                             : QBrush(stroke));
        painter.drawEllipse(
            QRectF(center.x() - diameter / 2.0, center.y() - diameter / 2.0, diameter, diameter));
        break;
    }
    case SNOW_ARROWHEAD_PRIMITIVE_NONE:
    default:
        break;
    }

    painter.restore();
}

void drawArrowheadPrimitives(QPainter& painter, const ArrowRenderProjection& projection,
                             const SnowArrowheadPrimitive* primitives, std::uint32_t primitiveCount,
                             SnowStrokeStyle inheritedStyle, const QColor& stroke,
                             double strokeWidth) {
    if (primitives == nullptr) {
        return;
    }
    const std::uint32_t count =
        qMin<std::uint32_t>(primitiveCount, SNOW_ARROWHEAD_PRIMITIVE_CAPACITY);
    for (std::uint32_t index = 0; index < count; ++index) {
        drawArrowheadPrimitive(painter, projection, primitives[index], inheritedStyle, stroke,
                               strokeWidth);
    }
}

void drawArrowPath(QPainter& painter, const QVector<QPointF>& points,
                   const QPainterPath* pathOverride, const ArrowRenderProjection& projection,
                   const SnowArrowheadPrimitive* arrowheadPrimitives,
                   std::uint32_t arrowheadPrimitiveCount, SnowArrowType arrowType,
                   SnowArrowhead startHead, SnowArrowhead endHead, SnowStrokeStyle style,
                   bool isFreeDraw, bool roundCaps, const QColor& stroke, double strokeWidth,
                   double zoom, double arrowRatio, const QColor& background) {
    const bool hasPath = pathOverride != nullptr && !pathOverride->isEmpty();
    if ((!hasPath && points.size() < 2) || !stroke.isValid() || stroke.alpha() == 0 ||
        strokeWidth <= 0.0) {
        return;
    }

    painter.save();
    QPen pen(stroke, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    if (isFreeDraw) {
        applyFreeDrawStrokeStyle(pen, style);
    } else {
        applyArrowStrokeStyle(pen, style);
    }
    if (roundCaps) {
        pen.setCapStyle(Qt::RoundCap);
    }
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(hasPath ? *pathOverride : arrowPathForPoints(points, arrowType, zoom));
    if (arrowheadPrimitiveCount > 0) {
        drawArrowheadPrimitives(painter, projection, arrowheadPrimitives, arrowheadPrimitiveCount,
                                style, stroke, strokeWidth);
    } else {
        drawArrowhead(painter, points, arrowType, true, startHead, style, strokeWidth, zoom,
                      arrowRatio, stroke, background);
        drawArrowhead(painter, points, arrowType, false, endHead, style, strokeWidth, zoom,
                      arrowRatio, stroke, background);
    }
    painter.restore();
}

void drawArrowDisplayItem(QPainter& painter, const ArrowRenderProjection& projection,
                          const SnowArrowPoint* points, std::uint32_t pointCount,
                          SnowArrowType arrowType, SnowArrowShaftType shaftType, double arrowRatio,
                          SnowArrowhead startHead, SnowArrowhead endHead,
                          SnowStrokeStyle strokeStyle, bool isFreeDraw, bool roundCaps,
                          const SnowColorRgba8& stroke, double strokeWidth,
                          const QPainterPath* pathOverride,
                          const SnowArrowheadPrimitive* arrowheadPrimitives,
                          std::uint32_t arrowheadPrimitiveCount) {
    const QVector<QPointF> viewPoints = arrowPointsToView(projection.view, points, pointCount);
    if (shaftType == SNOW_ARROW_SHAFT_TYPE_TAPERED && pathOverride != nullptr) {
        painter.save();
        const SnowArrowhead destination = endHead == SNOW_ARROWHEAD_NONE ? startHead : endHead;
        QPainterPath contour = *pathOverride;
        contour.setFillRule(Qt::WindingFill);
        if (destination == SNOW_ARROWHEAD_TRIANGLE_OUTLINE) {
            QPen pen(toQColor(stroke), strokeWidth * projection.view.cameraZoom, Qt::SolidLine,
                     Qt::RoundCap, Qt::RoundJoin);
            applyArrowStrokeStyle(pen, strokeStyle);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            if (strokeStyle != SNOW_STROKE_STYLE_SOLID && !viewPoints.isEmpty()) {
                // Triangle outlines retain solid head edges even with a dashed shaft.
                // Stroke both paths into one filled area to avoid dark alpha seams.
                const QPointF tip =
                    endHead == SNOW_ARROWHEAD_NONE ? viewPoints.front() : viewPoints.back();
                QPainterPath headEdges;
                for (int i = 1; i + 1 < contour.elementCount(); ++i) {
                    const auto element = contour.elementAt(i);
                    if (QLineF(QPointF(element.x, element.y), tip).length() < 0.001) {
                        const auto before = contour.elementAt(i - 1);
                        const auto after = contour.elementAt(i + 1);
                        headEdges.moveTo(before.x, before.y);
                        headEdges.lineTo(tip);
                        headEdges.lineTo(after.x, after.y);
                        break;
                    }
                }
                QPainterPathStroker stroker;
                stroker.setWidth(pen.widthF());
                stroker.setCapStyle(pen.capStyle());
                stroker.setJoinStyle(pen.joinStyle());
                const QPainterPath solidHead = stroker.createStroke(headEdges);
                stroker.setDashPattern(pen.dashPattern());
                contour = stroker.createStroke(contour).united(solidHead);
                painter.setPen(Qt::NoPen);
                painter.setBrush(toQColor(stroke));
            }
        } else {
            painter.setPen(Qt::NoPen);
            painter.setBrush(toQColor(stroke));
        }
        painter.drawPath(contour);
        if (arrowheadPrimitiveCount > 0) {
            drawArrowheadPrimitives(painter, projection, arrowheadPrimitives,
                                    arrowheadPrimitiveCount, strokeStyle, toQColor(stroke),
                                    strokeWidth * projection.view.cameraZoom);
        }
        painter.restore();
        return;
    }

    drawArrowPath(painter, viewPoints, pathOverride, projection, arrowheadPrimitives,
                  arrowheadPrimitiveCount, arrowType, startHead, endHead, strokeStyle, isFreeDraw,
                  roundCaps, toQColor(stroke), strokeWidth * projection.view.cameraZoom,
                  projection.view.cameraZoom, arrowRatio, projection.background);
}

template <typename Item>
void drawArrowOutline(QPainter& painter,
                      const snow_canvas_render_geometry::ViewProjection& projection,
                      const Item& item) {
    if (item.arrow_outline_color.a == 0 || item.arrow_outline_width <= 0.0 ||
        item.stroke_width <= 0.0)
        return;
    const auto& geometry = snow_canvas_stroke_rendering::geometry(item);
    painter.save();
    painter.translate(canvasToView(projection, item.center_x, item.center_y));
    painter.rotate(item.rotation * kRadiansToDegrees);
    painter.scale(projection.cameraZoom, projection.cameraZoom);
    painter.setPen(Qt::NoPen);
    painter.setBrush(toQColor(item.arrow_outline_color));
    painter.drawPath(geometry.arrowOutline);
    painter.restore();
}

template <typename Item>
void drawStrokeRenderingInk(QPainter& painter, const snow_canvas_stroke_rendering::Cache& geometry,
                            const Item& item, const QColor& headBackground) {
    painter.setPen(Qt::NoPen);
    if (item.stroke.a != 0 && item.stroke_width > 0) {
        if (!geometry.backgroundHeads.isEmpty()) {
            painter.setBrush(headBackground);
            painter.drawPath(geometry.backgroundHeads);
        }
        painter.setBrush(toQColor(item.stroke));
        painter.drawPath(geometry.ink);
    }
}

template <typename Item>
void drawStrokeRenderingGeometry(QPainter& painter,
                                 const snow_canvas_render_geometry::ViewProjection& projection,
                                 const Item& item, const QColor& headBackground) {
    const auto& geometry = snow_canvas_stroke_rendering::geometry(item);
    painter.save();
    painter.translate(canvasToView(projection, item.center_x, item.center_y));
    painter.rotate(item.rotation * kRadiansToDegrees);
    painter.scale(projection.cameraZoom, projection.cameraZoom);
    if (!geometry.originalFill.isEmpty() &&
        snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style)) {
        snow_canvas_fill_render::drawStyledFill(painter, geometry.originalFill, item.fill,
                                                item.fill_style, item.stroke_width);
    }
    drawStrokeRenderingInk(painter, geometry, item, headBackground);
    painter.restore();
}

void drawRectItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                  const SnowCanvasSceneItem& item) {
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::sceneProjection(displayInfo);
    const QPointF center = canvasToView(projection, item.center_x, item.center_y);
    const double zoom = projection.cameraZoom;
    if (!std::isfinite(item.width) || !std::isfinite(item.height) || !std::isfinite(zoom) ||
        item.width <= 0.0 || item.height <= 0.0 || zoom <= 0.0) {
        return;
    }
    const bool hasFill = snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style);
    const bool hasStroke = item.stroke.a != 0 && item.stroke_width > 0.0;
    if (!hasFill && !hasStroke) {
        return;
    }

    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        painter.save();
        if (item.blend_mode == SNOW_BLEND_MODE_MULTIPLY)
            painter.setCompositionMode(QPainter::CompositionMode_Multiply);
        painter.setOpacity(qBound(0.0, item.opacity, 1.0));
        drawStrokeRenderingGeometry(painter, projection, item, Qt::transparent);
        painter.restore();
        return;
    }

    if (item.rect_shape == SNOW_DISPLAY_RECT_SHAPE_RECTANGLE && std::abs(item.rotation) <= 1e-12 &&
        !item.hasRoundedCorners() && item.fill_style == SNOW_FILL_STYLE_SOLID) {
        const QRectF viewRect(center.x() - item.width * zoom / 2.0,
                              center.y() - item.height * zoom / 2.0, item.width * zoom,
                              item.height * zoom);
        painter.save();
        if (item.blend_mode == SNOW_BLEND_MODE_MULTIPLY) {
            painter.setCompositionMode(QPainter::CompositionMode_Multiply);
        }
        painter.setOpacity(qBound(0.0, item.opacity, 1.0));
        if (!hasStroke) {
            painter.fillRect(viewRect, toQColor(item.fill));
        } else {
            QPen viewPen(toQColor(item.stroke), item.stroke_width * zoom);
            snow_canvas_stroke_rendering::applyShapeStrokeStyle(viewPen, item.stroke_style);
            viewPen.setJoinStyle(Qt::MiterJoin);
            painter.setPen(viewPen);
            painter.setBrush(hasFill ? QBrush(toQColor(item.fill)) : QBrush(Qt::NoBrush));
            painter.drawRect(viewRect);
        }
        painter.restore();
        return;
    }

    painter.save();
    if (item.blend_mode == SNOW_BLEND_MODE_MULTIPLY) {
        painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    }
    painter.translate(center);
    painter.rotate(item.rotation * kRadiansToDegrees);
    painter.scale(zoom, zoom);
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));

    QPen pen;
    if (!hasStroke) {
        pen.setStyle(Qt::NoPen);
    } else {
        pen = QPen(toQColor(item.stroke), item.stroke_width);
        snow_canvas_stroke_rendering::applyShapeStrokeStyle(pen, item.stroke_style);
        pen.setJoinStyle(Qt::MiterJoin);
    }

    const QRectF& localRect = item.localRect();
    const auto radii = toViewCornerRadii(item.corner_radii, 1.0, localRect);
    QPainterPath fillPath;
    if (item.rect_shape == SNOW_DISPLAY_RECT_SHAPE_ELLIPSE) {
        fillPath.addEllipse(localRect);
    } else if (item.rect_shape == SNOW_DISPLAY_RECT_SHAPE_DIAMOND) {
        fillPath = snow_canvas_render_geometry::roundedDiamondPath(localRect, item.corner_radii);
    } else {
        fillPath = roundedRectPath(localRect, radii);
    }
    const auto drawShape = [&]() {
        if (item.rect_shape == SNOW_DISPLAY_RECT_SHAPE_ELLIPSE) {
            painter.drawEllipse(localRect);
        } else if (item.rect_shape == SNOW_DISPLAY_RECT_SHAPE_DIAMOND) {
            painter.drawPath(fillPath);
        } else if (!item.hasRoundedCorners()) {
            painter.drawRect(localRect);
        } else if (item.hasUniformCorners()) {
            painter.drawRoundedRect(localRect, radii.topLeft, radii.topLeft);
        } else {
            painter.drawPath(item.localRectanglePath());
        }
    };

    if (item.fill_style == SNOW_FILL_STYLE_SOLID) {
        painter.setPen(pen);
        painter.setBrush(hasFill ? QBrush(toQColor(item.fill)) : QBrush(Qt::NoBrush));
        drawShape();
    } else {
        if (hasFill) {
            painter.setPen(Qt::NoPen);
            snow_canvas_fill_render::drawStyledFill(painter, fillPath, item.fill, item.fill_style,
                                                    item.stroke_width);
        }
        if (hasStroke) {
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            drawShape();
        }
    }
    painter.restore();
}

QPainterPath projectedArrowPath(const ArrowRenderProjection& projection,
                                const SnowSceneDisplayItem& item) {
    if (item.arrow_path_commands == nullptr || item.arrow_path_command_count == 0) {
        return {};
    }
    return arrowPathFromCommands(projection.view, item.arrow_path_commands,
                                 item.arrow_path_command_count);
}

QTransform canvasToViewTransform(const snow_canvas_render_geometry::ViewProjection& view) {
    QTransform transform;
    transform.translate(view.surfaceWidth * 0.5, view.surfaceHeight * 0.5);
    transform.scale(view.cameraZoom, view.cameraZoom);
    transform.translate(-view.cameraCenterX, -view.cameraCenterY);
    return transform;
}

void drawSpeechBubbleItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                          const SnowCanvasSceneItem& item) {
    const auto projection = snow_canvas_render_geometry::sceneProjection(displayInfo);
    QPainterPath fallback;
    const QPainterPath* path = &item.aggregateClosedPath();
    if (path->isEmpty()) {
        auto identity = projection;
        identity.cameraZoom = 1.0;
        identity.cameraCenterX = identity.cameraCenterY = 0.0;
        identity.surfaceWidth = identity.surfaceHeight = 0.0;
        fallback = arrowPathFromCommands(identity, item.arrow_path_commands,
                                         item.arrow_path_command_count);
        path = &fallback;
    }
    if (path->isEmpty()) {
        return;
    }
    painter.save();
    painter.setWorldTransform(canvasToViewTransform(projection), true);
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));
    if (snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style)) {
        painter.setPen(Qt::NoPen);
        snow_canvas_fill_render::drawStyledFill(painter, *path, item.fill, item.fill_style,
                                                item.stroke_width);
    }
    if (item.stroke.a != 0 && item.stroke_width > 0.0) {
        if (item.stroke_rendering_style == SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
            QPen pen(toQColor(item.stroke), item.stroke_width);
            snow_canvas_stroke_rendering::applyShapeStrokeStyle(pen, item.stroke_style);
            pen.setJoinStyle(Qt::RoundJoin);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(*path);
        } else {
            // Bubble contours and hatch fills use canvas coordinates. Only the
            // seeded stroke coverage is stored and painted in local coordinates.
            painter.setWorldTransform(snow_canvas_stroke_rendering::localToCanvas(
                                          item.center_x, item.center_y, item.rotation),
                                      true);
            drawStrokeRenderingInk(painter, snow_canvas_stroke_rendering::geometry(item), item,
                                   Qt::transparent);
        }
    }
    painter.restore();
}

QRectF viewRectToCanvas(const snow_canvas_render_geometry::ViewProjection& view,
                        const QRectF& rect) {
    const QPointF topLeft = snow_canvas_render_geometry::viewToCanvas(view, rect.topLeft());
    const QPointF bottomRight = snow_canvas_render_geometry::viewToCanvas(view, rect.bottomRight());
    return QRectF(topLeft, bottomRight).normalized();
}

void drawOwnedPathChunks(QPainter& painter, const ArrowRenderProjection& projection,
                         const SnowCanvasSceneItem& item, const void* cacheNamespace) {
    const double strokeWidth = item.stroke_width;
    const QColor stroke = toQColor(item.stroke);
    if (item.pathChunks().empty()) {
        return;
    }
    painter.save();
    const bool hasExplicitClip = painter.hasClipping();
    const bool pressureStroke =
        item.is_free_draw != 0 && item.brush_mode == SNOW_BRUSH_MODE_PRESSURE_SENSITIVE;
    // Capture in view coordinates before camera inversion rounds the logical clip to integers.
    const QRegion pressurePhysicalClip = pressureStroke && hasExplicitClip
                                             ? painter.deviceTransform().map(painter.clipRegion())
                                             : QRegion();
    const QRectF canvasVisible =
        hasExplicitClip ? viewRectToCanvas(projection.view, painter.clipBoundingRect())
                              .adjusted(-strokeWidth, -strokeWidth, strokeWidth, strokeWidth)
                        : QRectF();
    painter.setWorldTransform(canvasToViewTransform(projection.view), true);

    if (item.pathIsClosed() &&
        snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style) &&
        !item.aggregateClosedPath().isEmpty()) {
        snow_canvas_fill_render::drawStyledFill(painter, item.aggregateClosedPath(), item.fill,
                                                item.fill_style, item.stroke_width);
    }

    if (pressureStroke) {
        if (stroke.alpha() != 0 && strokeWidth > 0.0) {
            snow_canvas_pressure_mask::DrawOptions options;
            options.cacheNamespace = cacheNamespace;
            options.physicalClip = hasExplicitClip ? &pressurePhysicalClip : nullptr;
            snow_canvas_pressure_mask::draw(painter, item, stroke, options);
        }
        painter.restore();
        return;
    }

    if (stroke.alpha() != 0 && strokeWidth > 0.0) {
        QPen pen(stroke, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        if (item.is_free_draw != 0) {
            applyFreeDrawStrokeStyle(pen, item.arrow_stroke_style);
        } else {
            applyArrowStrokeStyle(pen, item.arrow_stroke_style);
        }
        const bool dashed = pen.style() == Qt::CustomDashLine || pen.style() == Qt::DashLine ||
                            pen.style() == Qt::DotLine || pen.style() == Qt::DashDotLine ||
                            pen.style() == Qt::DashDotDotLine;
        painter.setBrush(Qt::NoBrush);
        if (!dashed) {
            painter.setPen(pen);
        }
        const auto drawChunk = [&](const SnowCanvasSceneItem::PathChunk& chunk) {
            if (dashed) {
                pen.setDashOffset(-chunk.cumulativeStartLength / strokeWidth);
                painter.setPen(pen);
            }
            painter.drawPath(chunk.canvasPath);
        };
        if (!hasExplicitClip || item.pathChunks().size() <= 16) {
            for (const auto& chunk : item.pathChunks()) {
                const QRectF& bounds = chunk.canvasBounds;
                if (hasExplicitClip && (bounds.right() < canvasVisible.left() ||
                                        canvasVisible.right() < bounds.left() ||
                                        bounds.bottom() < canvasVisible.top() ||
                                        canvasVisible.bottom() < bounds.top())) {
                    continue;
                }
                drawChunk(chunk);
            }
        } else {
            std::vector<std::uint32_t> visibleChunks;
            item.queryPathChunks(canvasVisible, &visibleChunks);
            for (std::uint32_t index : visibleChunks) {
                if (index < item.pathChunks().size()) {
                    drawChunk(item.pathChunks()[index]);
                }
            }
        }
    }
    painter.restore();
}

void drawArrowItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                   const SnowCanvasSceneItem& item, double inheritedOpacity = 1.0,
                   const void* cacheNamespace = nullptr) {
    painter.save();
    if (item.blend_mode == SNOW_BLEND_MODE_MULTIPLY) {
        painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    }
    painter.setOpacity(inheritedOpacity * qBound(0.0, item.opacity, 1.0));
    const ArrowRenderProjection projection = arrowProjectionForScene(displayInfo);
    const bool hasOutline = item.arrow_outline_width > 0.0 && item.arrow_outline_color.a != 0;
    if (item.has_bound_text_element != 0 && item.arrow_text_overlay == 0 &&
        (hasOutline || item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT ||
         item.needsArrowTextClip(
             2.0 /
             (projection.view.cameraZoom *
              (painter.device() != nullptr ? qMax<qreal>(1.0, painter.device()->devicePixelRatioF())
                                           : 1.0))))) {
        const auto& bounds = item.arrow_text_bounds;
        const QPointF topLeft = canvasToView(projection.view, bounds[0] - 5.0, bounds[1] - 5.0);
        const QPointF bottomRight = canvasToView(projection.view, bounds[2] + 5.0, bounds[3] + 5.0);
        const QRectF labelRect(topLeft, bottomRight);
        // Exclude the label from this arrow only. Clipping preserves the canvas
        // beneath it, including transparent exports, images, and other arrows.
        QPainterPath clip;
        clip.setFillRule(Qt::OddEvenFill);
        const QRectF viewport =
            painter.hasClipping() ? painter.clipBoundingRect() : QRectF(painter.viewport());
        clip.addRect(viewport.united(labelRect).adjusted(-1.0, -1.0, 1.0, 1.0));
        clip.addRect(labelRect);
        painter.setClipPath(clip, Qt::IntersectClip);
    }
    if (hasOutline && item.is_free_draw == 0)
        drawArrowOutline(painter, projection.view, item);
    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT &&
        item.is_free_draw == 0) {
        drawStrokeRenderingGeometry(painter, projection.view, item, projection.background);
    } else if (!item.pathChunks().empty() &&
               item.arrow_shaft_type != SNOW_ARROW_SHAFT_TYPE_TAPERED) {
        drawOwnedPathChunks(painter, projection, item, cacheNamespace);
        const double viewStrokeWidth = item.stroke_width * projection.view.cameraZoom;
        if (item.arrowhead_primitive_count > 0) {
            drawArrowheadPrimitives(painter, projection, item.arrowhead_primitives,
                                    item.arrowhead_primitive_count, item.arrow_stroke_style,
                                    toQColor(item.stroke), viewStrokeWidth);
        } else if (item.arrow_start_head != SNOW_ARROWHEAD_NONE ||
                   item.arrow_end_head != SNOW_ARROWHEAD_NONE) {
            const QVector<QPointF> viewPoints =
                arrowPointsToView(projection.view, item.arrow_points, item.arrow_point_count);
            if (viewPoints.size() >= 2) {
                drawArrowhead(painter, viewPoints, item.arrow_type, true, item.arrow_start_head,
                              item.arrow_stroke_style, viewStrokeWidth, projection.view.cameraZoom,
                              item.arrow_ratio, toQColor(item.stroke), projection.background);
                drawArrowhead(painter, viewPoints, item.arrow_type, false, item.arrow_end_head,
                              item.arrow_stroke_style, viewStrokeWidth, projection.view.cameraZoom,
                              item.arrow_ratio, toQColor(item.stroke), projection.background);
            }
        }
    } else {
        QPainterPath rustPath = projectedArrowPath(projection, item);
        const bool fallbackClosed =
            item.arrow_point_count >= 3 && item.arrow_points != nullptr &&
            item.arrow_points[0].x == item.arrow_points[item.arrow_point_count - 1].x &&
            item.arrow_points[0].y == item.arrow_points[item.arrow_point_count - 1].y;
        if (fallbackClosed && snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style) &&
            !rustPath.isEmpty()) {
            QPainterPath fillPath = rustPath;
            fillPath.closeSubpath();
            snow_canvas_fill_render::drawStyledFill(painter, fillPath, item.fill, item.fill_style,
                                                    item.stroke_width * projection.view.cameraZoom);
        }
        drawArrowDisplayItem(painter, projection, item.arrow_points, item.arrow_point_count,
                             item.arrow_type, item.arrow_shaft_type, item.arrow_ratio,
                             item.arrow_start_head, item.arrow_end_head, item.arrow_stroke_style,
                             item.is_free_draw != 0, item.blend_mode == SNOW_BLEND_MODE_MULTIPLY,
                             item.stroke, item.stroke_width,
                             rustPath.isEmpty() ? nullptr : &rustPath, item.arrowhead_primitives,
                             item.arrowhead_primitive_count);
    }
    painter.restore();
}

void drawTextItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                  const SnowSceneDisplayItem& item, snow_canvas_text_render::PaintCache* cache) {
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::sceneProjection(displayInfo);
    const QPointF center = canvasToView(projection, item.center_x, item.center_y);
    const double zoom = projection.cameraZoom;
    const double width = item.width * zoom;
    const double height = item.height * zoom;
    if (width <= 0.0 || height <= 0.0) {
        return;
    }

    painter.save();
    painter.translate(center);
    painter.rotate(item.rotation * kRadiansToDegrees);
    if (item.text_mirrored)
        painter.scale(-1, 1);
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));

    const QRectF localRect(-width / 2.0, -height / 2.0, width, height);
    if (cache) {
        cache->paint(painter, item, painter.font(), localRect, zoom);
    } else {
        snow_canvas_text_render::drawBackground(painter, item, painter.font(), localRect, zoom);
        snow_canvas_text_render::drawStroke(painter, item, painter.font(), localRect, zoom);
        snow_canvas_text_render::drawContents(painter, item, painter.font(), localRect, zoom);
    }
    painter.restore();
}

void drawSerialNumberItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                          const SnowCanvasSceneItem& item) {
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::sceneProjection(displayInfo);
    const QPointF center = canvasToView(projection, item.center_x, item.center_y);
    const double zoom = projection.cameraZoom;
    const double diameter = qMin(item.width, item.height) * zoom;
    const double resolvedStrokeWidth = item.stroke_width * zoom;
    const double strokeWidth = std::isfinite(resolvedStrokeWidth) ? resolvedStrokeWidth : 0.0;
    if (!std::isfinite(diameter) || diameter <= 0.0) {
        return;
    }
    const bool solid = serialNumberIsSolid(item);
    const bool square = serialNumberIsSquare(item);
    if (!solid && !snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style) &&
        (item.stroke.a == 0 || strokeWidth <= 0.0)) {
        return;
    }

    painter.save();
    painter.translate(center);
    painter.rotate(item.rotation * kRadiansToDegrees);
    if (item.text_mirrored)
        painter.scale(-1, 1);
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));

    const QRectF localRect(-diameter / 2.0, -diameter / 2.0, diameter, diameter);
    const double cornerRadius = qMax(0.0, item.corner_radii.top_left * zoom);
    if (solid) {
        const double halfStroke = qMax(0.0, strokeWidth) / 2.0;
        const QRectF solidRect =
            localRect.adjusted(-halfStroke, -halfStroke, halfStroke, halfStroke);
        QPainterPath solidPath;
        if (square) {
            const double outerRadius = cornerRadius + halfStroke;
            solidPath.addRoundedRect(solidRect, outerRadius, outerRadius);
        } else {
            solidPath.addEllipse(solidRect);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(toQColor(item.stroke));
        painter.drawPath(solidPath);
        drawSerialNumberText(painter, item, localRect, zoom, strokeWidth);
        painter.restore();
        return;
    }

    QPen pen;
    if (item.stroke.a == 0 || strokeWidth <= 0.0) {
        pen.setStyle(Qt::NoPen);
    } else {
        pen = QPen(toQColor(item.stroke), strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        applyStrokeStyle(pen, item.stroke_style);
    }
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    QPainterPath backgroundPath;
    if (square) {
        backgroundPath.addRoundedRect(localRect, cornerRadius, cornerRadius);
    } else {
        backgroundPath.addEllipse(localRect);
    }
    snow_canvas_fill_render::drawTextBackgroundFill(painter, backgroundPath, item.fill,
                                                    item.fill_style, item.font_size, zoom);
    const bool outlined = item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE ||
                          item.serial_number_type == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE;
    if (outlined && item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        const auto& geometry = snow_canvas_stroke_rendering::geometry(item);
        painter.save();
        painter.scale(zoom, zoom);
        painter.setPen(Qt::NoPen);
        painter.setBrush(toQColor(item.stroke));
        if (item.stroke.a != 0 && strokeWidth > 0.0)
            painter.drawPath(geometry.ink);
        painter.restore();
    } else if (square) {
        painter.drawRoundedRect(localRect, cornerRadius, cornerRadius);
    } else {
        painter.drawEllipse(localRect);
    }

    drawSerialNumberText(painter, item, localRect, zoom, strokeWidth);

    painter.restore();
}

void drawSerialNumberConnectorItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                                   const SnowSceneDisplayItem& item) {
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::sceneProjection(displayInfo);
    const double strokeWidth = item.stroke_width * projection.cameraZoom;
    if (item.stroke.a == 0 || strokeWidth <= 0.0) {
        return;
    }

    const QPointF start = canvasToView(projection, item.center_x, item.center_y);
    const QPointF end = canvasToView(projection, item.width, item.height);

    painter.save();
    painter.setOpacity(qBound(0.0, item.opacity, 1.0));
    painter.setPen(
        QPen(toQColor(item.stroke), strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    if (item.arrow_point_count >= 2) {
        const QPointF baselineStart =
            canvasToView(projection, item.arrow_points[0].x, item.arrow_points[0].y);
        const QPointF baselineEnd =
            canvasToView(projection, item.arrow_points[1].x, item.arrow_points[1].y);
        painter.drawLine(baselineStart, baselineEnd);
    }
    painter.drawLine(start, end);
    painter.restore();
}

void drawSceneItem(QPainter& painter, const SceneDisplayInfo& displayInfo,
                   const SnowCanvasSceneItem& item, const SnowCanvasSmartEraseSnapshot& smartErase,
                   const QList<SnowCanvasBaseImageSource>* baseImageSources,
                   const void* cacheNamespace, snow_canvas_text_render::PaintCache* textCache) {
    switch (item.kind) {
    case SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT:
        drawRectItem(painter, displayInfo, item);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_SPEECH_BUBBLE:
        drawSpeechBubbleItem(painter, displayInfo, item);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_ARROW:
        drawArrowItem(painter, displayInfo, item, 1.0, cacheNamespace);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_TEXT:
        drawTextItem(painter, displayInfo, item, textCache);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER:
        drawSerialNumberItem(painter, displayInfo, item);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER_CONNECTOR:
        drawSerialNumberConnectorItem(painter, displayInfo, item);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_FILTER:
        if (item.filter.filter_type == 5)
            snow_canvas_smart_erase::paint(painter, displayInfo, item, smartErase);
        break;
    case SNOW_SCENE_DISPLAY_ITEM_MAGNIFIER:
        if (item.magnifier.connection_type == SNOW_MAGNIFIER_CONNECTION_LEADER_LINE &&
            item.arrow_point_count >= 2)
            drawArrowItem(painter, displayInfo, item, painter.opacity(), cacheNamespace);
        snow_canvas_magnifier_renderer::render(painter, displayInfo, item, baseImageSources);
        break;
    default:
        break;
    }
}

bool drawMagnifierMoveHandle(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                             const SnowOverlayDisplayItem& item) {
    if (item.rect_kind != SNOW_OVERLAY_RECT_MAGNIFIER_MOVE_HANDLE)
        return false;
    const auto projection = snow_canvas_render_geometry::overlayProjection(displayInfo);
    const double width = item.width * projection.cameraZoom;
    const double height = item.height * projection.cameraZoom;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
        return true;

    painter.save();
    painter.translate(canvasToView(projection, item.center_x, item.center_y));
    painter.rotate(item.rotation * kRadiansToDegrees);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const double diameter = qMin(width, height);
    const double unit = diameter / 14.0;
    const QRectF bounds(-diameter / 2.0, -diameter / 2.0, diameter, diameter);
    painter.setPen(QPen(toQColor(item.stroke), item.stroke_width * projection.cameraZoom));
    painter.setBrush(toQColor(item.fill));
    painter.drawEllipse(bounds);

    // A compact drag grip stays legible without crowding the small circular control.
    painter.scale(unit, unit);
    painter.setPen(Qt::NoPen);
    painter.setBrush(toQColor(item.stroke));
    for (const double x : {-1.5, 1.5}) {
        for (const double y : {-2.5, 0.0, 2.5}) {
            painter.drawEllipse(QPointF(x, y), 0.65, 0.65);
        }
    }
    painter.restore();
    return true;
}

void drawOverlayRectItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                         const SnowOverlayDisplayItem& item) {
    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        const SnowCanvasOverlayItem retained(item);
        drawStrokeRenderingGeometry(painter,
                                    snow_canvas_render_geometry::overlayProjection(displayInfo),
                                    retained, Qt::transparent);
        return;
    }
    if (drawMagnifierMoveHandle(painter, displayInfo, item))
        return;
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::overlayProjection(displayInfo);
    const QPointF center = canvasToView(projection, item.center_x, item.center_y);
    const double zoom = projection.cameraZoom;
    const double width = item.width * zoom;
    const double height = item.height * zoom;
    const double strokeWidth = item.stroke_width * zoom;

    if (item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_MARQUEE && std::abs(item.rotation) <= 1e-12 &&
        item.corner_radii.top_left <= 0.0 && item.corner_radii.top_right <= 0.0 &&
        item.corner_radii.bottom_right <= 0.0 && item.corner_radii.bottom_left <= 0.0 &&
        item.fill_style == SNOW_FILL_STYLE_SOLID) {
        snowCanvasPaintSelectionMarquee(
            painter, QRectF(center.x() - width / 2.0, center.y() - height / 2.0, width, height),
            toQColor(item.stroke), toQColor(item.fill), strokeWidth);
        return;
    }

    if (item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_ADD_TAIL_HANDLE ||
        item.rect_kind == SNOW_OVERLAY_RECT_SHAPE_TEXT_HANDLE) {
        painter.save();
        painter.translate(center);
        painter.rotate(item.rotation * kRadiansToDegrees);
        painter.setPen(QPen(toQColor(item.stroke), strokeWidth));
        painter.setBrush(toQColor(item.fill));
        painter.drawEllipse(QRectF(-width / 2.0, -height / 2.0, width, height));
        const double half = qMin(width, height) * 0.25;
        painter.drawLine(QPointF(-half, 0.0), QPointF(half, 0.0));
        painter.drawLine(QPointF(0.0, -half), QPointF(0.0, half));
        painter.restore();
        return;
    }

    if (item.rect_kind == SNOW_OVERLAY_RECT_TEXT_HOVER_UNDERLINE) {
        if (item.stroke.a == 0 || width <= 0.0 || strokeWidth <= 0.0) {
            return;
        }
        painter.save();
        painter.translate(center);
        painter.rotate(item.rotation * kRadiansToDegrees);
        painter.setPen(
            QPen(toQColor(item.stroke), strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(-width / 2.0, height / 2.0), QPointF(width / 2.0, height / 2.0));
        painter.restore();
        return;
    }

    painter.save();
    painter.translate(center);
    painter.rotate(item.rotation * kRadiansToDegrees);

    QPen pen;
    if (item.stroke.a == 0 || strokeWidth <= 0.0) {
        pen.setStyle(Qt::NoPen);
    } else {
        pen = QPen(toQColor(item.stroke), strokeWidth);
        if (isDashedSelectionFrame(item.rect_kind)) {
            snowCanvasApplySelectionDashStyle(pen);
        }
        pen.setJoinStyle(Qt::MiterJoin);
    }
    painter.setPen(pen);

    const QRectF localRect(-width / 2.0, -height / 2.0, width, height);
    const bool isArrowHandle = item.rect_kind == SNOW_OVERLAY_RECT_ARROW_ENDPOINT_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_ARROW_FOCUS_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_ARROW_SEGMENT_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_TAIL_BASE_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_TAIL_TIP_HANDLE;
    const bool isEraserCursor = item.rect_kind == SNOW_OVERLAY_RECT_ERASER_CURSOR;
    if (isArrowHandle || isEraserCursor) {
        painter.setBrush(fillBrushForStyle(item.fill, item.fill_style));
        painter.drawEllipse(localRect);
    } else {
        const QPainterPath path =
            roundedRectPath(localRect, toViewCornerRadii(item.corner_radii, zoom, localRect));
        snow_canvas_fill_render::drawStyledFill(painter, path, item.fill, item.fill_style,
                                                item.stroke_width, zoom);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }
    painter.restore();
}

void drawOverlayRectItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                         const SnowCanvasOverlayItem& item) {
    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        drawStrokeRenderingGeometry(painter,
                                    snow_canvas_render_geometry::overlayProjection(displayInfo),
                                    item, Qt::transparent);
        return;
    }
    if (item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_ADD_TAIL_HANDLE ||
        item.rect_kind == SNOW_OVERLAY_RECT_SHAPE_TEXT_HANDLE ||
        item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_TAIL_BASE_HANDLE ||
        item.rect_kind == SNOW_OVERLAY_RECT_SPEECH_BUBBLE_TAIL_TIP_HANDLE) {
        drawOverlayRectItem(painter, displayInfo, static_cast<const SnowOverlayDisplayItem&>(item));
        return;
    }
    if (drawMagnifierMoveHandle(painter, displayInfo, item))
        return;
    const auto projection = snow_canvas_render_geometry::overlayProjection(displayInfo);
    const double zoom = projection.cameraZoom;
    if (item.rect_kind == SNOW_OVERLAY_RECT_TEXT_HOVER_UNDERLINE) {
        const double width = item.width * zoom;
        const double height = item.height * zoom;
        const double strokeWidth = item.stroke_width * zoom;
        if (!std::isfinite(width) || !std::isfinite(strokeWidth) || !(zoom > 0.0) ||
            item.stroke.a == 0 || width <= 0.0 || strokeWidth <= 0.0) {
            return;
        }
        painter.save();
        painter.translate(canvasToView(projection, item.center_x, item.center_y));
        painter.rotate(item.rotation * kRadiansToDegrees);
        painter.setPen(
            QPen(toQColor(item.stroke), strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(-width / 2.0, height / 2.0), QPointF(width / 2.0, height / 2.0));
        painter.restore();
        return;
    }
    if (!std::isfinite(item.width) || !std::isfinite(item.height) || !(zoom > 0.0) ||
        item.width <= 0.0 || item.height <= 0.0) {
        return;
    }
    const bool hasFill = snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style);
    const bool hasStroke = item.stroke.a != 0 && item.stroke_width > 0.0;
    if (!hasFill && !hasStroke) {
        return;
    }

    const bool isArrowHandle = item.rect_kind == SNOW_OVERLAY_RECT_ARROW_ENDPOINT_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_ARROW_FOCUS_HANDLE ||
                               item.rect_kind == SNOW_OVERLAY_RECT_ARROW_SEGMENT_HANDLE;
    const bool isEraserCursor = item.rect_kind == SNOW_OVERLAY_RECT_ERASER_CURSOR;
    if (std::abs(item.rotation) <= 1e-12 && !item.hasRoundedCorners() && !isArrowHandle &&
        !isEraserCursor && item.fill_style == SNOW_FILL_STYLE_SOLID) {
        const QPointF center = canvasToView(projection, item.center_x, item.center_y);
        const QRectF viewRect(center.x() - item.width * zoom / 2.0,
                              center.y() - item.height * zoom / 2.0, item.width * zoom,
                              item.height * zoom);
        if (item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_MARQUEE) {
            snowCanvasPaintSelectionMarquee(painter, viewRect, toQColor(item.stroke),
                                            toQColor(item.fill), item.stroke_width * zoom);
            return;
        }
        painter.save();
        if (!hasStroke) {
            painter.fillRect(viewRect, toQColor(item.fill));
        } else {
            QPen viewPen(toQColor(item.stroke), item.stroke_width * zoom);
            if (isDashedSelectionFrame(item.rect_kind)) {
                snowCanvasApplySelectionDashStyle(viewPen);
            }
            viewPen.setJoinStyle(Qt::MiterJoin);
            painter.setPen(viewPen);
            painter.setBrush(hasFill ? QBrush(toQColor(item.fill)) : QBrush(Qt::NoBrush));
            painter.drawRect(viewRect);
        }
        painter.restore();
        return;
    }

    painter.save();
    painter.translate(canvasToView(projection, item.center_x, item.center_y));
    painter.rotate(item.rotation * kRadiansToDegrees);
    painter.scale(zoom, zoom);

    QPen pen;
    if (hasStroke) {
        pen = QPen(toQColor(item.stroke), item.stroke_width);
        if (isDashedSelectionFrame(item.rect_kind)) {
            snowCanvasApplySelectionDashStyle(pen);
        }
        pen.setJoinStyle(Qt::MiterJoin);
    } else {
        pen.setStyle(Qt::NoPen);
    }

    const QRectF& localRect = item.localRect();
    const auto radii = toViewCornerRadii(item.corner_radii, 1.0, localRect);
    const QPainterPath fillPath = roundedRectPath(localRect, radii);
    const auto drawShape = [&]() {
        if (isArrowHandle || isEraserCursor) {
            painter.drawEllipse(localRect);
        } else if (!item.hasRoundedCorners()) {
            painter.drawRect(localRect);
        } else if (item.hasUniformCorners()) {
            painter.drawRoundedRect(localRect, radii.topLeft, radii.topLeft);
        } else {
            painter.drawPath(item.localRectanglePath());
        }
    };

    if (item.fill_style == SNOW_FILL_STYLE_SOLID || isArrowHandle) {
        painter.setPen(pen);
        painter.setBrush(hasFill ? QBrush(toQColor(item.fill)) : QBrush(Qt::NoBrush));
        drawShape();
    } else {
        if (hasFill) {
            painter.setPen(Qt::NoPen);
            snow_canvas_fill_render::drawStyledFill(painter, fillPath, item.fill, item.fill_style,
                                                    item.stroke_width);
        }
        if (hasStroke) {
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            drawShape();
        }
    }
    painter.restore();
}

void drawFocusConnectionItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                             const SnowOverlayDisplayItem& item) {
    if (item.arrow_outline_width > 0.0 && item.arrow_outline_color.a != 0) {
        const SnowCanvasOverlayItem retained(item);
        drawArrowOutline(painter, focusConnectionProjection(displayInfo).view, retained);
    }
    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        const SnowCanvasOverlayItem retained(item);
        const auto projection = focusConnectionProjection(displayInfo);
        drawStrokeRenderingGeometry(painter, projection.view, retained, projection.background);
        return;
    }
    const ArrowRenderProjection projection = focusConnectionProjection(displayInfo);
    QPainterPath rustPath = arrowPathFromCommands(projection.view, item.arrow_path_commands,
                                                  item.arrow_path_command_count);
    drawArrowDisplayItem(painter, projection, item.arrow_points, item.arrow_point_count,
                         item.arrow_type, item.arrow_shaft_type, item.arrow_ratio,
                         item.arrow_start_head, item.arrow_end_head, item.arrow_stroke_style, false,
                         false, item.stroke, item.stroke_width,
                         rustPath.isEmpty() ? nullptr : &rustPath, item.arrowhead_primitives,
                         item.arrowhead_primitive_count);
}

void drawFocusConnectionItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                             const SnowCanvasOverlayItem& item) {
    if (item.stroke_rendering_style != SNOW_STROKE_RENDERING_STYLE_ARCHITECT) {
        const auto projection = focusConnectionProjection(displayInfo);
        drawArrowOutline(painter, projection.view, item);
        drawStrokeRenderingGeometry(painter, projection.view, item, projection.background);
        return;
    }
    drawFocusConnectionItem(painter, displayInfo, static_cast<const SnowOverlayDisplayItem&>(item));
}

void drawPenFilterContourItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                              const SnowOverlayDisplayItem& item) {
    const ArrowRenderProjection projection = focusConnectionProjection(displayInfo);
    const double strokeWidth = item.stroke_width * projection.view.cameraZoom;
    if (!std::isfinite(strokeWidth) || strokeWidth <= 0.0 || item.stroke.a == 0) {
        return;
    }

    const QVector<QPointF> points =
        arrowPointsToView(projection.view, item.arrow_points, item.arrow_point_count);
    QPainterPath centerline = arrowPathFromCommands(projection.view, item.arrow_path_commands,
                                                    item.arrow_path_command_count);
    if (centerline.isEmpty()) {
        centerline =
            arrowPathForPoints(points, SNOW_ARROW_TYPE_STRAIGHT, projection.view.cameraZoom);
    }
    if (centerline.isEmpty()) {
        return;
    }

    QPainterPathStroker stroker;
    stroker.setWidth(strokeWidth);
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    const QPainterPath contour = stroker.createStroke(centerline).simplified();

    painter.save();
    painter.setPen(QPen(toQColor(item.stroke), 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(contour);
    painter.restore();
}

void drawCrossMarker(QPainter& painter, const QPointF& point, double size) {
    if (size <= 0.0) {
        return;
    }

    const double half = size * 0.35;
    painter.drawLine(QPointF(point.x() - half, point.y() - half),
                     QPointF(point.x() + half, point.y() + half));
    painter.drawLine(QPointF(point.x() - half, point.y() + half),
                     QPointF(point.x() + half, point.y() - half));
}

void drawSnapGuideStroke(QPainter& painter, QPen pen, QPointF start, QPointF end) {
    const QTransform device = painter.deviceTransform();
    const qreal scale = device.m11();
    const bool vertical = start.x() == end.x();
    if ((vertical || start.y() == end.y()) && device.type() <= QTransform::TxScale && scale > 0.0 &&
        scale == device.m22() && pen.widthF() > 0.0) {
        // Align both edges of axis-aligned strokes to the physical pixel grid.
        const qreal scaledWidth = pen.widthF() * scale;
        const qreal pixelWidth = std::max(1.0, std::round(scaledWidth));
        const QPointF mapped = device.map(start);
        const qreal center = vertical ? mapped.x() : mapped.y();
        const qreal halfWidth = pixelWidth / 2.0;
        const qreal alignedCenter = std::floor(center - halfWidth + 0.5) + halfWidth;
        const qreal shift = (alignedCenter - center) / scale;
        const QPointF offset = vertical ? QPointF(shift, 0) : QPointF(0, shift);
        start += offset;
        end += offset;

        if (pen.style() == Qt::CustomDashLine) {
            // Qt measures dash lengths in pen widths.
            auto pattern = pen.dashPattern();
            for (auto& length : pattern) {
                length *= scaledWidth / pixelWidth;
            }
            pen.setDashPattern(pattern);
        }
        pen.setWidthF(pixelWidth);
        pen.setCosmetic(true);
    }
    painter.setPen(pen);
    painter.drawLine(start, end);
}

void drawTickMarker(QPainter& painter, const QPen& pen, const QPointF& point,
                    SnowSnapGuideAxis axis, double size) {
    if (size <= 0.0) {
        return;
    }

    const double half = size / 2.0;
    const QPointF offset = axis == SNOW_SNAP_GUIDE_HORIZONTAL ? QPointF(0, half) : QPointF(half, 0);
    drawSnapGuideStroke(painter, pen, point - offset, point + offset);
}

void drawGapLabel(QPainter& painter, SnowSnapGuideAxis axis, const QPointF& start,
                  const QPointF& end, double label, const QColor& color) {
    const QString text = QString::number(label, 'f', 0);
    QFont labelFont = painter.font();
    labelFont.setPointSizeF(10.0);
    const QFontMetricsF metrics(labelFont);
    const QPointF midpoint((start.x() + end.x()) / 2.0, (start.y() + end.y()) / 2.0);

    QPointF textOrigin;
    if (axis == SNOW_SNAP_GUIDE_HORIZONTAL) {
        textOrigin =
            QPointF(midpoint.x() - metrics.horizontalAdvance(text) / 2.0, midpoint.y() - 6.0);
    } else {
        textOrigin = QPointF(midpoint.x() + 6.0, midpoint.y() - metrics.height() / 2.0);
    }

    painter.save();
    painter.setFont(labelFont);
    painter.setPen(color);
    painter.drawText(textOrigin, text);
    painter.restore();
}

void drawSnapGuide(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                   const SnowOverlayDisplayItem& item) {
    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::overlayProjection(displayInfo);
    const QPointF start = canvasToView(projection, item.snap_start_x, item.snap_start_y);
    const QPointF end = canvasToView(projection, item.snap_end_x, item.snap_end_y);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);

    QPen pen(toQColor(item.snap_color), item.snap_line_width);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    if (item.snap_guide_kind == SNOW_SNAP_GUIDE_GAP && item.snap_gap_dash_length > 0.0 &&
        item.snap_gap_dash_gap > 0.0) {
        pen.setStyle(Qt::CustomDashLine);
        pen.setDashPattern({static_cast<qreal>(item.snap_gap_dash_length),
                            static_cast<qreal>(item.snap_gap_dash_gap)});
    }
    drawSnapGuideStroke(painter, pen, start, end);
    painter.setPen(pen);

    const double markerSize = item.snap_marker_size;
    const std::uint8_t markerCount = qMin<std::uint8_t>(item.snap_marker_count, 2);
    QPointF markers[2] = {
        canvasToView(projection, item.snap_marker0_x, item.snap_marker0_y),
        canvasToView(projection, item.snap_marker1_x, item.snap_marker1_y),
    };

    if (markerCount == 0) {
        if (item.snap_guide_kind == SNOW_SNAP_GUIDE_GAP) {
            drawTickMarker(painter, pen, start, item.snap_guide_axis, markerSize * 1.5);
            drawTickMarker(painter, pen, end, item.snap_guide_axis, markerSize * 1.5);
        } else {
            drawCrossMarker(painter, start, markerSize);
            drawCrossMarker(painter, end, markerSize);
        }
    } else {
        for (std::uint8_t index = 0; index < markerCount; ++index) {
            if (item.snap_guide_kind == SNOW_SNAP_GUIDE_GAP) {
                drawTickMarker(painter, pen, markers[index], item.snap_guide_axis,
                               markerSize * 1.5);
            } else {
                drawCrossMarker(painter, markers[index], markerSize);
            }
        }
    }

    if (item.snap_guide_kind == SNOW_SNAP_GUIDE_GAP && item.snap_has_label != 0) {
        drawGapLabel(painter, item.snap_guide_axis, start, end, item.snap_label,
                     toQColor(item.snap_color));
    }

    painter.restore();
}

void drawOverlayItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                     const SnowOverlayDisplayItem& item) {
    switch (item.kind) {
    case SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT:
        drawOverlayRectItem(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_SNAP_GUIDE:
        drawSnapGuide(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_FOCUS_CONNECTION:
        drawFocusConnectionItem(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_PEN_FILTER_CONTOUR:
        drawPenFilterContourItem(painter, displayInfo, item);
        break;
    }
}

QPainterPath filterClipPath(const SceneDisplayInfo& displayInfo, const SnowCanvasSceneItem& item) {
    const auto projection = snow_canvas_render_geometry::sceneProjection(displayInfo);
    if (item.is_free_draw != 0 && item.arrow_points != nullptr &&
        (item.arrow_point_count >= 2 ||
         (item.filter.filter_type == 7 && item.arrow_point_count == 1)) &&
        item.stroke_width > 0.0) {
        QRectF canvasBounds;
        for (const SnowCanvasSceneItem::PenSegmentChunk& chunk : item.penSegmentChunks()) {
            canvasBounds = canvasBounds.isNull() ? chunk.canvasBounds
                                                 : canvasBounds.united(chunk.canvasBounds);
        }
        if (canvasBounds.isEmpty()) {
            return {};
        }
        const QPointF topLeft = canvasToView(projection, canvasBounds.left(), canvasBounds.top());
        const QPointF bottomRight =
            canvasToView(projection, canvasBounds.right(), canvasBounds.bottom());
        QPainterPath boundsPath;
        boundsPath.addRect(QRectF(topLeft, bottomRight).normalized());
        return boundsPath;
    }
    const QPointF center = canvasToView(projection, item.center_x, item.center_y);
    QPainterPath path;
    path.addRect(QRectF(-item.width * projection.cameraZoom / 2.0,
                        -item.height * projection.cameraZoom / 2.0,
                        item.width * projection.cameraZoom, item.height * projection.cameraZoom));
    QTransform transform;
    transform.translate(center.x(), center.y());
    transform.rotate(item.rotation * kRadiansToDegrees);
    return transform.map(path);
}

snow_canvas_filter_render::Parameters filterParameters(const SceneDisplayInfo& displayInfo,
                                                       const SnowCanvasSceneItem& item,
                                                       qreal devicePixelRatio,
                                                       const QPointF& imageLogicalOrigin) {
    const auto projection = snow_canvas_render_geometry::sceneProjection(displayInfo);
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = item.filter.filter_type;
    parameters.strength = item.filter.strength;
    parameters.logicalBlockSize = item.filter.mosaic_block_size * projection.cameraZoom;
    parameters.logicalSigma = item.filter.blur_sigma * projection.cameraZoom;
    parameters.devicePixelRatio = devicePixelRatio;
    parameters.gridOriginInImage =
        (canvasToView(projection, 0.0, 0.0) - imageLogicalOrigin) * devicePixelRatio;
    return parameters;
}

double filterLogicalSamplingRadius(const SceneDisplayInfo& displayInfo,
                                   const SnowCanvasSceneItem& item) {
    return qMax(0.0, item.filter.sampling_radius) *
           snow_canvas_render_geometry::sceneProjection(displayInfo).cameraZoom;
}

struct PhysicalSurfaceGeometry {
    QRect pixelBounds;
    QPointF logicalOrigin;
};

// A cropped filter surface must use one device-pixel-aligned origin for source
// sampling and presentation, otherwise partial and full renders diverge at fractional DPR.
PhysicalSurfaceGeometry physicalSurfaceGeometry(const QRect& logicalBounds,
                                                qreal devicePixelRatio) {
    const int left = static_cast<int>(std::floor(logicalBounds.left() * devicePixelRatio));
    const int top = static_cast<int>(std::floor(logicalBounds.top() * devicePixelRatio));
    const int right = static_cast<int>(std::ceil((logicalBounds.right() + 1) * devicePixelRatio));
    const int bottom = static_cast<int>(std::ceil((logicalBounds.bottom() + 1) * devicePixelRatio));
    return {
        QRect(left, top, right - left, bottom - top),
        QPointF(left / devicePixelRatio, top / devicePixelRatio),
    };
}

QRect physicalRectForLogicalBounds(const QRectF& logicalBounds, const QRect& surfacePixelBounds,
                                   qreal devicePixelRatio) {
    const int left = qMax(0, static_cast<int>(std::floor(logicalBounds.left() * devicePixelRatio)) -
                                 surfacePixelBounds.left());
    const int top = qMax(0, static_cast<int>(std::floor(logicalBounds.top() * devicePixelRatio)) -
                                surfacePixelBounds.top());
    const int right = qMin(surfacePixelBounds.width(),
                           static_cast<int>(std::ceil(logicalBounds.right() * devicePixelRatio)) -
                               surfacePixelBounds.left());
    const int bottom = qMin(surfacePixelBounds.height(),
                            static_cast<int>(std::ceil(logicalBounds.bottom() * devicePixelRatio)) -
                                surfacePixelBounds.top());
    return QRect(QPoint(left, top), QPoint(right - 1, bottom - 1));
}

bool nearlyEqual(double first, double second) {
    const double scale = qMax(1.0, qMax(std::abs(first), std::abs(second)));
    return std::abs(first - second) <= scale * 1e-8;
}

bool isColorEffect(std::uint32_t type) {
    return type == 2 || type == 3 || type == 6;
}

bool isEmbossEffect(std::uint32_t type) {
    return type == 4;
}

double colorFilterCoverage(const SnowCanvasSceneItem& item) {
    return qBound(0.0, item.opacity, 1.0);
}

double rasterMaskOpacity(double opacity) {
    if (opacity >= 1.0)
        return 1.0;
    struct OpacitySample {
        double requested = -1.0;
        double rasterized = 0.0;
    };
    thread_local OpacitySample previous;
    if (previous.requested == opacity)
        return previous.rasterized;
    // Match the Alpha8 mask's opacity quantization using the same raster operation.
    alignas(quint32) uchar pixel[4]{};
    QImage mask(pixel, 1, 1, 4, QImage::Format_Alpha8);
    QPainter painter(&mask);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setOpacity(opacity);
    QPainterPath path;
    path.addRect(QRectF(0, 0, 1, 1));
    painter.fillPath(path, Qt::white);
    painter.end();
    previous = {opacity, mask.constBits()[0] / 255.0};
    return previous.rasterized;
}

struct SparseMaskScan {
    std::vector<snow_canvas_filter_render::MaskSpan> spans;
    std::vector<QRect> occupiedBlocks;
    std::size_t coveredPixels = 0;
};

template <bool Covered> int skipMaskRun(const uchar* alpha, int column, int width) {
    // Most rectangle masks have long uniform coverage runs, even when opacity
    // varies. Test all eight bytes together before looking for the boundary.
    constexpr std::uint64_t lowBits = 0x0101010101010101ULL;
    constexpr std::uint64_t highBits = 0x8080808080808080ULL;
    while (width - column >= static_cast<int>(sizeof(std::uint64_t))) {
        std::uint64_t bytes;
        std::memcpy(&bytes, alpha + column, sizeof(bytes));
        if constexpr (Covered) {
            if (((bytes - lowBits) & ~bytes & highBits) != 0)
                break;
        } else if (bytes != 0) {
            break;
        }
        column += static_cast<int>(sizeof(bytes));
    }
    while (column < width && (alpha[column] != 0) == Covered)
        ++column;
    return column;
}

SparseMaskScan scanSparseMask(const QImage& mask, const QPoint& origin) {
    SparseMaskScan result;
    const auto blockIndex = [](int coordinate) {
        return coordinate >= 0 ? coordinate / 64 : -((-coordinate + 63) / 64);
    };
    const int firstBlockColumn = blockIndex(origin.x());
    const int firstBlockRow = blockIndex(origin.y());
    const int blockColumnCount = blockIndex(origin.x() + mask.width() - 1) - firstBlockColumn + 1;
    const int blockRowCount = blockIndex(origin.y() + mask.height() - 1) - firstBlockRow + 1;
    std::vector<std::uint8_t> occupied(
        static_cast<std::size_t>(blockColumnCount) * static_cast<std::size_t>(blockRowCount), 0);
    for (int localY = 0; localY < mask.height(); ++localY) {
        const auto* alpha = mask.constScanLine(localY);
        int localX = 0;
        while (localX < mask.width()) {
            localX = skipMaskRun<false>(alpha, localX, mask.width());
            if (localX == mask.width()) {
                break;
            }
            const int begin = localX;
            localX = skipMaskRun<true>(alpha, localX, mask.width());
            result.coveredPixels += static_cast<std::size_t>(localX - begin);
            result.spans.push_back(snow_canvas_filter_render::MaskSpan{
                origin.y() + localY,
                origin.x() + begin,
                origin.x() + localX,
            });
            const int y = origin.y() + localY;
            const int row = blockIndex(y) - firstBlockRow;
            const int firstBlock = blockIndex(origin.x() + begin);
            const int lastBlock = blockIndex(origin.x() + localX - 1);
            for (int block = firstBlock; block <= lastBlock; ++block) {
                occupied[static_cast<std::size_t>(row) *
                             static_cast<std::size_t>(blockColumnCount) +
                         static_cast<std::size_t>(block - firstBlockColumn)] = 1;
            }
        }
    }
    for (int row = 0; row < blockRowCount; ++row) {
        for (int column = 0; column < blockColumnCount; ++column) {
            if (occupied[static_cast<std::size_t>(row) *
                             static_cast<std::size_t>(blockColumnCount) +
                         static_cast<std::size_t>(column)] != 0) {
                result.occupiedBlocks.emplace_back((firstBlockColumn + column) * 64,
                                                   (firstBlockRow + row) * 64, 64, 64);
            }
        }
    }
    return result;
}

int floorTileCoordinate(int pixel) {
    const int quotient = pixel / snow_canvas_pen_mask::kTileSize;
    const int remainder = pixel % snow_canvas_pen_mask::kTileSize;
    return remainder < 0 ? quotient - 1 : quotient;
}

SparseMaskScan compositePenTilesIntoMask(
    QImage& mask, const QRect& maskPixels, const QRect& surfacePixelBounds,
    const std::vector<std::uint32_t>& indices, const SnowCanvasSceneItem* sceneItems,
    const SceneDisplayInfo& displayInfo, qreal devicePixelRatio,
    snow_canvas_pen_mask::PenMaskAtlas& atlas,
    const snow_canvas_filter_render::ExecutionOptions& execution, bool collectMetadata) {
    SparseMaskScan scan;
    const QRect globalMask = maskPixels.translated(surfacePixelBounds.topLeft());
    const int firstTileX = floorTileCoordinate(globalMask.left());
    const int lastTileX = floorTileCoordinate(globalMask.right());
    const int firstTileY = floorTileCoordinate(globalMask.top());
    const int lastTileY = floorTileCoordinate(globalMask.bottom());
    std::array<std::uint8_t, snow_canvas_pen_mask::kTileSize * snow_canvas_pen_mask::kTileSize>
        groupAlpha{};
    for (int tileY = firstTileY; tileY <= lastTileY; ++tileY) {
        for (int tileX = firstTileX; tileX <= lastTileX; ++tileX) {
            const QRect tileGlobal(
                tileX * snow_canvas_pen_mask::kTileSize, tileY * snow_canvas_pen_mask::kTileSize,
                snow_canvas_pen_mask::kTileSize, snow_canvas_pen_mask::kTileSize);
            const QRect overlap = tileGlobal.intersected(globalMask);
            if (overlap.isEmpty())
                continue;
            if (collectMetadata && indices.size() == 1) {
                // This tile is the only contributor. The target mask was cleared,
                // so reuse the exact atlas runs without blending or rescanning.
                const auto tile = atlas.tile(sceneItems[indices.front()], tileX, tileY, displayInfo,
                                             devicePixelRatio, execution);
                if (!tile || !tile->occupied)
                    continue;
                const QPoint localOrigin = tileGlobal.topLeft() - surfacePixelBounds.topLeft();
                const auto spanCount = scan.spans.size();
                for (const auto& span : tile->spans) {
                    const int y = tileGlobal.top() + span.y;
                    const int first = std::max(overlap.left(), tileGlobal.left() + span.beginX);
                    const int end = std::min(overlap.right() + 1, tileGlobal.left() + span.endX);
                    if (y < overlap.top() || y > overlap.bottom() || first >= end)
                        continue;
                    const auto width = static_cast<std::size_t>(end - first);
                    std::memcpy(mask.scanLine(y - globalMask.top()) + (first - globalMask.left()),
                                tile->alpha.constScanLine(span.y) + (first - tileGlobal.left()),
                                width);
                    scan.spans.push_back({localOrigin.y() + span.y,
                                          first - surfacePixelBounds.left(),
                                          end - surfacePixelBounds.left()});
                    scan.coveredPixels += width;
                }
                if (scan.spans.size() != spanCount)
                    scan.occupiedBlocks.push_back(
                        overlap.translated(-surfacePixelBounds.topLeft()));
                continue;
            }
            groupAlpha.fill(0);
            bool occupied = false;
            for (std::uint32_t index : indices) {
                const SnowCanvasSceneItem& item = sceneItems[index];
                if (item.is_free_draw == 0) {
                    continue;
                }
                const std::shared_ptr<const snow_canvas_pen_mask::Tile> tile =
                    atlas.tile(item, tileX, tileY, displayInfo, devicePixelRatio, execution);
                if (!tile || !tile->occupied) {
                    continue;
                }
                occupied = true;
                for (const snow_canvas_pen_mask::RowSpan& span : tile->spans) {
                    const auto* source = tile->alpha.constScanLine(span.y);
                    auto* destination = groupAlpha.data() + static_cast<std::size_t>(span.y) *
                                                                snow_canvas_pen_mask::kTileSize;
                    for (int x = span.beginX; x < span.endX; ++x) {
                        const int alpha = source[x];
                        destination[x] = static_cast<std::uint8_t>(
                            alpha + (destination[x] * (255 - alpha) + 127) / 255);
                    }
                }
            }
            if (!occupied) {
                continue;
            }
            bool tileHasCoverage = false;
            for (int globalY = overlap.top(); globalY <= overlap.bottom(); ++globalY) {
                const int tileLocalY = globalY - tileGlobal.top();
                const int maskLocalY = globalY - globalMask.top();
                auto* destination = mask.scanLine(maskLocalY);
                const auto* source = groupAlpha.data() + static_cast<std::size_t>(tileLocalY) *
                                                             snow_canvas_pen_mask::kTileSize;
                int globalX = overlap.left();
                while (globalX <= overlap.right()) {
                    const int tileLocalX = globalX - tileGlobal.left();
                    const int alpha = source[tileLocalX];
                    if (alpha == 0) {
                        ++globalX;
                        continue;
                    }
                    const int beginGlobalX = globalX;
                    while (globalX <= overlap.right()) {
                        const int sourceX = globalX - tileGlobal.left();
                        const int destinationX = globalX - globalMask.left();
                        const int sourceAlpha = source[sourceX];
                        if (sourceAlpha == 0) {
                            break;
                        }
                        destination[destinationX] = static_cast<std::uint8_t>(
                            sourceAlpha +
                            (destination[destinationX] * (255 - sourceAlpha) + 127) / 255);
                        ++globalX;
                    }
                    tileHasCoverage = true;
                    if (collectMetadata) {
                        scan.spans.push_back(snow_canvas_filter_render::MaskSpan{
                            maskPixels.top() + maskLocalY,
                            maskPixels.left() + beginGlobalX - globalMask.left(),
                            maskPixels.left() + globalX - globalMask.left(),
                        });
                        scan.coveredPixels += static_cast<std::size_t>(globalX - beginGlobalX);
                    }
                }
            }
            if (collectMetadata && tileHasCoverage) {
                scan.occupiedBlocks.push_back(overlap.translated(-surfacePixelBounds.topLeft()));
            }
        }
    }
    return scan;
}

bool applyPenTilesDirect(const QImage& source, QImage& destination, const QRect& maskPixels,
                         const QRect& surfacePixelBounds, const std::vector<std::uint32_t>& indices,
                         const SnowCanvasSceneItem* sceneItems, const SceneDisplayInfo& displayInfo,
                         qreal devicePixelRatio, snow_canvas_pen_mask::PenMaskAtlas& atlas,
                         const snow_canvas_filter_render::Parameters& parameters,
                         snow_canvas_filter_render::RenderWorkspace& workspace,
                         const snow_canvas_filter_render::ExecutionOptions& execution,
                         std::size_t* coveredPixels, std::size_t* boundingPixels) {
    // Pen masks are dispatched one atlas tile at a time. Spatial effects must keep sampling the
    // image from before the first tile was applied; otherwise later tiles read earlier results and
    // expose the 64-pixel atlas grid. Pointwise effects can safely avoid this copy.
    QImage immutableSource;
    const QImage* sampledSource = &source;
    if (snow_canvas_filter_render::samplingRadiusPixels(parameters) > 0 &&
        source.constBits() == destination.constBits()) {
        immutableSource = source;
        if (!snowCanvasDetachImage(destination, workspace.ownsWritablePixels(destination))) {
            return false;
        }
        sampledSource = &immutableSource;
    }
    const QRect globalMask = maskPixels.translated(surfacePixelBounds.topLeft());
    const int firstTileX = floorTileCoordinate(globalMask.left());
    const int lastTileX = floorTileCoordinate(globalMask.right());
    const int firstTileY = floorTileCoordinate(globalMask.top());
    const int lastTileY = floorTileCoordinate(globalMask.bottom());
    std::array<std::uint8_t, snow_canvas_pen_mask::kTileSize * snow_canvas_pen_mask::kTileSize>
        groupAlpha{};
    const bool singleFilter = indices.size() == 1;
    bool appliedAny = false;
    for (int tileY = firstTileY; tileY <= lastTileY; ++tileY) {
        for (int tileX = firstTileX; tileX <= lastTileX; ++tileX) {
            const QRect tileGlobal(
                tileX * snow_canvas_pen_mask::kTileSize, tileY * snow_canvas_pen_mask::kTileSize,
                snow_canvas_pen_mask::kTileSize, snow_canvas_pen_mask::kTileSize);
            const QRect overlap = tileGlobal.intersected(globalMask);
            if (overlap.isEmpty()) {
                continue;
            }
            const QPoint maskOrigin = tileGlobal.topLeft() - surfacePixelBounds.topLeft();
            const QRect destinationPixels = overlap.translated(-surfacePixelBounds.topLeft());
            std::vector<snow_canvas_filter_render::MaskSpan> spans;
            std::size_t tileCoveredPixels = 0;
            QImage tileMask;
            if (singleFilter) {
                const auto tile = atlas.tile(sceneItems[indices.front()], tileX, tileY, displayInfo,
                                             devicePixelRatio, execution);
                if (!tile || !tile->occupied)
                    continue;
                spans.reserve(tile->spans.size());
                for (const auto& span : tile->spans) {
                    const int y = maskOrigin.y() + span.y;
                    const int first =
                        std::max(destinationPixels.left(), maskOrigin.x() + span.beginX);
                    const int end =
                        std::min(destinationPixels.right() + 1, maskOrigin.x() + span.endX);
                    if (y < destinationPixels.top() || y > destinationPixels.bottom() ||
                        first >= end)
                        continue;
                    spans.push_back({y, first, end});
                    tileCoveredPixels += static_cast<std::size_t>(end - first);
                }
                tileMask = tile->alpha;
            } else {
                groupAlpha.fill(0);
                bool occupied = false;
                for (std::uint32_t index : indices) {
                    const std::shared_ptr<const snow_canvas_pen_mask::Tile> tile = atlas.tile(
                        sceneItems[index], tileX, tileY, displayInfo, devicePixelRatio, execution);
                    if (!tile || !tile->occupied) {
                        continue;
                    }
                    occupied = true;
                    for (const snow_canvas_pen_mask::RowSpan& span : tile->spans) {
                        const auto* sourceAlpha = tile->alpha.constScanLine(span.y);
                        auto* destinationAlpha =
                            groupAlpha.data() +
                            static_cast<std::size_t>(span.y) * snow_canvas_pen_mask::kTileSize;
                        for (int x = span.beginX; x < span.endX; ++x) {
                            const int alpha = sourceAlpha[x];
                            destinationAlpha[x] = static_cast<std::uint8_t>(
                                alpha + (destinationAlpha[x] * (255 - alpha) + 127) / 255);
                        }
                    }
                }
                if (!occupied) {
                    continue;
                }
                for (int globalY = overlap.top(); globalY <= overlap.bottom(); ++globalY) {
                    const int localY = globalY - tileGlobal.top();
                    const auto* alpha = groupAlpha.data() + static_cast<std::size_t>(localY) *
                                                                snow_canvas_pen_mask::kTileSize;
                    int globalX = overlap.left();
                    while (globalX <= overlap.right()) {
                        while (globalX <= overlap.right() &&
                               alpha[globalX - tileGlobal.left()] == 0) {
                            ++globalX;
                        }
                        if (globalX > overlap.right()) {
                            break;
                        }
                        const int begin = globalX;
                        while (globalX <= overlap.right() &&
                               alpha[globalX - tileGlobal.left()] != 0) {
                            ++globalX;
                        }
                        spans.push_back(snow_canvas_filter_render::MaskSpan{
                            globalY - surfacePixelBounds.top(),
                            begin - surfacePixelBounds.left(),
                            globalX - surfacePixelBounds.left(),
                        });
                        tileCoveredPixels += static_cast<std::size_t>(globalX - begin);
                    }
                }
                tileMask = QImage(groupAlpha.data(), snow_canvas_pen_mask::kTileSize,
                                  snow_canvas_pen_mask::kTileSize, snow_canvas_pen_mask::kTileSize,
                                  QImage::Format_Alpha8);
            }
            if (spans.empty())
                continue;
            const std::vector<QRect> occupiedBlocks{destinationPixels};
            bool tileApplied = false;
            if (!execution.forceDenseMask) {
                tileApplied = snow_canvas_filter_render::applyMaskedSparse(
                    *sampledSource, destination, tileMask, maskOrigin, destinationPixels, spans,
                    occupiedBlocks, parameters, &workspace, execution);
            }
            if (!tileApplied) {
                tileApplied = snow_canvas_filter_render::applyMasked(
                    *sampledSource, destination, tileMask, maskOrigin, destinationPixels,
                    parameters, &workspace, execution);
            }
            if (!tileApplied) {
                return false;
            }
            appliedAny = true;
            if (coveredPixels != nullptr) {
                *coveredPixels += tileCoveredPixels;
            }
            if (boundingPixels != nullptr) {
                *boundingPixels += static_cast<std::size_t>(overlap.width()) *
                                   static_cast<std::size_t>(overlap.height());
            }
        }
    }
    return appliedAny;
}

const SnowCanvasSceneItem* textItemForHoverOverlay(const SnowCanvasOverlayItem& overlay,
                                                   const SnowCanvasSceneItem* sceneItems,
                                                   std::uint32_t sceneItemCount) {
    if (overlay.rect_kind != SNOW_OVERLAY_RECT_TEXT_HOVER_UNDERLINE || sceneItems == nullptr) {
        return nullptr;
    }
    // Hit testing resolves the topmost item, which is the last matching scene
    // item when otherwise-identical text elements overlap.
    for (std::uint32_t index = sceneItemCount; index > 0; --index) {
        const SnowCanvasSceneItem& item = sceneItems[index - 1];
        if (item.kind == SNOW_SCENE_DISPLAY_ITEM_TEXT &&
            nearlyEqual(item.center_x, overlay.center_x) &&
            nearlyEqual(item.center_y, overlay.center_y) &&
            nearlyEqual(item.width, overlay.width) && nearlyEqual(item.height, overlay.height) &&
            nearlyEqual(item.rotation, overlay.rotation)) {
            return &item;
        }
    }
    return nullptr;
}

bool drawTextHoverOverlay(QPainter& painter, const SceneDisplayInfo* sceneDisplayInfo,
                          const SnowCanvasSceneItem* sceneItems, std::uint32_t sceneItemCount,
                          const SnowCanvasOverlayItem& overlay) {
    if (sceneDisplayInfo == nullptr) {
        return false;
    }
    const SnowCanvasSceneItem* item = textItemForHoverOverlay(overlay, sceneItems, sceneItemCount);
    if (item == nullptr) {
        return false;
    }

    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::sceneProjection(*sceneDisplayInfo);
    const double zoom = projection.cameraZoom;
    if (!(zoom > 0.0)) {
        return false;
    }
    const QPointF center = canvasToView(projection, item->center_x, item->center_y);
    const QRectF localRect(-item->width * zoom / 2.0, -item->height * zoom / 2.0,
                           item->width * zoom, item->height * zoom);

    painter.save();
    painter.translate(center);
    painter.rotate(item->rotation * kRadiansToDegrees);
    snow_canvas_text_render::drawHoverUnderlines(painter, *item, painter.font(), localRect, zoom,
                                                 toQColor(overlay.stroke),
                                                 overlay.stroke_width * zoom);
    painter.restore();
    return true;
}

} // namespace

namespace {
void renderSceneItemsImpl(const SceneRenderRequest& request);
}

QColor toQColor(const SnowColorRgba8& color) {
    return QColor(color.r, color.g, color.b, color.a);
}

namespace {
bool sameId(SnowElementId left, SnowElementId right) {
    return left.index == right.index && left.generation == right.generation;
}
bool ordinaryFilter(const SnowCanvasSceneItem& item) {
    return item.kind == SNOW_SCENE_DISPLAY_ITEM_FILTER && item.filter.filter_type != 5 &&
           item.filter.filter_type != 7;
}
bool sameEffect(const SnowFilterRenderSpec& a, const SnowFilterRenderSpec& b) {
    return a.filter_type == b.filter_type && a.strength == b.strength &&
           a.mosaic_block_size == b.mosaic_block_size && a.blur_sigma == b.blur_sigma &&
           a.sampling_radius == b.sampling_radius;
}
bool sameResolvedEffect(const SnowCanvasSceneItem& a, const SnowCanvasSceneItem& b,
                        const SceneDisplayInfo& info, double dpr) {
    if (a.filter.filter_type != b.filter.filter_type) {
        return false;
    }
    if (a.filter.filter_type == 0) {
        return qMax(1, qRound(a.filter.mosaic_block_size * info.camera_zoom * dpr)) ==
               qMax(1, qRound(b.filter.mosaic_block_size * info.camera_zoom * dpr));
    }
    if (a.filter.filter_type == 1) {
        const auto left =
            snow_canvas_filter_render::gaussianBlurPlan(filterParameters(info, a, dpr, {}));
        const auto right =
            snow_canvas_filter_render::gaussianBlurPlan(filterParameters(info, b, dpr, {}));
        return left == right;
    }
    if (a.filter.filter_type == 2 || a.filter.filter_type == 3) {
        return true;
    }
    return sameEffect(a.filter, b.filter);
}
std::uint64_t passFingerprint(SnowElementId id) {
    return (static_cast<std::uint64_t>(id.generation) << 32) | id.index;
}
} // namespace

std::vector<SnowSceneRenderRun> buildUnculledRenderPlan(const SnowCanvasSceneItem* items,
                                                        std::uint32_t count,
                                                        const SceneDisplayInfo& info, double dpr) {
    std::vector<SnowSceneRenderRun> runs;
    SnowElementId source{};
    for (std::uint32_t i = 0; items != nullptr && i < count; ++i) {
        if (!ordinaryFilter(items[i])) {
            continue;
        }
        // Real elements retain their complete identity. Legacy direct fixtures leave
        // generation zero, so give those items distinct, list-local identities.
        const SnowElementId id =
            items[i].element_id.generation != 0 ? items[i].element_id : SnowElementId{i, 0};
        if (i == 0 || !ordinaryFilter(items[i - 1])) {
            source = id;
        }
        if (!runs.empty() && runs.back().start + runs.back().count == i &&
            sameId(runs.back().source_pass, source) &&
            sameResolvedEffect(items[i - 1], items[i], info, dpr)) {
            ++runs.back().count;
        } else {
            runs.push_back(SnowSceneRenderRun{source, id, i, 1});
        }
    }
    return runs;
}

bool validateRenderPlan(const std::vector<SnowSceneRenderRun>& runs,
                        const SnowCanvasSceneItem* items, std::uint32_t count) {
    std::uint32_t next = 0;
    if (items == nullptr && count != 0) {
        return false;
    }
    std::unordered_set<std::uint64_t> completedSources;
    std::unordered_set<std::uint64_t> effects;
    SnowElementId previousSource{};
    bool hasPrevious = false;
    for (const auto& run : runs) {
        if (items == nullptr || run.count == 0 || run.start < next || run.start > count ||
            run.count > count - run.start) {
            return false;
        }
        for (std::uint32_t i = next; i < run.start; ++i) {
            if (ordinaryFilter(items[i])) {
                return false;
            }
        }
        if (hasPrevious && sameId(previousSource, run.source_pass) && run.start != next) {
            return false;
        }
        if (!hasPrevious || !sameId(previousSource, run.source_pass)) {
            if (!completedSources.insert(passFingerprint(run.source_pass)).second) {
                return false;
            }
        }
        if (!effects.insert(passFingerprint(run.effect_run)).second) {
            return false;
        }
        for (std::uint32_t i = run.start; i < run.start + run.count; ++i) {
            if (!ordinaryFilter(items[i]) ||
                !sameEffect(items[run.start].filter, items[i].filter)) {
                return false;
            }
        }
        next = run.start + run.count;
        previousSource = run.source_pass;
        hasPrevious = true;
    }
    for (std::uint32_t i = next; items != nullptr && i < count; ++i) {
        if (ordinaryFilter(items[i])) {
            return false;
        }
    }
    return true;
}

void prepareExecutionPlan(SceneExecutionPlan& plan, const SnowCanvasSceneItem* items,
                          std::uint32_t count, const SceneDisplayInfo& info, double dpr,
                          const std::vector<SnowSceneRenderRun>& runs, std::uint64_t revision) {
    const auto builds = plan.buildCount + 1;
    plan = {};
    plan.buildCount = builds;
    plan.revision = revision;
    plan.dpr = dpr;
    plan.filterForItem.assign(count, -1);
    plan.passForItem.assign(count, -1);
    const QRectF viewport(0, 0, info.surface_width, info.surface_height);
    const auto cachedFilter = [&](std::uint32_t index) -> const FilterFrameInfo& {
        return plan.filter(index);
    };
    const double devicePixelRatio = dpr;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& item = items[index];
        if (item.kind != SNOW_SCENE_DISPLAY_ITEM_FILTER || item.filter.filter_type != 7) {
            continue;
        }
        if (plan.restorationIndices.empty()) {
            plan.restorationForItem.assign(count, -1);
        }
        plan.restorationIndices.push_back(index);
        plan.restorationForItem[index] = static_cast<int>(plan.restorations.size());
        auto& cached = plan.restorations.emplace_back();
        const bool valid = item.is_free_draw != 0
                               ? item.arrow_points != nullptr && item.arrow_point_count >= 1 &&
                                     item.stroke_width > 0.0
                               : item.width > 0.0 && item.height > 0.0;
        if (!valid) {
            continue;
        }
        cached.clipPath = filterClipPath(info, item);
        cached.logicalBounds = cached.clipPath.boundingRect();
        if (item.is_free_draw != 0) {
            const double aaOutset = 0.5 / dpr;
            cached.logicalBounds.adjust(-aaOutset, -aaOutset, aaOutset, aaOutset);
        }
        cached.effective = cached.logicalBounds.intersects(viewport);
        cached.axisAlignedRect = item.is_free_draw == 0 && std::abs(item.rotation) <= 1e-12;
        const auto aligned = [dpr](double value) {
            return nearlyEqual(value * dpr, std::round(value * dpr));
        };
        cached.devicePixelAlignedRect =
            cached.axisAlignedRect && aligned(cached.logicalBounds.left()) &&
            aligned(cached.logicalBounds.top()) && aligned(cached.logicalBounds.right()) &&
            aligned(cached.logicalBounds.bottom());
    }
    for (const auto& run : runs) {
        if (plan.passes.empty() || !sameId(plan.passes.back().id, run.source_pass)) {
            plan.passes.push_back(SourcePass{run.source_pass, run.start, run.start, {}});
        }
        auto& pass = plan.passes.back();
        pass.end = run.start + run.count;
        EffectGroup group;
        const auto& spec = items[run.start].filter;
        group.type = spec.filter_type;
        group.blockPixels = qMax(1, qRound(spec.mosaic_block_size * info.camera_zoom * dpr));
        if (group.type == 1) {
            group.gaussianPlan = snow_canvas_filter_render::gaussianBlurPlan(
                filterParameters(info, items[run.start], dpr, {}));
        } else if (isEmbossEffect(group.type)) {
            group.strength = spec.strength;
            group.samplingRadiusPixels = snow_canvas_filter_render::samplingRadiusPixels(
                filterParameters(info, items[run.start], dpr, {}));
        }
        for (std::uint32_t index = run.start; index < pass.end; ++index) {
            plan.passForItem[index] = static_cast<int>(plan.passes.size() - 1);
            plan.filterIndices.push_back(index);
            const auto& item = items[index];
            plan.filterForItem[index] = static_cast<int>(plan.filters.size());
            auto& cached = plan.filters.emplace_back();
            const bool valid = item.is_free_draw != 0
                                   ? item.arrow_points != nullptr && item.arrow_point_count >= 2 &&
                                         item.stroke_width > 0.0
                                   : item.width > 0 && item.height > 0;
            if (!valid || item.opacity <= 0) {
                continue;
            }
            cached.logicalSamplingRadius =
                item.filter.filter_type == 1
                    ? qCeil(snow_canvas_filter_render::samplingRadiusPixels(
                                filterParameters(info, item, dpr, {})) /
                            dpr)
                    : qCeil(filterLogicalSamplingRadius(info, item));
            cached.clipPath = filterClipPath(info, item);
            cached.logicalBounds = cached.clipPath.boundingRect();
            cached.effective = cached.logicalBounds.intersects(viewport);
            cached.axisAlignedRect = item.is_free_draw == 0 && std::abs(item.rotation) <= 1e-12;
            const auto aligned = [dpr, mosaic = item.filter.filter_type == 0](double x) {
                const double pixel = x * dpr;
                const double rounded = std::round(pixel);
                // The mosaic mask can exclude the extra pixel added by floor or ceil.
                return mosaic ? pixel == rounded : nearlyEqual(pixel, rounded);
            };
            cached.devicePixelAlignedRect =
                cached.axisAlignedRect && aligned(cached.logicalBounds.left()) &&
                aligned(cached.logicalBounds.top()) && aligned(cached.logicalBounds.right()) &&
                aligned(cached.logicalBounds.bottom());
            if (cached.effective) {
                group.indices.push_back(index);
            }
        }
        if (group.indices.empty()) {
            continue;
        }
        std::vector<EffectGroup> groups{std::move(group)};
        std::vector<EffectGroup> spatialGroups;
        for (const EffectGroup& effect : groups) {
            std::vector<EffectGroup> pending;
            pending.reserve(effect.indices.size());
            EffectGroup parameters = effect;
            parameters.indices.clear();
            for (std::uint32_t filterIndex : effect.indices) {
                EffectGroup subgroup = parameters;
                subgroup.indices = {filterIndex};
                pending.push_back(std::move(subgroup));
            }
            bool merged = false;
            do {
                merged = false;
                for (std::size_t left = 0; left < pending.size() && !merged; ++left) {
                    QRectF leftBounds;
                    for (std::uint32_t filterIndex : pending[left].indices) {
                        leftBounds =
                            leftBounds.isNull()
                                ? cachedFilter(filterIndex).logicalBounds
                                : leftBounds.united(cachedFilter(filterIndex).logicalBounds);
                    }
                    const double physicalOutset =
                        effect.type == 1 ? effect.gaussianPlan.physicalSupportRadius + 0.5
                        : isEmbossEffect(effect.type) ? effect.samplingRadiusPixels + 0.5
                                                      : 0.5;
                    const double logicalOutset = physicalOutset / devicePixelRatio;
                    const QRectF leftSource = leftBounds.adjusted(-logicalOutset, -logicalOutset,
                                                                  logicalOutset, logicalOutset);
                    for (std::size_t right = left + 1; right < pending.size(); ++right) {
                        QRectF rightBounds;
                        for (std::uint32_t filterIndex : pending[right].indices) {
                            rightBounds =
                                rightBounds.isNull()
                                    ? cachedFilter(filterIndex).logicalBounds
                                    : rightBounds.united(cachedFilter(filterIndex).logicalBounds);
                        }
                        const QRectF rightSource = rightBounds.adjusted(
                            -logicalOutset, -logicalOutset, logicalOutset, logicalOutset);
                        if (!leftSource.intersects(rightSource)) {
                            continue;
                        }
                        pending[left].indices.insert(pending[left].indices.end(),
                                                     pending[right].indices.begin(),
                                                     pending[right].indices.end());
                        pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(right));
                        merged = true;
                        break;
                    }
                }
            } while (merged);
            spatialGroups.insert(spatialGroups.end(), std::make_move_iterator(pending.begin()),
                                 std::make_move_iterator(pending.end()));
        }
        groups = std::move(spatialGroups);

        pass.groups.insert(pass.groups.end(), std::make_move_iterator(groups.begin()),
                           std::make_move_iterator(groups.end()));
    }
}

namespace {
const SceneExecutionPlan& resolveExecutionPlan(const SceneRenderRequest& request,
                                               SceneExecutionPlan& local,
                                               std::uint64_t& planningNanoseconds) {
    StageTimer planningTimer(planningNanoseconds);
    if (request.executionPlan != nullptr) {
        return *request.executionPlan;
    }
    const double dpr = request.painter->device() != nullptr
                           ? qMax(1.0, request.painter->device()->devicePixelRatioF())
                           : 1.0;
    if (request.displayCache != nullptr) {
        return request.displayCache->executionPlan(dpr);
    }
    const auto runs = request.renderPlan != nullptr
                          ? *request.renderPlan
                          : buildUnculledRenderPlan(request.sceneItems, request.sceneItemCount,
                                                    *request.displayInfo, dpr);
    prepareExecutionPlan(local, request.sceneItems, request.sceneItemCount, *request.displayInfo,
                         dpr, runs, 0);
    return local;
}
} // namespace

QRegion sceneDamageThroughFilters(const SceneExecutionPlan& plan, const QRegion& backdropDamage,
                                  const std::vector<SceneItemDamage>& itemDamage) {
    QRegion affected = backdropDamage;
    auto nextItem = itemDamage.begin();
    for (const auto& pass : plan.passes) {
        while (nextItem != itemDamage.end() && nextItem->index < pass.start) {
            affected += nextItem->region;
            ++nextItem;
        }
        const QRegion entering = affected;
        for (auto index = pass.start; index < pass.end; ++index) {
            const auto& filter = plan.filter(index);
            if (!filter.effective)
                continue;
            const QRect output =
                snow_canvas_render_geometry::alignedRectForBounds(filter.logicalBounds);
            const int radius = filter.logicalSamplingRadius + 1;
            for (const QRect& rect : entering)
                affected += rect.adjusted(-radius, -radius, radius, radius).intersected(output);
        }
    }
    for (; nextItem != itemDamage.end(); ++nextItem)
        affected += nextItem->region;
    return affected;
}

void renderSpotlightBackdrop(QPainter& painter, const SceneRenderRequest& request,
                             const QRegion& exposedRegion) {
    if (request.spotlightInfo == nullptr)
        return;
    const auto& info = *request.displayInfo;
    const qreal zoom = info.camera_zoom > 0.0 ? info.camera_zoom : 1.0;
    const QTransform canvasToView(zoom, 0, 0, zoom,
                                  info.surface_width / 2 - info.camera_center_x * zoom,
                                  info.surface_height / 2 - info.camera_center_y * zoom);
    const QRectF area = request.hasSpotlightRenderArea
                            ? canvasToView.mapRect(request.spotlightRenderArea)
                            : QRectF(0, 0, info.surface_width, info.surface_height);
    snow_canvas_spotlight_renderer::render(painter, info, *request.spotlightInfo,
                                           request.spotlightCutouts, request.spotlightCutoutCount,
                                           area, exposedRegion);
}

std::uint64_t spotlightFingerprint(const SceneRenderRequest& request) {
    if (!request.spotlightInfo ||
        !snow_canvas_spotlight_renderer::isVisible(*request.spotlightInfo))
        return 0;
    const auto& info = *request.spotlightInfo;
    std::uint64_t hash = 1469598103934665603ULL;
    for (auto channel : {info.color.r, info.color.g, info.color.b, info.color.a})
        hash = filterTileHashAppend(hash, channel);
    hash = filterTileHashDouble(hash, info.opacity);
    hash = filterTileHashAppend(hash, request.hasSpotlightRenderArea);
    if (request.hasSpotlightRenderArea) {
        for (double value :
             {request.spotlightRenderArea.x(), request.spotlightRenderArea.y(),
              request.spotlightRenderArea.width(), request.spotlightRenderArea.height()})
            hash = filterTileHashDouble(hash, value);
    }
    hash = filterTileHashAppend(hash, request.spotlightCutoutCount);
    for (std::uint32_t i = 0; i < request.spotlightCutoutCount; ++i) {
        const auto& cutout = request.spotlightCutouts[i];
        hash = filterTileHashAppend(hash, cutout.shape);
        for (double value :
             {cutout.center_x, cutout.center_y, cutout.width, cutout.height, cutout.rotation,
              cutout.corner_radii.top_left, cutout.corner_radii.top_right,
              cutout.corner_radii.bottom_right, cutout.corner_radii.bottom_left})
            hash = filterTileHashDouble(hash, value);
    }
    return hash;
}

void copyPainterFontAndHints(QPainter& destination, const QPainter& source) {
    const QPainter::RenderHints hints = source.renderHints();
    destination.setFont(source.font());
    // setRenderHints enables flags without clearing a new painter's defaults.
    destination.setRenderHints(destination.renderHints(), false);
    destination.setRenderHints(hints);
}

void renderSceneItems(const SceneRenderRequest& request) {
    if (request.painter == nullptr || request.displayInfo == nullptr) {
        return;
    }
    const auto previousBuilds =
        request.displayCache != nullptr ? request.displayCache->executionPlanBuildCount() : 0;
    std::uint64_t planningNanoseconds = 0;
    SceneExecutionPlan local;
    SceneRenderRequest prepared = request;
    prepared.executionPlan = &resolveExecutionPlan(request, local, planningNanoseconds);
    if (prepared.enableFilterTileCache)
        prepared.filterTileContentKey = filterSourceContentKey(request);
    renderSceneItemsImpl(prepared);
    g_filterDiagnostics.planningNanoseconds += planningNanoseconds;
    g_filterDiagnostics.executionPlanBuildCount +=
        local.buildCount + (request.displayCache != nullptr
                                ? request.displayCache->executionPlanBuildCount() - previousBuilds
                                : 0);
    if (request.diagnostics != nullptr) {
        *request.diagnostics = g_filterDiagnostics;
    }
}

void renderSceneItemsTiled(const SceneRenderRequest& request) {
    if (request.painter == nullptr || request.displayInfo == nullptr ||
        request.sceneItems == nullptr || request.sceneItemCount == 0 ||
        request.exposedRegion.isEmpty() || request.cacheNamespace == nullptr) {
        renderSceneItems(request);
        return;
    }

    const qreal dpr = request.painter->device() != nullptr
                          ? qMax<qreal>(1.0, request.painter->device()->devicePixelRatioF())
                          : 1.0;
    const QSize logicalSize(qMax(1, qRound(request.displayInfo->surface_width)),
                            qMax(1, qRound(request.displayInfo->surface_height)));
    const QSize physicalSize(qCeil(logicalSize.width() * dpr), qCeil(logicalSize.height() * dpr));
    if (physicalSize.isEmpty()) {
        return;
    }

    const auto previousBuilds =
        request.displayCache != nullptr ? request.displayCache->executionPlanBuildCount() : 0;
    std::uint64_t planningNanoseconds = 0;
    SceneExecutionPlan localPlan;
    const SceneExecutionPlan& executionPlan =
        resolveExecutionPlan(request, localPlan, planningNanoseconds);
    if (executionPlan.filterIndices.empty() && executionPlan.restorationIndices.empty()) {
        SceneRenderRequest prepared = request;
        prepared.executionPlan = &executionPlan;
        renderSceneItems(prepared);
        g_filterDiagnostics.planningNanoseconds += planningNanoseconds;
        g_filterDiagnostics.executionPlanBuildCount +=
            localPlan.buildCount +
            (request.displayCache != nullptr
                 ? request.displayCache->executionPlanBuildCount() - previousBuilds
                 : 0);
        if (request.diagnostics != nullptr) {
            *request.diagnostics = g_filterDiagnostics;
        }
        return;
    }
    FilterRenderDiagnostics aggregateDiagnostics;
    const QRect exposedBounds = request.exposedRegion.boundingRect();
    const int firstTileX = std::max(0, qFloor(exposedBounds.left() * dpr) /
                                           snow_canvas_filter_tile_cache::kTilePhysicalSize);
    const int firstTileY = std::max(0, qFloor(exposedBounds.top() * dpr) /
                                           snow_canvas_filter_tile_cache::kTilePhysicalSize);
    // QRect's inclusive right/bottom omit part of the final logical pixel at fractional DPR.
    const int lastTileX =
        std::max(firstTileX, (qCeil((exposedBounds.x() + exposedBounds.width()) * dpr) - 1) /
                                 snow_canvas_filter_tile_cache::kTilePhysicalSize);
    const int lastTileY =
        std::max(firstTileY, (qCeil((exposedBounds.y() + exposedBounds.height()) * dpr) - 1) /
                                 snow_canvas_filter_tile_cache::kTilePhysicalSize);
    const auto contentKey = filterSourceContentKey(request);

    for (int tileY = firstTileY; tileY <= lastTileY; ++tileY) {
        for (int tileX = firstTileX; tileX <= lastTileX; ++tileX) {
            const QRect physicalRect(
                tileX * snow_canvas_filter_tile_cache::kTilePhysicalSize,
                tileY * snow_canvas_filter_tile_cache::kTilePhysicalSize,
                std::min(snow_canvas_filter_tile_cache::kTilePhysicalSize,
                         physicalSize.width() -
                             tileX * snow_canvas_filter_tile_cache::kTilePhysicalSize),
                std::min(snow_canvas_filter_tile_cache::kTilePhysicalSize,
                         physicalSize.height() -
                             tileY * snow_canvas_filter_tile_cache::kTilePhysicalSize));
            if (physicalRect.isEmpty()) {
                continue;
            }
            // Round the edges together: rounding the origin down and the size up separately
            // can clip the last physical row/column of a tile at fractional DPR.
            const QRect logicalRect =
                QRectF(physicalRect.x() / dpr, physicalRect.y() / dpr, physicalRect.width() / dpr,
                       physicalRect.height() / dpr)
                    .toAlignedRect();
            // Sparse damage can surround unchanged interior tiles. Skip their surfaces and
            // filter replay while retaining complete sampling tiles wherever damage intersects.
            if (!request.exposedRegion.intersects(logicalRect)) {
                continue;
            }
            QImage tileImage;
            try {
                tileImage = QImage(physicalRect.size(), QImage::Format_ARGB32_Premultiplied);
            } catch (const std::bad_alloc&) {
                continue;
            }
            if (tileImage.isNull()) {
                continue;
            }
            tileImage.setDevicePixelRatio(dpr);
            tileImage.fill(request.clearBackgroundEnabled
                               ? toQColor(request.displayInfo->clear_color)
                               : Qt::transparent);
            QPainter tilePainter(&tileImage);
            copyPainterFontAndHints(tilePainter, *request.painter);
            tilePainter.translate(-physicalRect.left() / dpr, -physicalRect.top() / dpr);
            tilePainter.setClipRegion(QRegion(logicalRect));
            SceneRenderRequest tiled = request;
            tiled.painter = &tilePainter;
            tiled.executionPlan = &executionPlan;
            tiled.exposedRegion = QRegion(logicalRect);
            SnowCanvasRenderContext tileContext;
            if (request.backgroundContext != nullptr) {
                tileContext = *request.backgroundContext;
                tileContext.exposedRegion = QRegion(logicalRect);
                tileContext.devicePixelRatio = dpr;
                tiled.backgroundContext = &tileContext;
            }
            tiled.enableFilterTileCache = true;
            tiled.filterTileCoordinate = QPoint(tileX, tileY);
            tiled.filterTileContentKey = contentKey;
            renderSceneItemsImpl(tiled);
            accumulateFilterRenderDiagnostics(aggregateDiagnostics,
                                              filterRenderDiagnosticsForCurrentThread());
            tilePainter.end();
            request.painter->save();
            request.painter->setClipRegion(request.exposedRegion, Qt::IntersectClip);
            if (!executionPlan.restorationIndices.empty()) {
                request.painter->setCompositionMode(QPainter::CompositionMode_Source);
            }
            request.painter->drawImage(QPointF(physicalRect.left() / dpr, physicalRect.top() / dpr),
                                       tileImage);
            request.painter->restore();
        }
    }

    const auto retainedDiagnostics = snow_canvas_filter_tile_cache::takeDiagnostics();
    g_filterDiagnostics = aggregateDiagnostics;
    g_filterDiagnostics.planningNanoseconds += planningNanoseconds;
    g_filterDiagnostics.executionPlanBuildCount +=
        localPlan.buildCount +
        (request.displayCache != nullptr
             ? request.displayCache->executionPlanBuildCount() - previousBuilds
             : 0);
    g_filterDiagnostics.sourceTileHits += retainedDiagnostics.hits;
    g_filterDiagnostics.sourceTileMisses += retainedDiagnostics.misses;
    g_filterDiagnostics.sourceTileEvictions += retainedDiagnostics.evictions;
    g_filterDiagnostics.sourceTileCandidates +=
        retainedDiagnostics.hits + retainedDiagnostics.misses;
    g_filterDiagnostics.sourceTileVisits += retainedDiagnostics.hits + retainedDiagnostics.misses;
    g_filterDiagnostics.sourceDependencyInvalidations +=
        retainedDiagnostics.dependencyInvalidations;
    g_filterDiagnostics.retainedSourceBytes = retainedDiagnostics.retainedBytes;
    if (request.diagnostics != nullptr) {
        *request.diagnostics = g_filterDiagnostics;
    }
}

namespace {
void renderSceneItemsImpl(const SceneRenderRequest& request) {
    const void* cacheNamespace =
        request.cacheNamespace != nullptr ? request.cacheNamespace : request.displayCache;
    QPainter& painter = *request.painter;
    const SceneDisplayInfo& displayInfo = *request.displayInfo;
    const SnowCanvasSceneItem* sceneItems = request.sceneItems;
    const std::uint32_t sceneItemCount = request.sceneItemCount;
    const QRegion& exposedRegion = request.exposedRegion;
    const std::uint32_t* candidateIndices = request.candidateIndices;
    const std::uint32_t candidateCount = request.candidateCount;
    const QImage* backgroundImage = request.backgroundImage;
    SnowCanvasCustomRenderer* backgroundRenderer = request.backgroundRenderer;
    const SnowCanvasRenderContext* backgroundContext = request.backgroundContext;
    const SnowCanvasDisplayCache* displayCache = request.displayCache;
    const void* penMaskNamespace = request.cacheNamespace != nullptr
                                       ? request.cacheNamespace
                                       : static_cast<const void*>(displayCache);
    snow_canvas_filter_render::RenderWorkspace* renderWorkspace = request.workspace;
    const snow_canvas_filter_render::ExecutionOptions& execution = request.execution;
    g_filterDiagnostics = {};
    if (sceneItems == nullptr) {
        if (backgroundImage != nullptr && !backgroundImage->isNull()) {
            painter.drawImage(
                QRectF(0.0, 0.0, displayInfo.surface_width, displayInfo.surface_height),
                *backgroundImage);
        }
        if (backgroundRenderer != nullptr && backgroundContext != nullptr) {
            painter.save();
            backgroundRenderer->renderBeforeCanvas(painter, *backgroundContext);
            painter.restore();
        }
        renderSpotlightBackdrop(painter, request, exposedRegion);
        return;
    }
    for (const QRect& rect : exposedRegion) {
        g_filterDiagnostics.exposedPixelCount +=
            static_cast<std::size_t>(rect.width()) * static_cast<std::size_t>(rect.height());
    }
    const bool hasSpotlight = request.spotlightInfo != nullptr &&
                              snow_canvas_spotlight_renderer::isVisible(*request.spotlightInfo);
    const bool hasBackgroundContent =
        (backgroundImage != nullptr && !backgroundImage->isNull()) ||
        (backgroundRenderer != nullptr && backgroundContext != nullptr) || hasSpotlight;
    const qreal devicePixelRatio =
        painter.device() != nullptr ? qMax<qreal>(1.0, painter.device()->devicePixelRatioF()) : 1.0;
    thread_local snow_canvas_pen_mask::PenMaskAtlas fallbackPenMaskAtlas;
    snow_canvas_pen_mask::PenMaskAtlas& penMaskAtlas =
        request.penMaskAtlas != nullptr ? *request.penMaskAtlas : fallbackPenMaskAtlas;
    const SceneExecutionPlan& plan = *request.executionPlan;
    const auto& filterIndices = plan.filterIndices;
    const bool hasPenFilterItems =
        std::any_of(
            filterIndices.begin(), filterIndices.end(),
            [sceneItems](std::uint32_t index) { return sceneItems[index].is_free_draw != 0; }) ||
        std::any_of(
            plan.restorationIndices.begin(), plan.restorationIndices.end(),
            [sceneItems](std::uint32_t index) { return sceneItems[index].is_free_draw != 0; });
    if (hasPenFilterItems) {
        penMaskAtlas.beginFrame(penMaskNamespace, displayInfo, devicePixelRatio, displayCache);
    }
    for (const auto index : filterIndices) {
        sceneItems[index].takePenFilterGeometryDiagnostics(
            &g_filterDiagnostics.penGeometryChunkBuildCount,
            &g_filterDiagnostics.penGeometryChunkReuseCount);
    }
    for (const auto index : plan.restorationIndices) {
        sceneItems[index].takePenFilterGeometryDiagnostics(
            &g_filterDiagnostics.penGeometryChunkBuildCount,
            &g_filterDiagnostics.penGeometryChunkReuseCount);
    }
    const auto cachedFilter = [&](std::uint32_t index) -> const FilterFrameInfo& {
        return plan.filter(index);
    };
    const auto filterPath = [&](std::uint32_t index) -> const QPainterPath& {
        return plan.filter(index).clipPath;
    };
    bool hasFilter = false;
    for (std::uint32_t index : filterIndices) {
        if (index < sceneItemCount && cachedFilter(index).effective &&
            exposedRegion.intersects(cachedFilter(index).logicalBounds.toAlignedRect())) {
            hasFilter = true;
            break;
        }
    }
    const bool hasRestoration = std::any_of(
        plan.restorationIndices.begin(), plan.restorationIndices.end(), [&](std::uint32_t index) {
            return plan.restoration(index).effective &&
                   exposedRegion.intersects(plan.restoration(index).logicalBounds.toAlignedRect());
        });
    if ((hasFilter || hasRestoration || request.forceBackgroundRaster) &&
        (hasBackgroundContent || sceneItemCount > filterIndices.size())) {
        g_filterDiagnostics.usedFilterPath = true;
        g_filterDiagnostics.recorderCount = 1;
        const QRect viewportRect(0, 0, qMax(1, qRound(displayInfo.surface_width)),
                                 qMax(1, qRound(displayInfo.surface_height)));
        struct PlannedComponent {
            QRect bounds;
            std::vector<std::pair<std::uint32_t, QRect>> layerDestinations;
        };
        std::vector<PlannedComponent> components;
        for (const QRect& rect : exposedRegion) {
            const QRect clipped = rect.intersected(viewportRect);
            if (!clipped.isEmpty()) {
                components.push_back(PlannedComponent{clipped, {}});
            }
        }
        const auto mergeComponents = [&components] {
            bool merged = false;
            do {
                merged = false;
                for (std::size_t left = 0; left < components.size() && !merged; ++left) {
                    for (std::size_t right = left + 1; right < components.size(); ++right) {
                        if (components[left].bounds.intersects(components[right].bounds)) {
                            components[left].bounds =
                                components[left].bounds.united(components[right].bounds);
                            for (const auto& [layer, destination] :
                                 components[right].layerDestinations) {
                                auto found =
                                    std::find_if(components[left].layerDestinations.begin(),
                                                 components[left].layerDestinations.end(),
                                                 [layerId = layer](const auto& entry) {
                                                     return entry.first == layerId;
                                                 });
                                if (found == components[left].layerDestinations.end()) {
                                    components[left].layerDestinations.emplace_back(layer,
                                                                                    destination);
                                } else {
                                    found->second = found->second.united(destination);
                                }
                            }
                            components.erase(components.begin() +
                                             static_cast<std::ptrdiff_t>(right));
                            merged = true;
                            break;
                        }
                    }
                }
            } while (merged);
        };
        mergeComponents();

        // Filters in one explicit source pass share a backdrop, so their halos
        // expand the entering component independently rather than recursively.
        for (std::size_t reverse = filterIndices.size(); reverse > 0;) {
            const std::size_t layerEnd = reverse;
            std::size_t layerStart = reverse - 1;
            while (layerStart > 0 && plan.passForItem[filterIndices[layerStart - 1]] ==
                                         plan.passForItem[filterIndices[layerStart]]) {
                --layerStart;
            }
            for (std::size_t componentIndex = 0; componentIndex < components.size();
                 ++componentIndex) {
                PlannedComponent& component = components[componentIndex];
                const QRect entering = component.bounds;
                component.layerDestinations.emplace_back(filterIndices[layerStart], entering);
                QRect expanded = entering;
                for (std::size_t filterPosition = layerStart; filterPosition < layerEnd;
                     ++filterPosition) {
                    const std::uint32_t index = filterIndices[filterPosition];
                    if (index >= sceneItemCount) {
                        continue;
                    }
                    if (!cachedFilter(index).effective) {
                        continue;
                    }
                    const QRect filterBounds = cachedFilter(index).logicalBounds.toAlignedRect();
                    const QRect affected = entering.intersected(filterBounds);
                    if (affected.isEmpty()) {
                        continue;
                    }
                    const int radius = cachedFilter(index).logicalSamplingRadius;
                    expanded = expanded.united(affected.adjusted(-radius, -radius, radius, radius)
                                                   .intersected(viewportRect));
                }
                component.bounds = expanded;
            }
            mergeComponents();
            reverse = layerStart;
        }

        thread_local snow_canvas_filter_render::RenderWorkspace fallbackWorkspace;
        snow_canvas_filter_render::RenderWorkspace& workspace =
            renderWorkspace != nullptr ? *renderWorkspace : fallbackWorkspace;
        workspace.resetDiagnostics();
        g_filterDiagnostics.surfaceComponentCount = components.size();

        for (const PlannedComponent& component : components) {
            const QRect surfaceBounds = component.bounds;
            if (surfaceBounds.isEmpty()) {
                continue;
            }
            const PhysicalSurfaceGeometry surfaceGeometry =
                physicalSurfaceGeometry(surfaceBounds, devicePixelRatio);
            bool initiallyTransparent = false;
            QImage& scene = workspace.sceneScratch(
                surfaceGeometry.pixelBounds.size(), devicePixelRatio,
                request.eagerlyClearTransparentScratch ? nullptr : &initiallyTransparent);
            if (scene.isNull()) {
                continue;
            }
            const std::size_t workingPixels =
                static_cast<std::size_t>(scene.width()) * static_cast<std::size_t>(scene.height());
            g_filterDiagnostics.totalWorkingPixelCount += workingPixels;
            g_filterDiagnostics.peakWorkingPixelCount =
                std::max(g_filterDiagnostics.peakWorkingPixelCount, workingPixels);

            std::vector<std::uint32_t> stream;
            if (displayCache != nullptr) {
                displayCache->sceneCandidateIndices(QRegion(surfaceBounds), &stream);
                g_filterDiagnostics.spatialCandidateCount += stream.size();
            } else if (candidateIndices != nullptr) {
                for (std::uint32_t candidate = 0; candidate < candidateCount; ++candidate) {
                    const std::uint32_t index = candidateIndices[candidate];
                    if (index < sceneItemCount &&
                        sceneItemBounds(displayInfo, sceneItems[index]).intersects(surfaceBounds)) {
                        stream.push_back(index);
                    }
                }
                g_filterDiagnostics.spatialCandidateCount += stream.size();
            } else {
                for (std::uint32_t index = 0; index < sceneItemCount; ++index) {
                    if (sceneItemBounds(displayInfo, sceneItems[index]).intersects(surfaceBounds)) {
                        stream.push_back(index);
                    }
                }
            }
            std::vector<std::uint32_t> expandedStream = stream;
            std::vector<bool> expandedPasses(plan.passes.size(), false);
            for (std::uint32_t index : stream) {
                if (index >= sceneItemCount || !ordinaryFilter(sceneItems[index])) {
                    continue;
                }
                const auto passIndex = static_cast<std::size_t>(plan.passForItem[index]);
                if (expandedPasses[passIndex]) {
                    continue;
                }
                expandedPasses[passIndex] = true;
                const auto& pass = plan.passes[passIndex];
                const auto begin = pass.start;
                const auto end = pass.end;
                for (std::uint32_t adjacent = begin; adjacent < end; ++adjacent) {
                    expandedStream.push_back(adjacent);
                }
            }
            std::sort(expandedStream.begin(), expandedStream.end());
            expandedStream.erase(std::unique(expandedStream.begin(), expandedStream.end()),
                                 expandedStream.end());

            const auto dependencyFingerprints =
                request.enableFilterTileCache && request.cacheNamespace != nullptr
                    ? filterDependencyFingerprintsForRegion(sceneItems, plan, displayInfo,
                                                            surfaceBounds)
                    : std::vector<std::uint64_t>{};
            std::size_t replayStartPosition = 0;
            bool reusedPreLayer = false;
            bool preloadedLookupAttempted = false;
            std::uint32_t preloadedLayerStart = std::numeric_limits<std::uint32_t>::max();
            std::shared_ptr<const snow_canvas_filter_tile_cache::Entry> preloadedSource;
            if (request.enableFilterTileCache && request.cacheNamespace != nullptr) {
                for (std::size_t candidatePosition = 0; candidatePosition < expandedStream.size();
                     ++candidatePosition) {
                    const std::uint32_t candidateIndex = expandedStream[candidatePosition];
                    if (candidateIndex >= sceneItemCount ||
                        !ordinaryFilter(sceneItems[candidateIndex])) {
                        continue;
                    }
                    const auto& candidatePass =
                        plan.passes[static_cast<std::size_t>(plan.passForItem[candidateIndex])];
                    const auto candidateLayerStart = candidatePass.start;
                    const QRect sourcePhysicalBounds = surfaceGeometry.pixelBounds;
                    const snow_canvas_filter_tile_cache::Key sourceKey{
                        request.cacheNamespace,
                        request.filterTileCoordinate,
                        sourcePhysicalBounds,
                        QSize(qMax(1, qRound(displayInfo.surface_width)),
                              qMax(1, qRound(displayInfo.surface_height))),
                        filterTileDprBits(devicePixelRatio),
                        request.filterTileContentKey,
                        dependencyFingerprints[static_cast<std::size_t>(
                            plan.passForItem[candidateIndex])],
                        passFingerprint(candidatePass.id),
                        snow_canvas_filter_tile_cache::SourceKind::Composite,
                        painter.font(),
                        painter.renderHints(),
                    };
                    preloadedLayerStart = candidateLayerStart;
                    preloadedLookupAttempted = true;
                    const auto retainedSource =
                        snow_canvas_filter_tile_cache::find(sourceKey, nullptr);
                    preloadedSource = retainedSource;
                    if (retainedSource && retainedSource->image.size() == scene.size() &&
                        retainedSource->image.format() == scene.format()) {
                        // Cached copies have packed rows; pooled surfaces may have a wider stride.
                        const std::size_t rowBytes =
                            static_cast<std::size_t>(scene.width()) * sizeof(QRgb);
                        for (int row = 0; row < scene.height(); ++row) {
                            std::memcpy(scene.scanLine(row),
                                        retainedSource->image.constScanLine(row), rowBytes);
                        }
                        replayStartPosition = candidatePosition;
                        reusedPreLayer = true;
                    }
                    break;
                }
            }
            bool copiedBackgroundRows = false;
            if (!reusedPreLayer) {
                if (backgroundImage != nullptr && backgroundRenderer == nullptr &&
                    (plan.restorationIndices.empty() || !request.clearBackgroundEnabled ||
                     displayInfo.clear_color.a == 0) &&
                    backgroundImage->format() == QImage::Format_ARGB32_Premultiplied &&
                    qFuzzyCompare(backgroundImage->devicePixelRatio(), devicePixelRatio) &&
                    backgroundImage->width() == qCeil(viewportRect.width() * devicePixelRatio) &&
                    backgroundImage->height() == qCeil(viewportRect.height() * devicePixelRatio)) {
                    const int sourceLeft = surfaceGeometry.pixelBounds.left();
                    const int sourceTop = surfaceGeometry.pixelBounds.top();
                    if (sourceLeft >= 0 && sourceTop >= 0 &&
                        sourceLeft + scene.width() <= backgroundImage->width() &&
                        sourceTop + scene.height() <= backgroundImage->height()) {
                        const std::size_t rowBytes =
                            static_cast<std::size_t>(scene.width()) * sizeof(QRgb);
                        for (int y = 0; y < scene.height(); ++y) {
                            std::memcpy(scene.scanLine(y),
                                        backgroundImage->constScanLine(sourceTop + y) +
                                            static_cast<qsizetype>(sourceLeft) *
                                                static_cast<qsizetype>(sizeof(QRgb)),
                                        rowBytes);
                        }
                        g_filterDiagnostics.copiedBytes +=
                            rowBytes * static_cast<std::size_t>(scene.height());
                        copiedBackgroundRows = true;
                    }
                }
                if (!copiedBackgroundRows) {
                    // Retained sources include the entering backdrop, but caching must not
                    // introduce a clear color when the host owns a transparent background.
                    const bool initializedBaseline =
                        request.clearBackgroundEnabled &&
                        (!plan.restorationIndices.empty() || hasSpotlight ||
                         request.enableFilterTileCache);
                    if (!initiallyTransparent ||
                        (initializedBaseline && displayInfo.clear_color.a != 0)) {
                        scene.fill(initializedBaseline ? toQColor(displayInfo.clear_color)
                                                       : Qt::transparent);
                    }
                }
            }
            // A copied backdrop followed only by filter kernels needs no painter.
            QPainter scenePainter;
            const auto resumeScenePainting = [&] {
                if (!scenePainter.isActive()) {
                    scenePainter.begin(&scene);
                    copyPainterFontAndHints(scenePainter, painter);
                    scenePainter.translate(-surfaceGeometry.logicalOrigin);
                }
            };
            if (!reusedPreLayer) {
                const StageTimer backgroundReplayTimer{g_filterDiagnostics.sceneReplayNanoseconds};
                if (!copiedBackgroundRows && backgroundImage != nullptr &&
                    !backgroundImage->isNull()) {
                    resumeScenePainting();
                    scenePainter.drawImage(viewportRect, *backgroundImage);
                }
                if (backgroundRenderer != nullptr && backgroundContext != nullptr) {
                    resumeScenePainting();
                    scenePainter.save();
                    SnowCanvasRenderContext samplingContext = *backgroundContext;
                    // Spatial filters can read the backdrop outside the output tile.
                    samplingContext.exposedRegion = QRegion(surfaceBounds);
                    backgroundRenderer->renderBeforeCanvas(scenePainter, samplingContext);
                    scenePainter.restore();
                }
                if (hasSpotlight) {
                    resumeScenePainting();
                    renderSpotlightBackdrop(scenePainter, request, QRegion(surfaceBounds));
                }
            }
            bool renderedContent = reusedPreLayer || hasBackgroundContent;
            QImage pristineBackground;
            bool pristineLookupAttempted = false;
            for (std::size_t position = replayStartPosition; position < expandedStream.size();) {
                const std::uint32_t index = expandedStream[position];
                if (index >= sceneItemCount) {
                    ++position;
                    continue;
                }
                const SnowCanvasSceneItem& item = sceneItems[index];
                if (item.kind == SNOW_SCENE_DISPLAY_ITEM_FILTER && item.filter.filter_type == 7) {
                    const auto& geometry = plan.restoration(index);
                    if (geometry.effective && geometry.logicalBounds.intersects(surfaceBounds) &&
                        snow_canvas_background_restore::hasCoverage(
                            item, geometry, displayInfo, surfaceGeometry.pixelBounds,
                            devicePixelRatio, penMaskAtlas, execution)) {
                        if (scenePainter.isActive())
                            scenePainter.end();
                        if (!pristineLookupAttempted) {
                            pristineLookupAttempted = true;
                            pristineBackground = snow_canvas_background_restore::originalBackground(
                                request, surfaceGeometry.pixelBounds, devicePixelRatio, workspace,
                                g_filterDiagnostics);
                        }
                        if (!pristineBackground.isNull()) {
                            snow_canvas_background_restore::apply(
                                pristineBackground, scene, item, geometry, displayInfo,
                                surfaceGeometry.pixelBounds, devicePixelRatio, penMaskAtlas,
                                workspace, execution, g_filterDiagnostics);
                        }
                    }
                    ++position;
                    renderedContent = true;
                    continue;
                }
                if (!ordinaryFilter(item)) {
                    const StageTimer replayTimer{g_filterDiagnostics.sceneReplayNanoseconds};
                    resumeScenePainting();
                    drawSceneItem(scenePainter, displayInfo, item, request.smartErase,
                                  request.baseImageSources, cacheNamespace, request.textPaintCache);
                    ++g_filterDiagnostics.replayedItemCount;
                    renderedContent = true;
                    ++position;
                    continue;
                }

                const auto& pass = plan.passes[static_cast<std::size_t>(plan.passForItem[index])];
                const auto layerStart = pass.start;
                const auto layerEnd = pass.end;
                while (position < expandedStream.size() && expandedStream[position] < layerEnd) {
                    ++position;
                }
                if (!renderedContent) {
                    continue;
                }

                std::vector<EffectGroup> groups;
                for (const auto& planned : pass.groups) {
                    EffectGroup group = planned;
                    group.indices.erase(
                        std::remove_if(group.indices.begin(), group.indices.end(),
                                       [&](std::uint32_t i) {
                                           return !cachedFilter(i).logicalBounds.intersects(
                                               surfaceBounds);
                                       }),
                        group.indices.end());
                    if (!group.indices.empty()) {
                        g_filterDiagnostics.originalFilterCount += group.indices.size();
                        groups.push_back(std::move(group));
                    }
                }
                g_filterDiagnostics.spatialEffectGroupCount += groups.size();
                if (groups.empty()) {
                    continue;
                }
                if (scenePainter.isActive())
                    scenePainter.end();

                // Retain the complete pre-filter surface at this z-order boundary.  The
                // dependency fingerprint includes every lower-z item, so a shape inserted
                // between two filters naturally produces a second cache entry for the same tile.
                if (request.enableFilterTileCache && request.cacheNamespace != nullptr) {
                    if (layerEnd > layerStart + 1) {
                        g_filterDiagnostics.sourceMergedNodes +=
                            static_cast<std::size_t>(layerEnd - layerStart - 1);
                    }
                    const QRect physicalBounds =
                        physicalSurfaceGeometry(surfaceBounds, devicePixelRatio).pixelBounds;
                    snow_canvas_filter_tile_cache::Key sourceKey{
                        request.cacheNamespace,
                        request.filterTileCoordinate,
                        physicalBounds,
                        QSize(qMax(1, qRound(displayInfo.surface_width)),
                              qMax(1, qRound(displayInfo.surface_height))),
                        filterTileDprBits(devicePixelRatio),
                        request.filterTileContentKey,
                        dependencyFingerprints[static_cast<std::size_t>(plan.passForItem[index])],
                        passFingerprint(pass.id),
                        snow_canvas_filter_tile_cache::SourceKind::Composite,
                        painter.font(),
                        painter.renderHints(),
                    };
                    std::shared_ptr<const snow_canvas_filter_tile_cache::Entry> retainedSource =
                        preloadedLookupAttempted && preloadedLayerStart == layerStart
                            ? preloadedSource
                            : snow_canvas_filter_tile_cache::find(sourceKey);
                    if (retainedSource && retainedSource->image.size() == scene.size() &&
                        retainedSource->image.format() == scene.format()) {
                        if (!(reusedPreLayer && preloadedLayerStart == layerStart)) {
                            const std::size_t rowBytes =
                                static_cast<std::size_t>(scene.width()) * sizeof(QRgb);
                            for (int row = 0; row < scene.height(); ++row) {
                                std::memcpy(scene.scanLine(row),
                                            retainedSource->image.constScanLine(row), rowBytes);
                            }
                        }
                    } else {
                        snow_canvas_filter_tile_cache::store(sourceKey, scene, physicalBounds);
                    }
                }
                ++g_filterDiagnostics.filterLayerCount;
                QImage* preLayerSource = nullptr;
                if (groups.size() > 1) {
                    QImage& pooledPreLayer =
                        workspace.preLayerScratch(scene.size(), devicePixelRatio);
                    if (pooledPreLayer.isNull()) {
                        continue;
                    }
                    const std::size_t rowBytes =
                        static_cast<std::size_t>(scene.width()) * sizeof(QRgb);
                    for (int y = 0; y < scene.height(); ++y) {
                        std::memcpy(pooledPreLayer.scanLine(y), scene.constScanLine(y), rowBytes);
                    }
                    g_filterDiagnostics.copiedBytes +=
                        rowBytes * static_cast<std::size_t>(scene.height());
                    preLayerSource = &pooledPreLayer;
                }
                QRect layerDestination = surfaceBounds;
                const auto plannedDestination = std::find_if(
                    component.layerDestinations.begin(), component.layerDestinations.end(),
                    [layerStart](const auto& entry) { return entry.first == layerStart; });
                if (plannedDestination != component.layerDestinations.end()) {
                    layerDestination = plannedDestination->second;
                }
                for (const EffectGroup& group : groups) {
                    QRectF maskBounds;
                    for (std::uint32_t filterIndex : group.indices) {
                        maskBounds =
                            maskBounds.isNull()
                                ? cachedFilter(filterIndex).logicalBounds
                                : maskBounds.united(cachedFilter(filterIndex).logicalBounds);
                    }
                    maskBounds =
                        maskBounds.intersected(surfaceBounds).intersected(layerDestination);
                    const QRect maskPixels = physicalRectForLogicalBounds(
                        maskBounds, surfaceGeometry.pixelBounds, devicePixelRatio);
                    if (maskPixels.isEmpty()) {
                        continue;
                    }
                    const QImage& source = preLayerSource == nullptr ? scene : *preLayerSource;
                    const QPointF sceneImageOrigin = surfaceGeometry.logicalOrigin;
                    snow_canvas_filter_render::Parameters directParameters =
                        filterParameters(displayInfo, sceneItems[group.indices.front()],
                                         devicePixelRatio, sceneImageOrigin);
                    directParameters.logicalSamplingRadius =
                        sceneItems[group.indices.front()].filter.sampling_radius *
                        snow_canvas_render_geometry::sceneProjection(displayInfo).cameraZoom;
                    if (group.type == 2 || group.type == 3) {
                        // Grayscale and inversion are full-strength effects; opacity controls
                        // coverage.
                        directParameters.strength = 1.0;
                    }
                    bool applied = false;
                    const SnowCanvasSceneItem& onlyFilter = sceneItems[group.indices.front()];
                    bool opaqueRectangles =
                        group.type == 1 || isColorEffect(group.type) || isEmbossEffect(group.type);
                    QRegion opaqueRegion;
                    for (std::uint32_t filterIndex : group.indices) {
                        const bool directRectangle =
                            cachedFilter(filterIndex).axisAlignedRect &&
                            (group.type == 1 || cachedFilter(filterIndex).devicePixelAlignedRect);
                        opaqueRectangles = opaqueRectangles && directRectangle &&
                                           colorFilterCoverage(sceneItems[filterIndex]) >= 1.0;
                        if (opaqueRectangles) {
                            const QRectF bounds = cachedFilter(filterIndex)
                                                      .logicalBounds.intersected(surfaceBounds)
                                                      .intersected(layerDestination);
                            opaqueRegion += physicalRectForLogicalBounds(
                                bounds, surfaceGeometry.pixelBounds, devicePixelRatio);
                        }
                    }
                    const auto& firstFilterGeometry = cachedFilter(group.indices.front());
                    const bool constantMosaic = group.type == 0 &&
                                                firstFilterGeometry.devicePixelAlignedRect &&
                                                std::floor(devicePixelRatio) == devicePixelRatio;
                    const bool constantRectangle =
                        group.indices.size() == 1 &&
                        (group.type == 1 || isColorEffect(group.type) ||
                         isEmbossEffect(group.type) || constantMosaic) &&
                        firstFilterGeometry.axisAlignedRect &&
                        (group.type == 1 || firstFilterGeometry.devicePixelAlignedRect);
                    if (opaqueRectangles) {
                        applied = snow_canvas_filter_render::applyRegion(
                            source, scene, opaqueRegion, directParameters, &workspace, execution);
                        if (applied) {
                            ++g_filterDiagnostics.opaqueRectDispatchCount;
                            ++g_filterDiagnostics.denseDispatchCount;
                        }
                    } else if (constantRectangle) {
                        const double opacity = colorFilterCoverage(onlyFilter);
                        applied = snow_canvas_filter_render::applyRect(
                            source, scene, maskPixels,
                            constantMosaic ? rasterMaskOpacity(opacity) : opacity, directParameters,
                            &workspace, execution);
                        if (applied) {
                            ++g_filterDiagnostics.constantOpacityRectDispatchCount;
                            ++g_filterDiagnostics.denseDispatchCount;
                        }
                    } else {
                        const bool hasPenFilter =
                            std::any_of(group.indices.begin(), group.indices.end(),
                                        [sceneItems](std::uint32_t index) {
                                            return sceneItems[index].is_free_draw != 0;
                                        });
                        const bool onlyPenFilters =
                            std::all_of(group.indices.begin(), group.indices.end(),
                                        [sceneItems](std::uint32_t index) {
                                            return sceneItems[index].is_free_draw != 0;
                                        });
                        if (onlyPenFilters && group.type != 1) {
                            std::size_t coveredPixels = 0;
                            std::size_t boundingPixels = 0;
                            applied = applyPenTilesDirect(
                                source, scene, maskPixels, surfaceGeometry.pixelBounds,
                                group.indices, sceneItems, displayInfo, devicePixelRatio,
                                penMaskAtlas, directParameters, workspace, execution,
                                &coveredPixels, &boundingPixels);
                            if (applied) {
                                if (execution.forceDenseMask) {
                                    ++g_filterDiagnostics.denseDispatchCount;
                                } else {
                                    ++g_filterDiagnostics.sparseDispatchCount;
                                }
                                g_filterDiagnostics.maskCoveredPixelCount += coveredPixels;
                                g_filterDiagnostics.maskBoundingPixelCount +=
                                    static_cast<std::size_t>(maskPixels.width()) *
                                    static_cast<std::size_t>(maskPixels.height());
                                g_filterDiagnostics.maskPixelCount += boundingPixels;
                            }
                        } else {
                            QImage* generatedMask = nullptr;
                            SparseMaskScan generatedScan;
                            const StageTimer maskTimer{
                                g_filterDiagnostics.maskConstructionNanoseconds};
                            QImage& mask =
                                workspace.alphaScratch(maskPixels.size(), devicePixelRatio);
                            if (mask.isNull()) {
                                continue;
                            }
                            generatedMask = &mask;
                            mask.fill(0);
                            QPainter maskPainter(&mask);
                            maskPainter.setRenderHint(QPainter::Antialiasing, true);
                            const QPointF maskLogicalOrigin =
                                surfaceGeometry.logicalOrigin +
                                QPointF(maskPixels.left() / devicePixelRatio,
                                        maskPixels.top() / devicePixelRatio);
                            maskPainter.translate(-maskLogicalOrigin);
                            maskPainter.setClipRect(maskBounds);
                            // At fractional DPR, fillRect can quantize antialiased edges
                            // differently when a partial repaint shifts the mask origin.
                            for (std::uint32_t filterIndex : group.indices) {
                                const SnowCanvasSceneItem& filter = sceneItems[filterIndex];
                                if (filter.is_free_draw != 0) {
                                    continue;
                                }
                                maskPainter.setOpacity(colorFilterCoverage(filter));
                                maskPainter.fillPath(filterPath(filterIndex), Qt::white);
                            }
                            maskPainter.end();
                            if (hasPenFilter) {
                                try {
                                    generatedScan = compositePenTilesIntoMask(
                                        mask, maskPixels, surfaceGeometry.pixelBounds,
                                        group.indices, sceneItems, displayInfo, devicePixelRatio,
                                        penMaskAtlas, execution, onlyPenFilters);
                                } catch (const std::bad_alloc&) {
                                    continue;
                                }
                            }
                            const std::size_t effectPixels =
                                static_cast<std::size_t>(maskPixels.width()) *
                                static_cast<std::size_t>(maskPixels.height());
                            bool scanSucceeded = true;
                            if (!onlyPenFilters) {
                                const StageTimer scanTimer{g_filterDiagnostics.maskScanNanoseconds};
                                try {
                                    generatedScan =
                                        scanSparseMask(*generatedMask, maskPixels.topLeft());
                                } catch (const std::bad_alloc&) {
                                    scanSucceeded = false;
                                }
                            }
                            const QImage& maskImage = *generatedMask;
                            const auto& spans = generatedScan.spans;
                            const auto& occupiedBlocks = generatedScan.occupiedBlocks;
                            const std::size_t coveredPixels = generatedScan.coveredPixels;
                            g_filterDiagnostics.maskBoundingPixelCount += effectPixels;
                            g_filterDiagnostics.maskCoveredPixelCount += coveredPixels;
                            const bool useSparse = scanSucceeded && !execution.forceDenseMask &&
                                                   effectPixels >= 16'384 &&
                                                   coveredPixels * 2 <= effectPixels;
                            if (useSparse) {
                                applied = snow_canvas_filter_render::applyMaskedSparse(
                                    source, scene, maskImage, maskPixels.topLeft(), maskPixels,
                                    spans, occupiedBlocks, directParameters, &workspace, execution);
                                if (applied) {
                                    ++g_filterDiagnostics.sparseDispatchCount;
                                } else {
                                    applied = snow_canvas_filter_render::applyMasked(
                                        source, scene, maskImage, maskPixels.topLeft(), maskPixels,
                                        directParameters, &workspace, execution);
                                    if (applied) {
                                        ++g_filterDiagnostics.denseDispatchCount;
                                    }
                                }
                            } else {
                                applied = snow_canvas_filter_render::applyMasked(
                                    source, scene, maskImage, maskPixels.topLeft(), maskPixels,
                                    directParameters, &workspace, execution);
                                if (applied) {
                                    ++g_filterDiagnostics.denseDispatchCount;
                                }
                            }
                            g_filterDiagnostics.maskPixelCount += effectPixels;
                        }
                    }
                    if (!applied) {
                        continue;
                    }
                    ++g_filterDiagnostics.effectDispatchCount;
                    g_filterDiagnostics.batchedFilterCount += group.indices.size() - 1;
                    const std::size_t effectPixels = static_cast<std::size_t>(maskPixels.width()) *
                                                     static_cast<std::size_t>(maskPixels.height());
                    g_filterDiagnostics.peakEffectPixelCount =
                        std::max(g_filterDiagnostics.peakEffectPixelCount, effectPixels);
                }
            }
            if (scenePainter.isActive())
                scenePainter.end();
            const StageTimer presentationTimer{g_filterDiagnostics.presentationNanoseconds};
            painter.save();
            painter.setClipRegion(exposedRegion.intersected(QRegion(surfaceBounds)),
                                  Qt::IntersectClip);
            if (request.replaceTargetPixels || !plan.restorationIndices.empty()) {
                painter.setCompositionMode(QPainter::CompositionMode_Source);
            }
            painter.drawImage(surfaceGeometry.logicalOrigin, scene);
            painter.restore();
        }
        workspace.finishFrame();
        const auto& kernelDiagnostics = workspace.diagnostics();
        g_filterDiagnostics.allocatedBytes += kernelDiagnostics.allocatedBytes;
        g_filterDiagnostics.copiedBytes += kernelDiagnostics.copiedBytes;
        g_filterDiagnostics.scratchReuseCount = kernelDiagnostics.scratchReuseCount;
        g_filterDiagnostics.parallelJobs = kernelDiagnostics.parallelJobs;
        g_filterDiagnostics.retainedWorkspaceBytes = kernelDiagnostics.retainedBytes;
        g_filterDiagnostics.gaussianPasses = kernelDiagnostics.gaussianPasses;
        g_filterDiagnostics.gaussianDownsampleAvx2Executions =
            kernelDiagnostics.gaussianDownsampleAvx2Executions;
        g_filterDiagnostics.gaussianReconstructionAvx2Executions =
            kernelDiagnostics.gaussianReconstructionAvx2Executions;
        g_filterDiagnostics.gaussianDownsampleNeonExecutions =
            kernelDiagnostics.gaussianDownsampleNeonExecutions;
        g_filterDiagnostics.gaussianReconstructionNeonExecutions =
            kernelDiagnostics.gaussianReconstructionNeonExecutions;
        g_filterDiagnostics.downsampleNanoseconds = kernelDiagnostics.downsampleNanoseconds;
        g_filterDiagnostics.reducedBlurNanoseconds = kernelDiagnostics.reducedBlurNanoseconds;
        g_filterDiagnostics.reconstructionNanoseconds = kernelDiagnostics.reconstructionNanoseconds;
        g_filterDiagnostics.simdBackend =
            snow_canvas_filter_render::simdBackendName(kernelDiagnostics.backend);
        const snow_canvas_pen_mask::Diagnostics atlasDiagnostics =
            hasPenFilterItems ? penMaskAtlas.takeDiagnostics()
                              : snow_canvas_pen_mask::Diagnostics{};
        g_filterDiagnostics.penQueriedChunkCount += atlasDiagnostics.queriedChunks;
        g_filterDiagnostics.penCulledChunkCount += atlasDiagnostics.culledChunks;
        g_filterDiagnostics.penRasterizedTileCount += atlasDiagnostics.rasterizedTiles;
        g_filterDiagnostics.penRasterizedPixelCount += atlasDiagnostics.rasterizedPixels;
        g_filterDiagnostics.penAtlasHits += atlasDiagnostics.hits;
        g_filterDiagnostics.penAtlasMisses += atlasDiagnostics.misses;
        g_filterDiagnostics.penAtlasEvictions += atlasDiagnostics.evictions;
        g_filterDiagnostics.penAtlasReusedAfterPatch += atlasDiagnostics.reusedAfterPatch;
        g_filterDiagnostics.penSimdRasterExecutions += atlasDiagnostics.simdRasterExecutions;
        g_filterDiagnostics.retainedPenAtlasBytes = atlasDiagnostics.retainedBytes;
        g_filterDiagnostics.workingSurfacePixelCount = g_filterDiagnostics.totalWorkingPixelCount;
        g_filterDiagnostics.layerCount = g_filterDiagnostics.filterLayerCount;
        g_filterDiagnostics.filterPassCount = g_filterDiagnostics.effectDispatchCount;
        return;
    }
    if (!plan.restorationIndices.empty()) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRectF(0.0, 0.0, displayInfo.surface_width, displayInfo.surface_height),
                         request.clearBackgroundEnabled ? toQColor(displayInfo.clear_color)
                                                        : QColor(Qt::transparent));
        painter.restore();
    }
    if (backgroundImage != nullptr && !backgroundImage->isNull()) {
        painter.drawImage(QRectF(0.0, 0.0, displayInfo.surface_width, displayInfo.surface_height),
                          *backgroundImage);
    }
    if (backgroundRenderer != nullptr && backgroundContext != nullptr) {
        painter.save();
        backgroundRenderer->renderBeforeCanvas(painter, *backgroundContext);
        painter.restore();
    }
    renderSpotlightBackdrop(painter, request, exposedRegion);
    if (candidateIndices != nullptr) {
        for (std::uint32_t candidate = 0; candidate < candidateCount; ++candidate) {
            const std::uint32_t index = candidateIndices[candidate];
            if (index < sceneItemCount) {
                drawSceneItem(painter, displayInfo, sceneItems[index], request.smartErase,
                              request.baseImageSources, cacheNamespace, request.textPaintCache);
            }
        }
        return;
    }
    for (std::uint32_t index = 0; index < sceneItemCount; ++index) {
        const SnowCanvasSceneItem& item = sceneItems[index];
        if (!exposedRegion.intersects(alignedRectForBounds(sceneItemBounds(displayInfo, item)))) {
            continue;
        }
        drawSceneItem(painter, displayInfo, item, request.smartErase, request.baseImageSources,
                      cacheNamespace, request.textPaintCache);
    }
}
} // namespace

FilterRenderDiagnostics filterRenderDiagnosticsForCurrentThread() {
    return g_filterDiagnostics;
}

void resetFilterRenderDiagnosticsForCurrentThread() {
    g_filterDiagnostics = {};
}

void recordReferenceScenePresentation(bool rebuilt, std::size_t retainedBytes,
                                      std::size_t updatedPixels) {
    if (!rebuilt) {
        resetFilterRenderDiagnosticsForCurrentThread();
    }
    g_filterDiagnostics.usedFilterPath = true;
    g_filterDiagnostics.referenceSceneBuildCount = rebuilt ? 1 : 0;
    g_filterDiagnostics.referenceSceneHits = rebuilt ? 0 : 1;
    g_filterDiagnostics.referenceSceneUpdatedPixels = updatedPixels;
    g_filterDiagnostics.retainedReferenceSceneBytes = retainedBytes;
}

void accumulateFilterRenderDiagnostics(FilterRenderDiagnostics& target,
                                       const FilterRenderDiagnostics& source) {
    target.referenceSceneBuildCount += source.referenceSceneBuildCount;
    target.referenceSceneHits += source.referenceSceneHits;
    target.referenceSceneUpdatedPixels += source.referenceSceneUpdatedPixels;
    target.retainedReferenceSceneBytes =
        std::max(target.retainedReferenceSceneBytes, source.retainedReferenceSceneBytes);
    target.executionPlanBuildCount += source.executionPlanBuildCount;
    target.dependencyItemVisits += source.dependencyItemVisits;
    target.planningNanoseconds += source.planningNanoseconds;
    target.usedFilterPath = target.usedFilterPath || source.usedFilterPath;
    target.exposedPixelCount += source.exposedPixelCount;
    target.totalWorkingPixelCount += source.totalWorkingPixelCount;
    target.peakWorkingPixelCount =
        std::max(target.peakWorkingPixelCount, source.peakWorkingPixelCount);
    target.surfaceComponentCount += source.surfaceComponentCount;
    target.spatialCandidateCount += source.spatialCandidateCount;
    target.replayedItemCount += source.replayedItemCount;
    target.filterLayerCount += source.filterLayerCount;
    target.originalFilterCount += source.originalFilterCount;
    target.effectDispatchCount += source.effectDispatchCount;
    target.batchedFilterCount += source.batchedFilterCount;
    target.maskPixelCount += source.maskPixelCount;
    target.maskBoundingPixelCount += source.maskBoundingPixelCount;
    target.maskCoveredPixelCount += source.maskCoveredPixelCount;
    target.sparseDispatchCount += source.sparseDispatchCount;
    target.denseDispatchCount += source.denseDispatchCount;
    target.spatialEffectGroupCount += source.spatialEffectGroupCount;
    target.penGeometryChunkBuildCount += source.penGeometryChunkBuildCount;
    target.penGeometryChunkReuseCount += source.penGeometryChunkReuseCount;
    target.penQueriedChunkCount += source.penQueriedChunkCount;
    target.penCulledChunkCount += source.penCulledChunkCount;
    target.penRasterizedTileCount += source.penRasterizedTileCount;
    target.penRasterizedPixelCount += source.penRasterizedPixelCount;
    target.penAtlasHits += source.penAtlasHits;
    target.penAtlasMisses += source.penAtlasMisses;
    target.penAtlasEvictions += source.penAtlasEvictions;
    target.penAtlasReusedAfterPatch += source.penAtlasReusedAfterPatch;
    target.penSimdRasterExecutions += source.penSimdRasterExecutions;
    target.retainedPenAtlasBytes =
        std::max(target.retainedPenAtlasBytes, source.retainedPenAtlasBytes);
    target.allocatedBytes += source.allocatedBytes;
    target.copiedBytes += source.copiedBytes;
    target.scratchReuseCount += source.scratchReuseCount;
    target.sourceTileHits += source.sourceTileHits;
    target.sourceTileMisses += source.sourceTileMisses;
    target.sourceTileEvictions += source.sourceTileEvictions;
    target.sourceTileCandidates += source.sourceTileCandidates;
    target.sourceTileVisits += source.sourceTileVisits;
    target.sourceDependencyInvalidations += source.sourceDependencyInvalidations;
    target.sourceMergedNodes += source.sourceMergedNodes;
    target.sourceOverlappingNodes += source.sourceOverlappingNodes;
    target.retainedSourceBytes = std::max(target.retainedSourceBytes, source.retainedSourceBytes);
    target.parallelJobs += source.parallelJobs;
    target.retainedWorkspaceBytes =
        std::max(target.retainedWorkspaceBytes, source.retainedWorkspaceBytes);
    target.gaussianPasses += source.gaussianPasses;
    target.gaussianDownsampleAvx2Executions += source.gaussianDownsampleAvx2Executions;
    target.gaussianReconstructionAvx2Executions += source.gaussianReconstructionAvx2Executions;
    target.opaqueRectDispatchCount += source.opaqueRectDispatchCount;
    target.restorationDispatchCount += source.restorationDispatchCount;
    target.restoredPixelCount += source.restoredPixelCount;
    target.restorationBlendPixelCount += source.restorationBlendPixelCount;
    target.pristineTileHits += source.pristineTileHits;
    target.pristineTileMisses += source.pristineTileMisses;
    target.constantOpacityRectDispatchCount += source.constantOpacityRectDispatchCount;
    target.sceneReplayNanoseconds += source.sceneReplayNanoseconds;
    target.maskConstructionNanoseconds += source.maskConstructionNanoseconds;
    target.pathConstructionNanoseconds += source.pathConstructionNanoseconds;
    target.maskScanNanoseconds += source.maskScanNanoseconds;
    target.gaussianDownsampleNeonExecutions += source.gaussianDownsampleNeonExecutions;
    target.gaussianReconstructionNeonExecutions += source.gaussianReconstructionNeonExecutions;
    target.downsampleNanoseconds += source.downsampleNanoseconds;
    target.reducedBlurNanoseconds += source.reducedBlurNanoseconds;
    target.reconstructionNanoseconds += source.reconstructionNanoseconds;
    target.presentationNanoseconds += source.presentationNanoseconds;
    if (source.simdBackend != nullptr &&
        std::string_view(source.simdBackend) != std::string_view("scalar")) {
        target.simdBackend = source.simdBackend;
    }
    target.workingSurfacePixelCount += source.workingSurfacePixelCount;
    target.peakEffectPixelCount =
        std::max(target.peakEffectPixelCount, source.peakEffectPixelCount);
    target.recorderCount += source.recorderCount;
    target.layerCount += source.layerCount;
    target.filterPassCount += source.filterPassCount;
}

void drawOverlayItem(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                     const SnowCanvasOverlayItem& item) {
    switch (item.kind) {
    case SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT:
        drawOverlayRectItem(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_SNAP_GUIDE:
        drawSnapGuide(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_FOCUS_CONNECTION:
        drawFocusConnectionItem(painter, displayInfo, item);
        break;
    case SNOW_OVERLAY_DISPLAY_ITEM_PEN_FILTER_CONTOUR:
        drawPenFilterContourItem(painter, displayInfo, item);
        break;
    }
}

std::size_t hatchTextureCacheEntryCountForCurrentThread() {
    return snow_canvas_fill_render::hatchTextureCacheEntryCountForCurrentThread();
}

void renderOverlayItems(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                        const SnowCanvasOverlayItem* overlayItems, std::uint32_t overlayItemCount,
                        const QRegion& exposedRegion, const SceneDisplayInfo* sceneDisplayInfo,
                        const SnowCanvasSceneItem* sceneItems, std::uint32_t sceneItemCount) {
    if (overlayItems == nullptr) {
        return;
    }

    for (std::uint32_t index = 0; index < overlayItemCount; ++index) {
        const SnowCanvasOverlayItem& item = overlayItems[index];
        if (!exposedRegion.intersects(alignedRectForBounds(overlayItemBounds(displayInfo, item)))) {
            continue;
        }
        if (drawTextHoverOverlay(painter, sceneDisplayInfo, sceneItems, sceneItemCount, item)) {
            continue;
        }
        drawOverlayItem(painter, displayInfo, item);
    }
}

void renderOverlayItems(QPainter& painter, const OverlayDisplayInfo& displayInfo,
                        const SnowOverlayDisplayItem* overlayItems, std::uint32_t overlayItemCount,
                        const QRegion& exposedRegion) {
    if (overlayItems == nullptr) {
        return;
    }
    for (std::uint32_t index = 0; index < overlayItemCount; ++index) {
        const SnowOverlayDisplayItem& item = overlayItems[index];
        if (!exposedRegion.intersects(alignedRectForBounds(overlayItemBounds(displayInfo, item)))) {
            continue;
        }
        drawOverlayItem(painter, displayInfo, item);
    }
}

void drawDirtyRectOverlay(QPainter& painter, const SnowDirtyRect* dirtyRects,
                          std::uint32_t dirtyRectCount, const QColor& stroke, const QColor& fill,
                          int paddingPx) {
    painter.save();
    QPen pen(stroke, 1.5);
    pen.setStyle(Qt::DashLine);
    painter.setPen(pen);
    painter.setBrush(fill);
    if (dirtyRects == nullptr) {
        painter.restore();
        return;
    }
    for (std::uint32_t index = 0; index < dirtyRectCount; ++index) {
        const SnowDirtyRect& dirtyRect = dirtyRects[index];
        const QRect drawRect = snow_canvas_display::dirtyRectToUpdateRect(dirtyRect, paddingPx);
        if (!drawRect.isEmpty()) {
            painter.drawRect(drawRect.adjusted(0, 0, -1, -1));
        }
    }
    painter.restore();
}

} // namespace snow_canvas_renderer
