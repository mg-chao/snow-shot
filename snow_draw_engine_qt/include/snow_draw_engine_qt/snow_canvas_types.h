#pragma once

#include <QColor>
#include <QRectF>
#include <QString>
#include <QtGlobal>

#include <cstring>
#include <algorithm>
#include <cmath>
#include <optional>
#include <QSet>
#include <QVector>

inline bool snowCanvasExactDoubleEqual(double lhs, double rhs) noexcept {
    return std::memcmp(&lhs, &rhs, sizeof(double)) == 0;
}

// Match the engine contract; controls limit adjustments to 0.5 or greater.
inline double snowCanvasNormalizeArrowRatio(double value) noexcept {
    return std::isfinite(value) && value > 0.0 ? std::min(value, 3.0) : 1.0;
}

enum class SnowCanvasTool {
    Select,
    Shape,
    Arrow,
    Line,
    FreeDraw,
    RectangleHighlight,
    Highlight = RectangleHighlight,
    Eraser,
    RectangleFilter,
    Filter = RectangleFilter,
    Watermark,
    Text,
    SerialNumber,
    PenHighlight,
    PenFilter,
    Spotlight,
    AutoFilter,
    RectangleEraser,
    BrushEraser,
    Distance,
    Angle,
    Magnifier,
    SpeechBubble,
    Bracket,
};

enum class SnowCanvasCursorLayer {
    CanvasTool,
    Host,
};

enum class SnowCanvasStyleToolbarSource {
    DefaultRectangle,
    SelectedRectangle,
    DefaultArrow,
    SelectedArrow,
    DefaultLine,
    SelectedLine,
    DefaultFreeDraw,
    SelectedFreeDraw,
    DefaultRectangleHighlight,
    SelectedRectangleHighlight,
    Eraser,
    DefaultRectangleFilter,
    DefaultFilter = DefaultRectangleFilter,
    SelectedRectangleFilter,
    SelectedFilter = SelectedRectangleFilter,
    Watermark,
    DefaultText,
    SelectedText,
    DefaultSerialNumber,
    SelectedSerialNumber,
    DefaultPenHighlight,
    SelectedPenHighlight,
    DefaultPenFilter,
    SelectedPenFilter,
    DefaultSpotlight,
    SelectedSpotlight,
    DefaultRectangleEraser,
    DefaultBrushEraser,
    DefaultDistance,
    SelectedDistance,
    DefaultAngle,
    SelectedAngle,
    DefaultMagnifier,
    SelectedMagnifier,
    DefaultSpeechBubble,
    SelectedSpeechBubble,
    DefaultBracket,
    SelectedBracket,
};

enum SnowCanvasTextStyleMixedFlag : quint32 {
    SnowCanvasTextStyleMixedColor = 1u << 0,
    SnowCanvasTextStyleMixedFontSize = 1u << 1,
    SnowCanvasTextStyleMixedFontFamily = 1u << 2,
    SnowCanvasTextStyleMixedFill = 1u << 3,
    SnowCanvasTextStyleMixedFillStyle = 1u << 4,
    SnowCanvasTextStyleMixedStroke = 1u << 5,
    SnowCanvasTextStyleMixedStrokeWidth = 1u << 6,
    SnowCanvasTextStyleMixedCornerRadii = 1u << 7,
    SnowCanvasTextStyleMixedHorizontalAlign = 1u << 8,
    SnowCanvasTextStyleMixedVerticalAlign = 1u << 9,
    SnowCanvasTextStyleMixedOpacity = 1u << 10,
    SnowCanvasTextStyleMixedBold = 1u << 11,
    SnowCanvasTextStyleMixedItalic = 1u << 12,
};
inline constexpr quint32 SnowCanvasTextStyleAllProperties = (1u << 13) - 1u;

enum SnowCanvasSerialNumberStyleMixedFlag : quint32 {
    SnowCanvasSerialNumberStyleMixedNumber = 1u << 0,
    SnowCanvasSerialNumberStyleMixedColor = 1u << 1,
    SnowCanvasSerialNumberStyleMixedFill = 1u << 2,
    SnowCanvasSerialNumberStyleMixedFillStyle = 1u << 3,
    SnowCanvasSerialNumberStyleMixedFontSize = 1u << 4,
    SnowCanvasSerialNumberStyleMixedFontFamily = 1u << 5,
    SnowCanvasSerialNumberStyleMixedStrokeWidth = 1u << 6,
    SnowCanvasSerialNumberStyleMixedStrokeStyle = 1u << 7,
    SnowCanvasSerialNumberStyleMixedOpacity = 1u << 8,
    SnowCanvasSerialNumberStyleMixedType = 1u << 9,
    SnowCanvasSerialNumberStyleMixedNumericType = 1u << 10,
    SnowCanvasSerialNumberStyleMixedStrokeRenderingStyle = 1u << 11,
};

enum class SnowCanvasSerialNumberNumericType : quint32 {
    Arabic = 0,
    Roman = 1,
    LowercaseLetters = 2,
    UppercaseLetters = 3,
    Chinese = 4,
};

enum class SnowCanvasSerialNumberType : quint32 {
    OutlinedCircle = 0,
    SolidCircle = 1,
    OutlinedSquare = 2,
    SolidSquare = 3,
    Circle = 4,
};

enum class SnowCanvasBrushMode { Regular, PressureSensitive };

enum SnowCanvasShapeStyleMixedFlag : quint32 {
    SnowCanvasShapeStyleMixedArrowOutlineColor = 1u << 16,
    SnowCanvasShapeStyleMixedArrowOutlineWidth = 1u << 17,
    SnowCanvasShapeStyleMixedStrokeRenderingStyle = 1u << 15,
    SnowCanvasShapeStyleMixedBrushMode = 1u << 14,
    SnowCanvasShapeStyleMixedFill = 1u << 0,
    SnowCanvasShapeStyleMixedFillStyle = 1u << 1,
    SnowCanvasShapeStyleMixedStroke = 1u << 2,
    SnowCanvasShapeStyleMixedStrokeWidth = 1u << 3,
    SnowCanvasShapeStyleMixedCornerRadii = 1u << 4,
    SnowCanvasShapeStyleMixedStartArrowhead = 1u << 5,
    SnowCanvasShapeStyleMixedEndArrowhead = 1u << 6,
    SnowCanvasShapeStyleMixedStrokeStyle = 1u << 7,
    SnowCanvasShapeStyleMixedArrowShaftType = 1u << 12,
    SnowCanvasShapeStyleMixedArrowRatio = 1u << 13,
    SnowCanvasShapeStyleMixedArrowType = 1u << 8,
    SnowCanvasShapeStyleMixedOpacity = 1u << 9,
    SnowCanvasShapeStyleMixedHighlightShape = 1u << 10,
    SnowCanvasShapeStyleMixedShape = 1u << 11,
};

enum class SnowCanvasSelectionOrder {
    SendToBack = 0,
    SendBackward = 1,
    BringForward = 2,
    BringToFront = 3,
};

enum class SnowCanvasSelectionAlignment {
    AlignLeft = 0,
    AlignCenterHorizontally = 1,
    AlignRight = 2,
    AlignTop = 3,
    AlignCenterVertically = 4,
    AlignBottom = 5,
    DistributeHorizontally = 6,
    DistributeVertically = 7,
};

enum SnowCanvasShapeStyleProperty : quint32 {
    SnowCanvasShapeStylePropertyArrowOutlineColor = 1u << 16,
    SnowCanvasShapeStylePropertyArrowOutlineWidth = 1u << 17,
    SnowCanvasShapeStylePropertyStrokeRenderingStyle = 1u << 15,
    SnowCanvasShapeStylePropertyBrushMode = 1u << 14,
    SnowCanvasShapeStylePropertyFillColor = 1u << 0,
    SnowCanvasShapeStylePropertyFillStyle = 1u << 1,
    SnowCanvasShapeStylePropertyStrokeColor = 1u << 2,
    SnowCanvasShapeStylePropertyStrokeWidth = 1u << 3,
    SnowCanvasShapeStylePropertyCornerRadius = 1u << 4,
    SnowCanvasShapeStylePropertyStartArrowhead = 1u << 5,
    SnowCanvasShapeStylePropertyEndArrowhead = 1u << 6,
    SnowCanvasShapeStylePropertyStrokeStyle = 1u << 7,
    SnowCanvasShapeStylePropertyArrowShaftType = 1u << 12,
    SnowCanvasShapeStylePropertyArrowRatio = 1u << 13,
    SnowCanvasShapeStylePropertyArrowType = 1u << 8,
    SnowCanvasShapeStylePropertyOpacity = 1u << 9,
    SnowCanvasShapeStylePropertyShape = 1u << 11,
};

enum class SnowCanvasShapeKind {
    Rectangle,
    Arrow,
    Line,
    FreeDraw,
    RectangleHighlight,
    Highlight = RectangleHighlight,
    PenHighlight,
    Spotlight,
    SpeechBubble,
};

enum class SnowCanvasHighlightShape {
    Rectangle,
    Ellipse,
};

enum class SnowCanvasRectangleShape {
    Rectangle,
    Ellipse,
    Diamond,
    ThoughtBubble = 3,
};

enum class SnowCanvasMagnifierConnectionType {
    None = 0,
    LeaderLine = 1,
    Gradient = 2,
};

enum SnowCanvasMagnifierStyleProperty : quint32 {
    SnowCanvasMagnifierStylePropertyShape = 1u << 0,
    SnowCanvasMagnifierStylePropertyStrokeColor = 1u << 1,
    SnowCanvasMagnifierStylePropertyStrokeWidth = 1u << 2,
    SnowCanvasMagnifierStylePropertyFactor = 1u << 3,
    SnowCanvasMagnifierStylePropertyConnectionType = 1u << 4,
    SnowCanvasMagnifierStylePropertyLeaderArrowhead = 1u << 5,
    SnowCanvasMagnifierStylePropertyCornerRadius = 1u << 6,
    SnowCanvasMagnifierStylePropertyArrowRatio = 1u << 7,
    SnowCanvasMagnifierStylePropertySourceOutline = 1u << 8,
    SnowCanvasMagnifierStylePropertySharpMagnification = 1u << 9,
};
inline constexpr quint32 SnowCanvasMagnifierStyleAllProperties = (1u << 10) - 1u;

enum class SnowCanvasFilterType {
    Mosaic,
    GaussianBlur,
    Grayscale,
    Inversion,
    Emboss = 4,
    SmartErase = 5,
    Brightness = 6,
    RestoreBackground = 7,
};

// Capability flag returned alongside filterStyleMixed property bits.
constexpr quint32 SnowCanvasFilterStyleMixedContainsBothFamilies = 1u << 30;
constexpr quint32 SnowCanvasFilterStyleMixedContainsSmartErase = 1u << 31;

enum SnowCanvasFilterStyleProperty : quint32 {
    SnowCanvasFilterStylePropertyType = 1u << 0,
    SnowCanvasFilterStylePropertyStrength = 1u << 1,
    SnowCanvasFilterStylePropertyOpacity = 1u << 2,
    SnowCanvasFilterStylePropertyStrokeWidth = 1u << 3,
};

struct SnowCanvasFilterStyle {
    SnowCanvasFilterType type = SnowCanvasFilterType::Mosaic;
    double strength = 0.5;
    double opacity = 1.0;
    double strokeWidth = 2.0;
};

enum SnowCanvasBrushEraserStyleProperty : quint32 {
    SnowCanvasBrushEraserStylePropertyStrokeWidth = 1u << 0,
};

struct SnowCanvasBrushEraserStyle {
    double strokeWidth = 30.0;
};

inline bool operator==(const SnowCanvasBrushEraserStyle& lhs,
                       const SnowCanvasBrushEraserStyle& rhs) {
    return snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth);
}

inline bool operator!=(const SnowCanvasBrushEraserStyle& lhs,
                       const SnowCanvasBrushEraserStyle& rhs) {
    return !(lhs == rhs);
}

inline bool operator==(const SnowCanvasFilterStyle& lhs, const SnowCanvasFilterStyle& rhs) {
    return lhs.type == rhs.type && snowCanvasExactDoubleEqual(lhs.strength, rhs.strength) &&
           snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity) &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth);
}

inline bool operator!=(const SnowCanvasFilterStyle& lhs, const SnowCanvasFilterStyle& rhs) {
    return !(lhs == rhs);
}

enum class SnowCanvasArrowhead {
    None,
    Arrow,
    Bar,
    Dot,
    Circle,
    CircleOutline,
    Triangle,
    TriangleOutline,
    Diamond,
    DiamondOutline,
    CrowfootOne,
    CrowfootMany,
    CrowfootOneOrMany,
    IndentedTriangle,
};

enum class SnowCanvasArrowShaftType { Plain, Tapered };

enum class SnowCanvasArrowType {
    Straight,
    Curve,
    Elbow,
};

enum class SnowCanvasTextHorizontalAlign {
    Left,
    Center,
    Right,
};

enum class SnowCanvasTextVerticalAlign {
    Top,
    Center,
    Bottom,
};

enum class SnowCanvasFillStyle {
    Line,
    CrossLine,
    Solid,
    Border = 3,
};

enum class SnowCanvasStrokeStyle {
    Solid,
    Dashed,
    Dotted,
};

enum class SnowCanvasStrokeRenderingStyle {
    Architect = 0,
    Artist = 1,
    Cartoonist = 2,
};

struct SnowCanvasCornerRadii {
    double topLeft = 0.0;
    double topRight = 0.0;
    double bottomRight = 0.0;
    double bottomLeft = 0.0;
};

inline bool operator==(const SnowCanvasCornerRadii& lhs, const SnowCanvasCornerRadii& rhs) {
    return snowCanvasExactDoubleEqual(lhs.topLeft, rhs.topLeft) &&
           snowCanvasExactDoubleEqual(lhs.topRight, rhs.topRight) &&
           snowCanvasExactDoubleEqual(lhs.bottomRight, rhs.bottomRight) &&
           snowCanvasExactDoubleEqual(lhs.bottomLeft, rhs.bottomLeft);
}

inline bool operator!=(const SnowCanvasCornerRadii& lhs, const SnowCanvasCornerRadii& rhs) {
    return !(lhs == rhs);
}

enum class SnowCanvasSymbolType { Bracket, CheckMark, Cross };
enum class SnowCanvasBracketStyleProperty : quint32 {
    Stroke = 1,
    StrokeWidth = 2,
    Type = 4,
    Width = 8,
    All = 15
};
struct SnowCanvasBracketStyle {
    QColor stroke = QColor(0xf5, 0x22, 0x2d);
    double strokeWidth = 2.0;
    SnowCanvasSymbolType symbolType = SnowCanvasSymbolType::Bracket;
    double symbolWidth = 24.0;
};
inline bool operator==(const SnowCanvasBracketStyle& lhs, const SnowCanvasBracketStyle& rhs) {
    return lhs.symbolType == rhs.symbolType && lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.symbolWidth, rhs.symbolWidth) &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth);
}
inline bool operator!=(const SnowCanvasBracketStyle& lhs, const SnowCanvasBracketStyle& rhs) {
    return !(lhs == rhs);
}
enum class SnowCanvasAngleUnit { Degrees, Radians };
enum class SnowCanvasAngleType { Directed, Interior };

enum class SnowCanvasAngleStyleProperty : quint32 {
    Stroke = 1u << 0,
    StrokeWidth = 1u << 1,
    Unit = 1u << 2,
    DecimalPlaces = 1u << 3,
    Type = 1u << 4,
    All = (1u << 5) - 1u,
};

struct SnowCanvasAngleStyle {
    QColor stroke = QColor(0xf5, 0x22, 0x2d);
    double strokeWidth = 2.0;
    SnowCanvasAngleUnit unit = SnowCanvasAngleUnit::Degrees;
    quint32 decimalPlaces = 0;
    SnowCanvasAngleType angleType = SnowCanvasAngleType::Directed;
};

inline bool operator==(const SnowCanvasAngleStyle& lhs, const SnowCanvasAngleStyle& rhs) {
    return lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) && lhs.unit == rhs.unit &&
           lhs.decimalPlaces == rhs.decimalPlaces && lhs.angleType == rhs.angleType;
}

inline bool operator!=(const SnowCanvasAngleStyle& lhs, const SnowCanvasAngleStyle& rhs) {
    return !(lhs == rhs);
}

enum class SnowCanvasDistanceUnit { Px, Cm, M, Km, Mm, Pt, In, Ft, Um };

enum SnowCanvasDistanceStyleProperty : quint32 {
    SnowCanvasDistanceStylePropertyStrokeColor = 1u << 0,
    SnowCanvasDistanceStylePropertyStrokeWidth = 1u << 1,
    SnowCanvasDistanceStylePropertyFactor = 1u << 2,
    SnowCanvasDistanceStylePropertyUnit = 1u << 3,
    SnowCanvasDistanceStylePropertyDecimalPlaces = 1u << 4,
    SnowCanvasDistanceStylePropertyEndpointScale = 1u << 5,
    SnowCanvasDistanceStylePropertyEndpointStyle = 1u << 6,
};
inline constexpr quint32 SnowCanvasDistanceStyleAllProperties = (1u << 7) - 1u;
enum SnowCanvasDistanceStyleMixedFlag : quint32 {
    SnowCanvasDistanceStyleMixedStrokeColor = 1u << 0,
    SnowCanvasDistanceStyleMixedStrokeWidth = 1u << 1,
    SnowCanvasDistanceStyleMixedFactor = 1u << 2,
    SnowCanvasDistanceStyleMixedUnit = 1u << 3,
    SnowCanvasDistanceStyleMixedDecimalPlaces = 1u << 4,
    SnowCanvasDistanceStyleMixedEndpointScale = 1u << 5,
    SnowCanvasDistanceStyleMixedEndpointStyle = 1u << 6,
};

struct SnowCanvasDistanceStyle {
    QColor stroke = QColor(0xf5, 0x22, 0x2d);
    double strokeWidth = 2.0;
    double factor = 1.0;
    SnowCanvasDistanceUnit unit = SnowCanvasDistanceUnit::Cm;
    int decimalPlaces = 0;
    double endpointScale = 1.0;
    SnowCanvasArrowhead endpointStyle = SnowCanvasArrowhead::Bar;
};
inline bool operator==(const SnowCanvasDistanceStyle& lhs, const SnowCanvasDistanceStyle& rhs) {
    return lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           snowCanvasExactDoubleEqual(lhs.factor, rhs.factor) && lhs.unit == rhs.unit &&
           lhs.decimalPlaces == rhs.decimalPlaces &&
           snowCanvasExactDoubleEqual(lhs.endpointScale, rhs.endpointScale) &&
           lhs.endpointStyle == rhs.endpointStyle;
}
inline bool operator!=(const SnowCanvasDistanceStyle& lhs, const SnowCanvasDistanceStyle& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasShapeStyle {
    QColor fill;
    SnowCanvasFillStyle fillStyle = SnowCanvasFillStyle::Solid;
    QColor stroke;
    double strokeWidth = 0.0;
    SnowCanvasCornerRadii cornerRadii;
    SnowCanvasArrowhead startArrowhead = SnowCanvasArrowhead::None;
    SnowCanvasArrowhead endArrowhead = SnowCanvasArrowhead::None;
    SnowCanvasStrokeStyle strokeStyle = SnowCanvasStrokeStyle::Solid;
    SnowCanvasArrowType arrowType = SnowCanvasArrowType::Straight;
    SnowCanvasArrowShaftType arrowShaftType = SnowCanvasArrowShaftType::Plain;
    double arrowRatio = 1.0;
    double opacity = 1.0;
    SnowCanvasHighlightShape highlightShape = SnowCanvasHighlightShape::Rectangle;
    SnowCanvasRectangleShape shape = SnowCanvasRectangleShape::Rectangle;
    SnowCanvasBrushMode brushMode = SnowCanvasBrushMode::Regular;
    SnowCanvasStrokeRenderingStyle strokeRenderingStyle = SnowCanvasStrokeRenderingStyle::Architect;
    QColor arrowOutlineColor{0xff, 0xcc, 0xc7};
    double arrowOutlineWidth = 0.0;
};

struct SnowCanvasMagnifierStyle {
    SnowCanvasRectangleShape shape = SnowCanvasRectangleShape::Rectangle;
    QColor stroke{0xf5, 0x22, 0x2d};
    double strokeWidth = 2.0;
    double factor = 2.0;
    SnowCanvasMagnifierConnectionType connectionType = SnowCanvasMagnifierConnectionType::Gradient;
    bool sourceOutline = true;
    SnowCanvasArrowhead leaderArrowhead = SnowCanvasArrowhead::None;
    SnowCanvasCornerRadii cornerRadii{6.0, 6.0, 6.0, 6.0};
    double arrowRatio = 1.0;
    bool sharpMagnification = false;
};

inline bool operator==(const SnowCanvasMagnifierStyle& lhs, const SnowCanvasMagnifierStyle& rhs) {
    return lhs.shape == rhs.shape && lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           snowCanvasExactDoubleEqual(lhs.factor, rhs.factor) &&
           lhs.connectionType == rhs.connectionType && lhs.sourceOutline == rhs.sourceOutline &&
           lhs.sharpMagnification == rhs.sharpMagnification &&
           lhs.leaderArrowhead == rhs.leaderArrowhead && lhs.cornerRadii == rhs.cornerRadii &&
           snowCanvasExactDoubleEqual(lhs.arrowRatio, rhs.arrowRatio);
}

inline bool operator!=(const SnowCanvasMagnifierStyle& lhs, const SnowCanvasMagnifierStyle& rhs) {
    return !(lhs == rhs);
}

inline bool operator==(const SnowCanvasShapeStyle& lhs, const SnowCanvasShapeStyle& rhs) {
    return lhs.arrowOutlineColor == rhs.arrowOutlineColor &&
           snowCanvasExactDoubleEqual(lhs.arrowOutlineWidth, rhs.arrowOutlineWidth) &&
           lhs.fill == rhs.fill && lhs.fillStyle == rhs.fillStyle && lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           lhs.cornerRadii == rhs.cornerRadii && lhs.startArrowhead == rhs.startArrowhead &&
           lhs.endArrowhead == rhs.endArrowhead && lhs.strokeStyle == rhs.strokeStyle &&
           lhs.arrowType == rhs.arrowType &&
           snowCanvasExactDoubleEqual(lhs.arrowRatio, rhs.arrowRatio) &&
           lhs.arrowShaftType == rhs.arrowShaftType &&
           snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity) &&
           lhs.highlightShape == rhs.highlightShape && lhs.shape == rhs.shape &&
           lhs.brushMode == rhs.brushMode && lhs.strokeRenderingStyle == rhs.strokeRenderingStyle;
}

inline bool operator!=(const SnowCanvasShapeStyle& lhs, const SnowCanvasShapeStyle& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasWatermarkTemplateApplicationTime {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

inline bool operator==(const SnowCanvasWatermarkTemplateApplicationTime& lhs,
                       const SnowCanvasWatermarkTemplateApplicationTime& rhs) {
    return lhs.year == rhs.year && lhs.month == rhs.month && lhs.day == rhs.day &&
           lhs.hour == rhs.hour && lhs.minute == rhs.minute && lhs.second == rhs.second;
}

inline bool operator!=(const SnowCanvasWatermarkTemplateApplicationTime& lhs,
                       const SnowCanvasWatermarkTemplateApplicationTime& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasWatermarkConfig {
    QColor color = QColor(0, 0, 0, 255);
    QString text;
    QString templateValue;
    std::optional<SnowCanvasWatermarkTemplateApplicationTime> templateApplicationTime;
    double fontSize = 16.0;
    QString fontFamily;
    double angle = 30.0;
    double gap = 56.0;
    double opacity = 0.16;
    bool bold = false;
    bool italic = false;
    SnowCanvasTextHorizontalAlign horizontalAlign = SnowCanvasTextHorizontalAlign::Center;
    bool mirrored = false;
    quint8 canvasQuarterTurns = 0;
    bool canvasMirrored = false;
};

inline QString snowCanvasNormalizeWatermarkLineBreaks(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    text.replace(QChar::LineSeparator, u'\n');
    text.replace(QChar::ParagraphSeparator, u'\n');
    return text;
}

inline QString snowCanvasNormalizeWatermarkText(const QString& text) {
    QString normalized = snowCanvasNormalizeWatermarkLineBreaks(text);
    return normalized.contains(u'\n') ? normalized : normalized.trimmed();
}

struct SnowCanvasSpotlightConfig {
    QColor color = QColor(0, 0, 0, 255);
    double opacity = 0.64;
};

inline bool operator==(const SnowCanvasSpotlightConfig& lhs, const SnowCanvasSpotlightConfig& rhs) {
    return lhs.color == rhs.color && snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity);
}

inline bool operator!=(const SnowCanvasSpotlightConfig& lhs, const SnowCanvasSpotlightConfig& rhs) {
    return !(lhs == rhs);
}

inline bool operator==(const SnowCanvasWatermarkConfig& lhs, const SnowCanvasWatermarkConfig& rhs) {
    return lhs.color == rhs.color && lhs.text == rhs.text &&
           lhs.templateValue == rhs.templateValue &&
           lhs.templateApplicationTime == rhs.templateApplicationTime &&
           snowCanvasExactDoubleEqual(lhs.fontSize, rhs.fontSize) &&
           lhs.fontFamily == rhs.fontFamily && snowCanvasExactDoubleEqual(lhs.angle, rhs.angle) &&
           snowCanvasExactDoubleEqual(lhs.gap, rhs.gap) &&
           snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity) && lhs.bold == rhs.bold &&
           lhs.italic == rhs.italic && lhs.horizontalAlign == rhs.horizontalAlign &&
           lhs.mirrored == rhs.mirrored && lhs.canvasQuarterTurns == rhs.canvasQuarterTurns &&
           lhs.canvasMirrored == rhs.canvasMirrored;
}

inline bool operator!=(const SnowCanvasWatermarkConfig& lhs, const SnowCanvasWatermarkConfig& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasRectangleShapeStyle {
    QColor fill;
    SnowCanvasFillStyle fillStyle = SnowCanvasFillStyle::Solid;
    QColor stroke;
    double strokeWidth = 0.0;
    SnowCanvasStrokeStyle strokeStyle = SnowCanvasStrokeStyle::Solid;
    SnowCanvasCornerRadii cornerRadii{6.0, 6.0, 6.0, 6.0};
    SnowCanvasStrokeRenderingStyle strokeRenderingStyle = SnowCanvasStrokeRenderingStyle::Architect;
};

inline bool operator==(const SnowCanvasRectangleShapeStyle& lhs,
                       const SnowCanvasRectangleShapeStyle& rhs) {
    return lhs.fill == rhs.fill && lhs.fillStyle == rhs.fillStyle && lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           lhs.strokeStyle == rhs.strokeStyle && lhs.cornerRadii == rhs.cornerRadii &&
           lhs.strokeRenderingStyle == rhs.strokeRenderingStyle;
}

inline bool operator!=(const SnowCanvasRectangleShapeStyle& lhs,
                       const SnowCanvasRectangleShapeStyle& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasArrowStyle {
    QColor stroke;
    double strokeWidth = 0.0;
    SnowCanvasArrowhead startArrowhead = SnowCanvasArrowhead::None;
    SnowCanvasArrowhead endArrowhead = SnowCanvasArrowhead::None;
    SnowCanvasStrokeStyle strokeStyle = SnowCanvasStrokeStyle::Solid;
    SnowCanvasArrowType arrowType = SnowCanvasArrowType::Straight;
    SnowCanvasArrowShaftType arrowShaftType = SnowCanvasArrowShaftType::Plain;
    double arrowRatio = 1.0;
    SnowCanvasStrokeRenderingStyle strokeRenderingStyle = SnowCanvasStrokeRenderingStyle::Architect;
    QColor arrowOutlineColor{0xff, 0xcc, 0xc7};
    double arrowOutlineWidth = 0.0;
};

inline bool operator==(const SnowCanvasArrowStyle& lhs, const SnowCanvasArrowStyle& rhs) {
    return lhs.arrowOutlineColor == rhs.arrowOutlineColor &&
           snowCanvasExactDoubleEqual(lhs.arrowOutlineWidth, rhs.arrowOutlineWidth) &&
           lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           lhs.startArrowhead == rhs.startArrowhead && lhs.endArrowhead == rhs.endArrowhead &&
           lhs.strokeStyle == rhs.strokeStyle && lhs.arrowType == rhs.arrowType &&
           snowCanvasExactDoubleEqual(lhs.arrowRatio, rhs.arrowRatio) &&
           lhs.arrowShaftType == rhs.arrowShaftType &&
           lhs.strokeRenderingStyle == rhs.strokeRenderingStyle;
}

inline bool operator!=(const SnowCanvasArrowStyle& lhs, const SnowCanvasArrowStyle& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasTextStyle {
    QColor color{0xf4, 0x21, 0x2c};
    double fontSize = 30.0;
    QString fontFamily;
    QColor fill;
    SnowCanvasFillStyle fillStyle = SnowCanvasFillStyle::Solid;
    QColor stroke{0xff, 0xcc, 0xc7};
    double strokeWidth = 0.0;
    SnowCanvasCornerRadii cornerRadii{6.0, 6.0, 6.0, 6.0};
    SnowCanvasTextHorizontalAlign horizontalAlign = SnowCanvasTextHorizontalAlign::Left;
    SnowCanvasTextVerticalAlign verticalAlign = SnowCanvasTextVerticalAlign::Center;
    double opacity = 1.0;
    bool bold = false;
    bool italic = false;
};

inline bool operator==(const SnowCanvasTextStyle& lhs, const SnowCanvasTextStyle& rhs) {
    return lhs.color == rhs.color && snowCanvasExactDoubleEqual(lhs.fontSize, rhs.fontSize) &&
           lhs.fontFamily == rhs.fontFamily && lhs.fill == rhs.fill &&
           lhs.fillStyle == rhs.fillStyle && lhs.stroke == rhs.stroke &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           lhs.cornerRadii == rhs.cornerRadii && lhs.horizontalAlign == rhs.horizontalAlign &&
           lhs.verticalAlign == rhs.verticalAlign &&
           snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity) && lhs.bold == rhs.bold &&
           lhs.italic == rhs.italic;
}

inline bool operator!=(const SnowCanvasTextStyle& lhs, const SnowCanvasTextStyle& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasSerialNumberStyle {
    qint64 number = 1;
    SnowCanvasSerialNumberType type = SnowCanvasSerialNumberType::OutlinedCircle;
    SnowCanvasSerialNumberNumericType numericType = SnowCanvasSerialNumberNumericType::Arabic;
    QColor color{0xf4, 0x21, 0x2c};
    QColor fill;
    SnowCanvasFillStyle fillStyle = SnowCanvasFillStyle::Solid;
    double fontSize = 24.0;
    QString fontFamily;
    double strokeWidth = 2.0;
    SnowCanvasStrokeStyle strokeStyle = SnowCanvasStrokeStyle::Solid;
    double opacity = 1.0;
    SnowCanvasStrokeRenderingStyle strokeRenderingStyle = SnowCanvasStrokeRenderingStyle::Architect;
};

inline bool operator==(const SnowCanvasSerialNumberStyle& lhs,
                       const SnowCanvasSerialNumberStyle& rhs) {
    return lhs.number == rhs.number && lhs.type == rhs.type && lhs.numericType == rhs.numericType &&
           lhs.color == rhs.color && lhs.fill == rhs.fill && lhs.fillStyle == rhs.fillStyle &&
           snowCanvasExactDoubleEqual(lhs.fontSize, rhs.fontSize) &&
           lhs.fontFamily == rhs.fontFamily &&
           snowCanvasExactDoubleEqual(lhs.strokeWidth, rhs.strokeWidth) &&
           lhs.strokeStyle == rhs.strokeStyle &&
           snowCanvasExactDoubleEqual(lhs.opacity, rhs.opacity) &&
           lhs.strokeRenderingStyle == rhs.strokeRenderingStyle;
}

inline bool operator!=(const SnowCanvasSerialNumberStyle& lhs,
                       const SnowCanvasSerialNumberStyle& rhs) {
    return !(lhs == rhs);
}

enum SnowCanvasTextCreationScenario : quint32 {
    SnowCanvasStandaloneText = 1u,
    SnowCanvasSerialNumberText = 2u,
    SnowCanvasSpeechBubbleText = 4u,
    SnowCanvasShapeText = 8u,
    SnowCanvasArrowText = 16u,
};
enum SnowCanvasArrowCreationScenario : quint32 {
    SnowCanvasStandaloneArrow = 1u,
    SnowCanvasSerialNumberArrow = 2u,
};

struct SnowCanvasBoundStyles {
    SnowCanvasTextStyle serialNumberText;
    SnowCanvasTextStyle speechBubbleText;
    SnowCanvasTextStyle shapeText;
    SnowCanvasTextStyle arrowText;
    SnowCanvasShapeStyle serialNumberArrow;
    bool operator==(const SnowCanvasBoundStyles& rhs) const {
        return serialNumberText == rhs.serialNumberText &&
               speechBubbleText == rhs.speechBubbleText && shapeText == rhs.shapeText &&
               arrowText == rhs.arrowText && serialNumberArrow == rhs.serialNumberArrow;
    }

    static SnowCanvasBoundStyles fromStandalone(const SnowCanvasTextStyle& text,
                                                const SnowCanvasShapeStyle& arrow) {
        auto centered = text;
        centered.horizontalAlign = SnowCanvasTextHorizontalAlign::Center;
        centered.verticalAlign = SnowCanvasTextVerticalAlign::Center;
        return {text, centered, text, centered, arrow};
    }
};

struct SnowCanvasStyleDefaults {
    SnowCanvasShapeStyle rectangle;
    SnowCanvasShapeStyle arrow;
    SnowCanvasShapeStyle line;
    SnowCanvasShapeStyle freeDraw;
    SnowCanvasShapeStyle rectangleHighlight;
    SnowCanvasShapeStyle penHighlight;
    SnowCanvasFilterStyle rectangleFilter;
    SnowCanvasFilterStyle penFilter;
    SnowCanvasTextStyle text;
    SnowCanvasSerialNumberStyle serialNumber;
    SnowCanvasWatermarkConfig watermark;
    SnowCanvasSpotlightConfig spotlight;
    SnowCanvasBrushEraserStyle brushEraser;
    SnowCanvasRectangleShape spotlightShape = SnowCanvasRectangleShape::Rectangle;
    SnowCanvasCornerRadii spotlightCornerRadii;
    SnowCanvasDistanceStyle distance;
    SnowCanvasAngleStyle angle;
    SnowCanvasBracketStyle bracket;
    SnowCanvasMagnifierStyle magnifier;
    SnowCanvasShapeStyle speechBubble = [] {
        SnowCanvasShapeStyle style;
        style.fill = QColor(0, 0, 0, 0);
        style.stroke = QColor(0x21, 0x6b, 0xa5);
        style.strokeWidth = 2.0;
        style.cornerRadii = {6.0, 6.0, 6.0, 6.0};
        return style;
    }();
    std::optional<SnowCanvasBoundStyles> bound{};
    SnowCanvasBoundStyles resolvedBoundStyles() const {
        return bound ? *bound : SnowCanvasBoundStyles::fromStandalone(text, arrow);
    }
    SnowCanvasBoundStyles& materializeBoundStyles() {
        if (!bound)
            bound = SnowCanvasBoundStyles::fromStandalone(text, arrow);
        return *bound;
    }
};

inline bool operator==(const SnowCanvasStyleDefaults& lhs, const SnowCanvasStyleDefaults& rhs) {
    return lhs.rectangle == rhs.rectangle && lhs.arrow == rhs.arrow && lhs.line == rhs.line &&
           lhs.freeDraw == rhs.freeDraw && lhs.rectangleHighlight == rhs.rectangleHighlight &&
           lhs.penHighlight == rhs.penHighlight && lhs.rectangleFilter == rhs.rectangleFilter &&
           lhs.penFilter == rhs.penFilter && lhs.text == rhs.text &&
           lhs.serialNumber == rhs.serialNumber && lhs.watermark == rhs.watermark &&
           lhs.spotlight == rhs.spotlight && lhs.brushEraser == rhs.brushEraser &&
           lhs.spotlightShape == rhs.spotlightShape &&
           lhs.spotlightCornerRadii == rhs.spotlightCornerRadii && lhs.distance == rhs.distance &&
           lhs.angle == rhs.angle && lhs.bracket == rhs.bracket && lhs.magnifier == rhs.magnifier &&
           lhs.speechBubble == rhs.speechBubble &&
           (lhs.bound && rhs.bound ? *lhs.bound == *rhs.bound
                                   : lhs.resolvedBoundStyles() == rhs.resolvedBoundStyles());
}

inline bool operator!=(const SnowCanvasStyleDefaults& lhs, const SnowCanvasStyleDefaults& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasRuntimeConfig {
    std::optional<SnowCanvasStyleDefaults> styleDefaults;
    QSet<SnowCanvasTool> quickSelectionDisabledTools{};
    bool automaticallySelectNewlyCreatedElements = false;
    QSet<SnowCanvasTool> automaticSelectionExcludedTools{
        SnowCanvasTool::FreeDraw, SnowCanvasTool::PenFilter, SnowCanvasTool::Text,
        SnowCanvasTool::SpeechBubble};
    std::optional<QColor> sharedCreationColor{};
};

struct SnowCanvasStyleToolbarState {
    SnowCanvasStyleToolbarSource source = SnowCanvasStyleToolbarSource::DefaultRectangle;
    quint32 selectedElementCount = 0;
    SnowCanvasShapeStyle shapeStyle;
    SnowCanvasTextStyle textStyle;
    SnowCanvasSerialNumberStyle serialNumberStyle;
    quint32 textStyleMixed = 0;
    quint32 serialNumberStyleMixed = 0;
    quint32 shapeStyleMixed = 0;
    SnowCanvasFilterStyle filterStyle;
    quint32 filterStyleMixed = 0;
    bool canEditArrowText = false;
    SnowCanvasBrushEraserStyle brushEraserStyle;
    SnowCanvasDistanceStyle distanceStyle;
    quint32 distanceStyleMixed = 0;
    SnowCanvasAngleStyle angleStyle;
    SnowCanvasBracketStyle bracketStyle;
    quint32 angleStyleMixed = 0;
    quint32 bracketStyleMixed = 0;
    // Calibrated length before applying the factor; zero without a single valid distance.
    double distanceMeasuredLength = 0.0;
    SnowCanvasMagnifierStyle magnifierStyle;
    quint32 magnifierStyleMixed = 0;
};

inline bool operator==(const SnowCanvasStyleToolbarState& lhs,
                       const SnowCanvasStyleToolbarState& rhs) {
    return lhs.canEditArrowText == rhs.canEditArrowText && lhs.source == rhs.source &&
           lhs.selectedElementCount == rhs.selectedElementCount &&
           lhs.shapeStyle == rhs.shapeStyle && lhs.textStyle == rhs.textStyle &&
           lhs.serialNumberStyle == rhs.serialNumberStyle &&
           lhs.textStyleMixed == rhs.textStyleMixed &&
           lhs.serialNumberStyleMixed == rhs.serialNumberStyleMixed &&
           lhs.shapeStyleMixed == rhs.shapeStyleMixed && lhs.filterStyle == rhs.filterStyle &&
           lhs.filterStyleMixed == rhs.filterStyleMixed &&
           lhs.brushEraserStyle == rhs.brushEraserStyle && lhs.distanceStyle == rhs.distanceStyle &&
           lhs.distanceStyleMixed == rhs.distanceStyleMixed && lhs.angleStyle == rhs.angleStyle &&
           lhs.angleStyleMixed == rhs.angleStyleMixed && lhs.bracketStyle == rhs.bracketStyle &&
           lhs.bracketStyleMixed == rhs.bracketStyleMixed &&
           lhs.distanceMeasuredLength == rhs.distanceMeasuredLength &&
           lhs.magnifierStyle == rhs.magnifierStyle &&
           lhs.magnifierStyleMixed == rhs.magnifierStyleMixed;
}

inline bool operator!=(const SnowCanvasStyleToolbarState& lhs,
                       const SnowCanvasStyleToolbarState& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasSerialNumberToolbarState {
    bool visible = false;
    QRectF geometry;
    bool canDecrease = false;
    bool canIncrease = false;
    bool canCreateText = false;
};

inline bool operator==(const SnowCanvasSerialNumberToolbarState& lhs,
                       const SnowCanvasSerialNumberToolbarState& rhs) {
    return lhs.visible == rhs.visible && lhs.geometry == rhs.geometry &&
           lhs.canDecrease == rhs.canDecrease && lhs.canIncrease == rhs.canIncrease &&
           lhs.canCreateText == rhs.canCreateText;
}

inline bool operator!=(const SnowCanvasSerialNumberToolbarState& lhs,
                       const SnowCanvasSerialNumberToolbarState& rhs) {
    return !(lhs == rhs);
}

struct SnowCanvasHistoryState {
    bool canUndo = false;
    bool canRedo = false;
};

struct SnowCanvasSnapConfig {
    bool enabled = false;
    bool enablePointSnaps = true;
    bool enableGapSnaps = true;
    bool showGuides = true;
    bool showGapSize = false;
    double distance = 8.0;
    QColor lineColor = QColor(255, 107, 107, 255);
    double lineWidth = 1.0;
    double markerSize = 8.0;
    double gapDashLength = 4.0;
    double gapDashGap = 4.0;
};

struct SnowCanvasSnapGuideTargets {
    QVector<qreal> verticalXs;
    QVector<qreal> horizontalYs;
};

struct SnowCanvasGridConfig {
    bool enabled = false;
    double size = 20.0;
};

struct SnowCanvasAutoFilterRegion {
    quint64 id = 0;
    QRectF bounds;
    QString category;
};
struct SnowCanvasAutoFilterRecord {
    QRectF sourceBounds;
    QList<SnowCanvasAutoFilterRegion> regions;
};
