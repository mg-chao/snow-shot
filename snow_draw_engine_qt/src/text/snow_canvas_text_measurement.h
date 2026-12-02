#pragma once

#include "snow_draw_engine.h"
#include "snow_canvas_text_layout.h"

#include <QFont>
#include <QByteArray>
#include <QCache>

#include <cstdint>
#include <vector>

namespace snow_canvas_text_measurement {

// Natural metrics depend on typography, not on the arrow's current wrap width.
// Costs include the key's text/font bytes so very large labels cannot grow the
// cache without bound. Wrapped layouts remain measured at the exact live width.
class NaturalTextLayoutCache {
  public:
    explicit NaturalTextLayoutCache(int maximumBytes = 1024 * 1024);
    snow_canvas_text_layout::TextMeasuredLayout measure(const QString& text, const QFont& baseFont,
                                                        const SnowSceneDisplayItem& item);
    void clear();
    qsizetype retainedBytes() const;
    std::uint64_t measurementCount() const;

  private:
    QCache<QByteArray, snow_canvas_text_layout::TextMeasuredLayout> m_layouts;
    std::uint64_t m_measurementCount = 0;
};

class BubbleTextLayoutCache {
  public:
    explicit BubbleTextLayoutCache(int maximumBytes = 1024 * 1024);
    snow_canvas_text_layout::GraphemeMetrics graphemes(const QString& text, const QFont& baseFont,
                                                       const SnowSceneDisplayItem& item);
    snow_canvas_text_layout::TextMeasuredLayout wrapped(const QString& text, const QFont& baseFont,
                                                        const SnowSceneDisplayItem& item,
                                                        double width);
    void clear();
    qsizetype retainedBytes() const;
    std::uint64_t measurementCount() const;

  private:
    QCache<QByteArray, snow_canvas_text_layout::GraphemeMetrics> m_graphemes;
    QCache<QByteArray, snow_canvas_text_layout::TextMeasuredLayout> m_wrapped;
    std::uint64_t m_measurementCount = 0;
};

struct TextLayoutOverrideMeasurement {
    bool success = true;
    std::vector<SnowTextLayoutOverride> layouts;
};

struct SelectedTextLayoutMeasurementRequest {
    SnowRuntime runtime = nullptr;
    SnowViewport viewport = nullptr;
    SnowTextStyle style{};
    QFont baseFont;
    std::uint32_t properties = SNOW_TEXT_STYLE_ALL_PROPERTIES;
    std::optional<QRectF> textEditingBounds;
};

struct ResizeLayoutMeasurementRequest {
    SnowTextElementInfo info{};
    QFont baseFont;
    std::optional<QRectF> textEditingBounds;
    std::optional<QString> completeText;
};

TextLayoutOverrideMeasurement measureAutoResizeLayoutOverrides(
    const SnowTextElementInfo* infos, std::uint32_t infoCount, const SnowTextStyle& style,
    const QFont& baseFont, std::uint32_t properties = SNOW_TEXT_STYLE_ALL_PROPERTIES,
    const std::optional<QRectF>& textEditingBounds = std::nullopt, SnowRuntime runtime = nullptr);
TextLayoutOverrideMeasurement
measureSelectedAutoResizeLayoutOverrides(const SelectedTextLayoutMeasurementRequest& request);
SnowTextLayoutSize measureEmptyDraftLayout(const SnowTextStyle& style, const QFont& baseFont);
SnowTextLayoutSize measureSerialLabelLayout(const SnowSerialLabelLayoutRequest& request,
                                            const QFont& baseFont);
SnowTextLayoutSize measureSerialNumberBoundTextLayout(const SnowTextStyle& textStyle,
                                                      const QFont& baseFont);
SnowTextLayoutSize measureResizeLayout(const ResizeLayoutMeasurementRequest& request);
double steppedFontSize(double current, bool increase);

} // namespace snow_canvas_text_measurement
