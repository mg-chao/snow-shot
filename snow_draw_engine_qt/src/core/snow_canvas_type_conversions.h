#pragma once

#include "snow_draw_engine.h"
#include "snow_draw_engine_qt/snow_canvas_types.h"

namespace snow_canvas_types {

QColor toQColor(const SnowColorRgba8& color);
SnowColorRgba8 toEngineColor(const QColor& color);

SnowCanvasTool toCanvasTool(SnowActiveTool tool);
SnowActiveTool toEngineTool(SnowCanvasTool tool);

SnowCanvasStyleToolbarSource toCanvasStyleToolbarSource(SnowStyleToolbarSource source);

SnowShapeKind toEngineShapeKind(SnowCanvasShapeKind kind);

SnowCanvasArrowhead toCanvasArrowhead(SnowArrowhead arrowhead);
SnowArrowhead toEngineArrowhead(SnowCanvasArrowhead arrowhead);

SnowCanvasArrowType toCanvasArrowType(SnowArrowType arrowType);
SnowArrowType toEngineArrowType(SnowCanvasArrowType arrowType);

SnowCanvasTextHorizontalAlign toCanvasTextHorizontalAlign(SnowTextHorizontalAlign align);
SnowTextHorizontalAlign toEngineTextHorizontalAlign(SnowCanvasTextHorizontalAlign align);

SnowCanvasTextVerticalAlign toCanvasTextVerticalAlign(SnowTextVerticalAlign align);
SnowTextVerticalAlign toEngineTextVerticalAlign(SnowCanvasTextVerticalAlign align);

SnowCanvasFillStyle toCanvasFillStyle(SnowFillStyle fillStyle);
SnowFillStyle toEngineFillStyle(SnowCanvasFillStyle fillStyle);

SnowCanvasStrokeStyle toCanvasStrokeStyle(SnowStrokeStyle strokeStyle);
SnowStrokeStyle toEngineStrokeStyle(SnowCanvasStrokeStyle strokeStyle);

SnowCanvasStrokeRenderingStyle toCanvasStrokeRenderingStyle(SnowStrokeRenderingStyle style);
SnowStrokeRenderingStyle toEngineStrokeRenderingStyle(SnowCanvasStrokeRenderingStyle style);

SnowCanvasCornerRadii toCanvasCornerRadii(const SnowCornerRadii& cornerRadii);
SnowCornerRadii toEngineCornerRadii(const SnowCanvasCornerRadii& cornerRadii);

SnowCanvasShapeStyle toCanvasShapeStyle(const SnowShapeStyle& style);
SnowShapeStyle toEngineShapeStyle(const SnowCanvasShapeStyle& style);

bool validDistanceStyle(const SnowCanvasDistanceStyle& style);
bool validMagnifierStyle(const SnowCanvasMagnifierStyle& style);
SnowCanvasMagnifierStyle toCanvasMagnifierStyle(const SnowMagnifierStyle& style);
SnowMagnifierStyle toEngineMagnifierStyle(const SnowCanvasMagnifierStyle& style);
bool validAngleStyle(const SnowCanvasAngleStyle& style);
bool validBracketStyle(const SnowCanvasBracketStyle& style);
SnowCanvasAngleStyle toCanvasAngleStyle(const SnowAngleStyle& style);
SnowCanvasBracketStyle toCanvasBracketStyle(const SnowBracketStyle& style,
                                            SnowSymbolType symbolType, double symbolWidth);
SnowAngleStyle toEngineAngleStyle(const SnowCanvasAngleStyle& style);
SnowBracketStyle toEngineBracketStyle(const SnowCanvasBracketStyle& style);
SnowCanvasDistanceStyle toCanvasDistanceStyle(const SnowDistanceStyle& style);
SnowDistanceStyle toEngineDistanceStyle(const SnowCanvasDistanceStyle& style);

SnowCanvasTextStyle toCanvasTextStyle(const SnowTextStyle& style);
SnowTextStyle toEngineTextStyle(const SnowCanvasTextStyle& style);

SnowCanvasSerialNumberStyle toCanvasSerialNumberStyle(const SnowSerialNumberStyle& style);
SnowSerialNumberStyle toEngineSerialNumberStyle(const SnowCanvasSerialNumberStyle& style);

SnowCanvasStyleToolbarState
toCanvasStyleToolbarState(const SnowStyleToolbarState& state,
                          SnowSymbolType symbolType = SNOW_SYMBOL_BRACKET,
                          double symbolWidth = 24.0);

SnowCanvasHistoryState toCanvasHistoryState(const SnowHistoryState& state);

SnowCanvasSnapConfig toCanvasSnapConfig(const SnowSnapConfig& config);
SnowSnapConfig toEngineSnapConfig(const SnowCanvasSnapConfig& config);

SnowCanvasGridConfig toCanvasGridConfig(const SnowGridConfig& config);
SnowGridConfig toEngineGridConfig(const SnowCanvasGridConfig& config);

SnowCanvasSpotlightConfig toCanvasSpotlightConfig(const SnowSpotlightConfig& config);
SnowSpotlightConfig toEngineSpotlightConfig(const SnowCanvasSpotlightConfig& config);

SnowCanvasWatermarkConfig toCanvasWatermarkConfig(const SnowWatermarkConfig& config);
SnowWatermarkConfig toEngineWatermarkConfig(const SnowCanvasWatermarkConfig& config);

bool toEngineTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults,
                                        SnowTextAndArrowCreationStyles& styles);
bool toEngineStyleDefaults(const SnowCanvasStyleDefaults& defaults,
                           SnowStyleDefaults& engineDefaults);

} // namespace snow_canvas_types
