#include "snow_canvas_state.h"

#include "snow_canvas_utf8.h"

#include <cstdint>

namespace snow_canvas_state {

bool Changes::any() const {
    return activeToolChanged || styleToolbarChanged || historyChanged || snapConfigChanged ||
           gridConfigChanged;
}

bool colorsEqual(const SnowColorRgba8& lhs, const SnowColorRgba8& rhs) {
    return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b && lhs.a == rhs.a;
}

bool cornerRadiiEqual(const SnowCornerRadii& lhs, const SnowCornerRadii& rhs) {
    return lhs.top_left == rhs.top_left && lhs.top_right == rhs.top_right &&
           lhs.bottom_right == rhs.bottom_right && lhs.bottom_left == rhs.bottom_left;
}

bool shapeStylesEqual(const SnowShapeStyle& lhs, const SnowShapeStyle& rhs) {
    return colorsEqual(lhs.fill, rhs.fill) && lhs.fill_style == rhs.fill_style &&
           colorsEqual(lhs.stroke, rhs.stroke) && lhs.stroke_width == rhs.stroke_width &&
           cornerRadiiEqual(lhs.corner_radii, rhs.corner_radii) &&
           lhs.start_arrowhead == rhs.start_arrowhead && lhs.end_arrowhead == rhs.end_arrowhead &&
           lhs.stroke_style == rhs.stroke_style &&
           lhs.stroke_rendering_style == rhs.stroke_rendering_style &&
           colorsEqual(lhs.arrow_outline_color, rhs.arrow_outline_color) &&
           lhs.arrow_outline_width == rhs.arrow_outline_width && lhs.arrow_type == rhs.arrow_type &&
           lhs.arrow_ratio == rhs.arrow_ratio && lhs.arrow_shaft_type == rhs.arrow_shaft_type &&
           lhs.opacity == rhs.opacity && lhs.highlight_shape == rhs.highlight_shape &&
           lhs.shape == rhs.shape && lhs.brush_mode == rhs.brush_mode;
}

bool fontFamiliesEqual(const char* lhs, std::uint32_t lhsLength, const char* rhs,
                       std::uint32_t rhsLength) {
    return snow_canvas_utf8::fieldsEqual(lhs, lhsLength, rhs, rhsLength,
                                         SNOW_FONT_FAMILY_UTF8_CAPACITY);
}

bool textStylesEqual(const SnowTextStyle& lhs, const SnowTextStyle& rhs) {
    return lhs.bold == rhs.bold && lhs.italic == rhs.italic && colorsEqual(lhs.color, rhs.color) &&
           lhs.font_size == rhs.font_size && colorsEqual(lhs.fill, rhs.fill) &&
           lhs.fill_style == rhs.fill_style && colorsEqual(lhs.stroke, rhs.stroke) &&
           lhs.stroke_width == rhs.stroke_width &&
           cornerRadiiEqual(lhs.corner_radii, rhs.corner_radii) &&
           lhs.horizontal_align == rhs.horizontal_align &&
           lhs.vertical_align == rhs.vertical_align && lhs.opacity == rhs.opacity &&
           lhs.font_family_truncated == rhs.font_family_truncated &&
           fontFamiliesEqual(lhs.font_family_utf8, lhs.font_family_utf8_len, rhs.font_family_utf8,
                             rhs.font_family_utf8_len);
}

bool serialNumberStylesEqual(const SnowSerialNumberStyle& lhs, const SnowSerialNumberStyle& rhs) {
    return lhs.number == rhs.number && lhs.numeric_type == rhs.numeric_type &&
           lhs.serial_number_type == rhs.serial_number_type && colorsEqual(lhs.color, rhs.color) &&
           colorsEqual(lhs.fill, rhs.fill) && lhs.fill_style == rhs.fill_style &&
           lhs.font_size == rhs.font_size && lhs.stroke_width == rhs.stroke_width &&
           lhs.stroke_style == rhs.stroke_style && lhs.opacity == rhs.opacity &&
           lhs.stroke_rendering_style == rhs.stroke_rendering_style &&
           lhs.font_family_truncated == rhs.font_family_truncated &&
           fontFamiliesEqual(lhs.font_family_utf8, lhs.font_family_utf8_len, rhs.font_family_utf8,
                             rhs.font_family_utf8_len);
}

bool filterStylesEqual(const SnowFilterStyle& lhs, const SnowFilterStyle& rhs) {
    return lhs.filter_type == rhs.filter_type && lhs.strength == rhs.strength &&
           lhs.opacity == rhs.opacity && lhs.stroke_width == rhs.stroke_width;
}

bool styleToolbarStatesEqual(const SnowStyleToolbarState& lhs, const SnowStyleToolbarState& rhs) {
    return lhs.source == rhs.source && lhs.selected_element_count == rhs.selected_element_count &&
           textStylesEqual(lhs.text_style, rhs.text_style) &&
           serialNumberStylesEqual(lhs.serial_number_style, rhs.serial_number_style) &&
           shapeStylesEqual(lhs.shape_style, rhs.shape_style) &&
           filterStylesEqual(lhs.filter_style, rhs.filter_style) &&
           lhs.text_style_mixed == rhs.text_style_mixed &&
           lhs.serial_number_style_mixed == rhs.serial_number_style_mixed &&
           lhs.shape_style_mixed == rhs.shape_style_mixed &&
           lhs.filter_style_mixed == rhs.filter_style_mixed &&
           lhs.brush_eraser_style.stroke_width == rhs.brush_eraser_style.stroke_width &&
           colorsEqual(lhs.distance_style.stroke, rhs.distance_style.stroke) &&
           lhs.distance_style.stroke_width == rhs.distance_style.stroke_width &&
           lhs.distance_style.factor == rhs.distance_style.factor &&
           lhs.distance_style.unit == rhs.distance_style.unit &&
           lhs.distance_style.decimal_places == rhs.distance_style.decimal_places &&
           lhs.distance_style.endpoint_scale == rhs.distance_style.endpoint_scale &&
           lhs.distance_style.endpoint_style == rhs.distance_style.endpoint_style &&
           lhs.distance_style_mixed == rhs.distance_style_mixed &&
           colorsEqual(lhs.angle_style.stroke, rhs.angle_style.stroke) &&
           colorsEqual(lhs.bracket_style.stroke, rhs.bracket_style.stroke) &&
           lhs.angle_style.stroke_width == rhs.angle_style.stroke_width &&
           lhs.bracket_style.stroke_width == rhs.bracket_style.stroke_width &&
           lhs.angle_style.unit == rhs.angle_style.unit &&
           lhs.angle_style.angle_type == rhs.angle_style.angle_type &&
           lhs.angle_style.decimal_places == rhs.angle_style.decimal_places &&
           lhs.angle_style_mixed == rhs.angle_style_mixed &&
           lhs.bracket_style_mixed == rhs.bracket_style_mixed &&
           lhs.distance_measured_length == rhs.distance_measured_length &&
           lhs.magnifier_style.shape == rhs.magnifier_style.shape &&
           colorsEqual(lhs.magnifier_style.stroke, rhs.magnifier_style.stroke) &&
           lhs.magnifier_style.stroke_width == rhs.magnifier_style.stroke_width &&
           lhs.magnifier_style.factor == rhs.magnifier_style.factor &&
           lhs.magnifier_style.connection_type == rhs.magnifier_style.connection_type &&
           lhs.magnifier_style.source_outline == rhs.magnifier_style.source_outline &&
           lhs.magnifier_style.sharp_magnification == rhs.magnifier_style.sharp_magnification &&
           lhs.magnifier_style.leader_arrowhead == rhs.magnifier_style.leader_arrowhead &&
           lhs.magnifier_style.arrow_ratio == rhs.magnifier_style.arrow_ratio &&
           cornerRadiiEqual(lhs.magnifier_style.corner_radii, rhs.magnifier_style.corner_radii) &&
           lhs.magnifier_style_mixed == rhs.magnifier_style_mixed;
}

bool watermarkConfigsEqual(const SnowWatermarkConfig& lhs, const SnowWatermarkConfig& rhs) {
    return colorsEqual(lhs.color, rhs.color) && lhs.font_size == rhs.font_size &&
           lhs.angle == rhs.angle && lhs.mirrored == rhs.mirrored &&
           lhs.canvas_quarter_turns == rhs.canvas_quarter_turns &&
           lhs.canvas_mirrored == rhs.canvas_mirrored && lhs.gap == rhs.gap &&
           lhs.opacity == rhs.opacity && lhs.bold == rhs.bold && lhs.italic == rhs.italic &&
           lhs.horizontal_align == rhs.horizontal_align &&
           snow_canvas_utf8::fieldsEqual(lhs.text_utf8, lhs.text_utf8_len, rhs.text_utf8,
                                         rhs.text_utf8_len, SNOW_WATERMARK_TEXT_CAPACITY) &&
           snow_canvas_utf8::fieldsEqual(lhs.template_value_utf8, lhs.template_value_utf8_len,
                                         rhs.template_value_utf8, rhs.template_value_utf8_len,
                                         sizeof(lhs.template_value_utf8)) &&
           lhs.has_template_application_time == rhs.has_template_application_time &&
           lhs.template_application_time.year == rhs.template_application_time.year &&
           lhs.template_application_time.month == rhs.template_application_time.month &&
           lhs.template_application_time.day == rhs.template_application_time.day &&
           lhs.template_application_time.hour == rhs.template_application_time.hour &&
           lhs.template_application_time.minute == rhs.template_application_time.minute &&
           lhs.template_application_time.second == rhs.template_application_time.second &&
           snow_canvas_utf8::fieldsEqual(lhs.font_family_utf8, lhs.font_family_utf8_len,
                                         rhs.font_family_utf8, rhs.font_family_utf8_len,
                                         SNOW_WATERMARK_FONT_FAMILY_CAPACITY);
}

bool spotlightConfigsEqual(const SnowSpotlightConfig& lhs, const SnowSpotlightConfig& rhs) {
    return colorsEqual(lhs.color, rhs.color) && lhs.opacity == rhs.opacity;
}

bool historyStatesEqual(const SnowHistoryState& lhs, const SnowHistoryState& rhs) {
    return lhs.can_undo == rhs.can_undo && lhs.can_redo == rhs.can_redo;
}

bool snapConfigsEqual(const SnowSnapConfig& lhs, const SnowSnapConfig& rhs) {
    return lhs.enabled == rhs.enabled && lhs.enable_point_snaps == rhs.enable_point_snaps &&
           lhs.enable_gap_snaps == rhs.enable_gap_snaps && lhs.show_guides == rhs.show_guides &&
           lhs.show_gap_size == rhs.show_gap_size && lhs.distance == rhs.distance &&
           colorsEqual(lhs.line_color, rhs.line_color) && lhs.line_width == rhs.line_width &&
           lhs.marker_size == rhs.marker_size && lhs.gap_dash_length == rhs.gap_dash_length &&
           lhs.gap_dash_gap == rhs.gap_dash_gap;
}

bool gridConfigsEqual(const SnowGridConfig& lhs, const SnowGridConfig& rhs) {
    return lhs.enabled == rhs.enabled && lhs.size == rhs.size;
}

Changes diffSnapshots(const Snapshot& previous, const Snapshot& next) {
    return Changes{
        previous.activeTool != next.activeTool,
        previous.symbolType != next.symbolType || previous.symbolWidth != next.symbolWidth ||
            !styleToolbarStatesEqual(previous.styleToolbarState, next.styleToolbarState) ||
            !watermarkConfigsEqual(previous.watermarkConfig, next.watermarkConfig) ||
            !spotlightConfigsEqual(previous.spotlightConfig, next.spotlightConfig),
        !historyStatesEqual(previous.historyState, next.historyState),
        !snapConfigsEqual(previous.snapConfig, next.snapConfig),
        !gridConfigsEqual(previous.gridConfig, next.gridConfig),
    };
}

bool readSnapshot(SnowRuntime runtime, SnowViewport viewport, Snapshot* outSnapshot) {
    if (runtime == nullptr || viewport == nullptr || outSnapshot == nullptr) {
        return false;
    }

    Snapshot snapshot;
    if (snow_viewport_get_active_tool(runtime, viewport, &snapshot.activeTool) != SNOW_OK) {
        return false;
    }
    if (snow_viewport_get_style_toolbar_state_v3(runtime, viewport, &snapshot.styleToolbarState,
                                                 &snapshot.symbolType,
                                                 &snapshot.symbolWidth) != SNOW_OK) {
        return false;
    }
    if (snow_viewport_get_watermark_config(runtime, viewport, &snapshot.watermarkConfig) !=
        SNOW_OK) {
        return false;
    }
    if (snow_viewport_get_spotlight_config(runtime, viewport, &snapshot.spotlightConfig) !=
        SNOW_OK) {
        return false;
    }
    if (snow_runtime_get_history_state(runtime, &snapshot.historyState) != SNOW_OK) {
        return false;
    }
    if (snow_viewport_get_snap_config(runtime, viewport, &snapshot.snapConfig) != SNOW_OK) {
        return false;
    }
    if (snow_viewport_get_grid_config(runtime, viewport, &snapshot.gridConfig) != SNOW_OK) {
        return false;
    }

    *outSnapshot = snapshot;
    return true;
}

const Snapshot& Store::snapshot() const {
    return m_snapshot;
}

void Store::reset() {
    m_snapshot = Snapshot{};
}

void Store::applyEngineConfigDefaults(const SnowEngineConfig& config) {
    m_snapshot.snapConfig = config.snap;
    m_snapshot.gridConfig = config.grid;
}

bool Store::refresh(SnowRuntime runtime, SnowViewport viewport, Changes* outChanges) {
    Snapshot next;
    if (!readSnapshot(runtime, viewport, &next)) {
        return false;
    }

    if (outChanges != nullptr) {
        *outChanges = diffSnapshots(m_snapshot, next);
    }
    m_snapshot = next;
    return true;
}

} // namespace snow_canvas_state
