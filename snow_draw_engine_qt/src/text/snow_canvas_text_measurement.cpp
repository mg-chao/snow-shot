#include "snow_draw_engine_qt/snow_canvas_style_edit.h"
#include "snow_canvas_text_measurement.h"

#include "snow_canvas_text.h"
#include "snow_canvas_fill_render.h"
#include "snow_canvas_element_id.h"
#include "snow_canvas_text_edit_geometry.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_utf8.h"

#include <QSizeF>
#include <QString>
#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cstdint>

namespace snow_canvas_text_measurement {
namespace {

SnowCanvasSceneItem previewItemForStyle(const SnowTextElementInfo& info,
                                        const SnowTextStyle& style) {
    SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(info);
    snow_canvas_text::applyTextStyleToSceneItem(item, style);
    return item;
}

} // namespace

NaturalTextLayoutCache::NaturalTextLayoutCache(int maximumBytes) : m_layouts(maximumBytes) {}

snow_canvas_text_layout::TextMeasuredLayout
NaturalTextLayoutCache::measure(const QString& text, const QFont& baseFont,
                                const SnowSceneDisplayItem& item) {
    const auto resolution = snow_canvas_text_layout::resolveFont(baseFont, item, 1.0);
    QByteArray key;
    QDataStream stream(&key, QIODevice::WriteOnly);
    stream << text << resolution.font << resolution.scale
           << static_cast<quint32>(item.text_horizontal_align);
    if (const auto* cached = m_layouts.object(key)) {
        return *cached;
    }
    const auto measured = snow_canvas_text_layout::measureNaturalTextLayout(text, baseFont, item);
    ++m_measurementCount;
    const qsizetype cost = key.size() + static_cast<qsizetype>(sizeof(measured));
    if (cost <= m_layouts.maxCost()) {
        m_layouts.insert(key, new snow_canvas_text_layout::TextMeasuredLayout(measured), cost);
    }
    return measured;
}

void NaturalTextLayoutCache::clear() {
    m_layouts.clear();
}

qsizetype NaturalTextLayoutCache::retainedBytes() const {
    return m_layouts.totalCost();
}

std::uint64_t NaturalTextLayoutCache::measurementCount() const {
    return m_measurementCount;
}

BubbleTextLayoutCache::BubbleTextLayoutCache(int maximumBytes)
    : m_graphemes(maximumBytes / 2), m_wrapped(maximumBytes / 2) {}

namespace {
QByteArray bubbleLayoutKey(const QString& text, const QFont& baseFont,
                           const SnowSceneDisplayItem& item, std::optional<double> width) {
    const auto resolution = snow_canvas_text_layout::resolveFont(baseFont, item, 1.0);
    QByteArray key;
    QDataStream stream(&key, QIODevice::WriteOnly);
    stream << text << resolution.font << resolution.scale;
    if (width.has_value()) {
        stream << *width << static_cast<quint32>(item.text_horizontal_align);
    }
    return key;
}

snow_canvas_text_layout::GraphemeMetrics
withBubbleDecorationReserve(snow_canvas_text_layout::GraphemeMetrics metrics,
                            const SnowSceneDisplayItem& item) {
    if (item.stroke.a != 0) {
        metrics.inkReserve += qMax(0.0, item.stroke_width) / 2.0;
    }
    if (snow_canvas_fill_render::hasVisibleFill(item.fill, item.fill_style)) {
        const auto outset = snow_scene_text_fill_outset(&item);
        metrics.inkReserve = qMax(metrics.inkReserve, qMax(outset.x, outset.y));
    }
    return metrics;
}
} // namespace

snow_canvas_text_layout::GraphemeMetrics
BubbleTextLayoutCache::graphemes(const QString& text, const QFont& baseFont,
                                 const SnowSceneDisplayItem& item) {
    const QByteArray key = bubbleLayoutKey(text, baseFont, item, std::nullopt);
    if (const auto* cached = m_graphemes.object(key)) {
        return withBubbleDecorationReserve(*cached, item);
    }
    const auto measured = snow_canvas_text_layout::measureGraphemeMetrics(text, baseFont, item);
    ++m_measurementCount;
    const qsizetype cost = key.size() + static_cast<qsizetype>(sizeof(measured));
    if (cost <= m_graphemes.maxCost()) {
        m_graphemes.insert(key, new snow_canvas_text_layout::GraphemeMetrics(measured),
                           static_cast<int>(cost));
    }
    return withBubbleDecorationReserve(measured, item);
}

snow_canvas_text_layout::TextMeasuredLayout
BubbleTextLayoutCache::wrapped(const QString& text, const QFont& baseFont,
                               const SnowSceneDisplayItem& item, double width) {
    const QByteArray key = bubbleLayoutKey(text, baseFont, item, width);
    if (const auto* cached = m_wrapped.object(key)) {
        return *cached;
    }
    const auto measured =
        snow_canvas_text_layout::measureWrappedTextLayout(text, baseFont, item, width);
    ++m_measurementCount;
    const qsizetype cost = key.size() + static_cast<qsizetype>(sizeof(measured));
    if (cost <= m_wrapped.maxCost()) {
        m_wrapped.insert(key, new snow_canvas_text_layout::TextMeasuredLayout(measured),
                         static_cast<int>(cost));
    }
    return measured;
}

void BubbleTextLayoutCache::clear() {
    m_graphemes.clear();
    m_wrapped.clear();
}

qsizetype BubbleTextLayoutCache::retainedBytes() const {
    return m_graphemes.totalCost() + m_wrapped.totalCost();
}

std::uint64_t BubbleTextLayoutCache::measurementCount() const {
    return m_measurementCount;
}

TextLayoutOverrideMeasurement
measureSelectedAutoResizeLayoutOverrides(const SelectedTextLayoutMeasurementRequest& request) {
    TextLayoutOverrideMeasurement result;
    constexpr std::uint32_t fontProperties =
        SNOW_TEXT_STYLE_MIXED_FONT_SIZE | SNOW_TEXT_STYLE_MIXED_FONT_FAMILY |
        SNOW_TEXT_STYLE_MIXED_BOLD | SNOW_TEXT_STYLE_MIXED_ITALIC;
    const std::uint32_t layoutProperties =
        fontProperties |
        (request.textEditingBounds.has_value() ? SNOW_TEXT_STYLE_MIXED_HORIZONTAL_ALIGN : 0);
    if ((request.properties & layoutProperties) == 0) {
        return result;
    }
    if (request.runtime == nullptr || request.viewport == nullptr) {
        result.success = false;
        return result;
    }

    std::uint32_t count = 0;
    if (snow_viewport_get_selected_text_elements(request.runtime, request.viewport, nullptr, 0,
                                                 &count) != SNOW_OK) {
        result.success = false;
        return result;
    }
    if (count == 0) {
        return result;
    }

    std::vector<SnowTextElementInfo> infos(count);
    std::uint32_t writtenCount = 0;
    if (snow_viewport_get_selected_text_elements(request.runtime, request.viewport, infos.data(),
                                                 count, &writtenCount) != SNOW_OK) {
        result.success = false;
        return result;
    }

    return measureAutoResizeLayoutOverrides(infos.data(), qMin(count, writtenCount), request.style,
                                            request.baseFont, request.properties,
                                            request.textEditingBounds, request.runtime);
}

TextLayoutOverrideMeasurement measureAutoResizeLayoutOverrides(
    const SnowTextElementInfo* infos, std::uint32_t infoCount, const SnowTextStyle& style,
    const QFont& baseFont, std::uint32_t properties, const std::optional<QRectF>& textEditingBounds,
    SnowRuntime runtime) {
    TextLayoutOverrideMeasurement result;
    if (infos == nullptr && infoCount != 0) {
        result.success = false;
        return result;
    }

    const double requestedFontSize = snow_canvas_text::resolvedTextFontSize(style.font_size);
    const bool changesFontFamily = (properties & SNOW_TEXT_STYLE_MIXED_FONT_FAMILY) != 0;
    const QString requestedFontFamily =
        changesFontFamily
            ? snow_canvas_utf8::stringFromField(style.font_family_utf8, style.font_family_utf8_len,
                                                SNOW_FONT_FAMILY_UTF8_CAPACITY)
                  .trimmed()
            : QString();
    result.layouts.reserve(infoCount);
    for (std::uint32_t index = 0; index < infoCount; ++index) {
        const SnowTextElementInfo& info = infos[index];

        SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(info);
        bool typographyChanged = false;
        if ((properties & SNOW_TEXT_STYLE_MIXED_HORIZONTAL_ALIGN) != 0) {
            item.text_horizontal_align = style.horizontal_align;
        }
        if ((properties & SNOW_TEXT_STYLE_MIXED_VERTICAL_ALIGN) != 0) {
            item.text_vertical_align = style.vertical_align;
        }
        if ((properties & SNOW_TEXT_STYLE_MIXED_FONT_SIZE) != 0) {
            typographyChanged = item.font_size != requestedFontSize;
            item.font_size = requestedFontSize;
        }
        if (changesFontFamily &&
            (info.font_family_truncated != 0 ||
             requestedFontFamily != snow_canvas_text::fontFamilyFromSceneItem(item))) {
            typographyChanged = true;
            item.setFontFamilyUtf8(requestedFontFamily.toUtf8());
        }
        if ((properties & SNOW_TEXT_STYLE_MIXED_BOLD) != 0) {
            typographyChanged |= item.text_bold != style.bold;
            item.text_bold = style.bold;
        }
        if ((properties & SNOW_TEXT_STYLE_MIXED_ITALIC) != 0) {
            typographyChanged |= item.text_italic != style.italic;
            item.text_italic = style.italic;
        }
        if (snow_canvas_element_id::hasElementId(info.bubble_id)) {
            // Bubble metrics run after the style mutation, using the owner's final
            // width and grapheme minimum rather than standalone auto-size policy.
            continue;
        }
        const auto maximumWidth =
            !snow_canvas_element_id::hasElementId(info.arrow_id)
                ? snow_canvas_text_edit_geometry::automaticTextWidthLimit(
                      item, snow_canvas_text_edit_geometry::topAnchorForItem(item),
                      textEditingBounds)
                : std::nullopt;
        // Alignment changes only affect layout when the automatic wrap policy
        // supplies a width cap. Typography changes still measure every sizing mode.
        const bool alignmentReflow = info.auto_resize != 0 && maximumWidth.has_value() &&
                                     item.text_horizontal_align != info.horizontal_align;
        if (!typographyChanged && !alignmentReflow) {
            continue;
        }
        const auto text = snow_canvas_text::completeTextFromElementInfo(info, runtime);
        if (!text.has_value()) {
            result.success = false;
            return result;
        }
        const snow_canvas_text_layout::TextMeasuredLayout measured =
            info.auto_resize != 0
                ? snow_canvas_text_layout::measureAutomaticTextLayout(*text, baseFont, item,
                                                                      maximumWidth)
                : snow_canvas_text_layout::measureWrappedTextLayout(*text, baseFont, item,
                                                                    item.width);
        result.layouts.push_back(SnowTextLayoutOverride{
            info.id,
            SnowTextLayoutSize{
                info.auto_resize != 0 ? measured.layout.width() : qMax(1.0, info.width),
                measured.layout.height(),
                measured.content.width(),
                measured.content.height(),
            },
        });
    }
    return result;
}

SnowTextLayoutSize measureEmptyDraftLayout(const SnowTextStyle& style, const QFont& baseFont) {
    SnowTextElementInfo info{};
    info.font_size = snow_canvas_text::resolvedTextFontSize(style.font_size);
    info.auto_resize = 1;
    SnowCanvasSceneItem item = previewItemForStyle(info, style);
    const snow_canvas_text_layout::TextMeasuredLayout measured =
        snow_canvas_text_layout::measureNaturalTextLayout(QString(), baseFont, item);
    return SnowTextLayoutSize{
        measured.layout.width(),
        measured.layout.height(),
        measured.content.width(),
        measured.content.height(),
    };
}

SnowTextLayoutSize measureSerialLabelLayout(const SnowSerialLabelLayoutRequest& request,
                                            const QFont& baseFont) {
    SnowTextStyle style{};
    style.font_size = request.font_size;
    const QString fontFamily = snow_canvas_utf8::stringFromField(
        request.font_family_utf8, request.font_family_utf8_len, SNOW_FONT_FAMILY_UTF8_CAPACITY);
    snow_canvas_utf8::copyStringToField(fontFamily.trimmed(), style.font_family_utf8,
                                        style.font_family_utf8_len, style.font_family_truncated,
                                        SNOW_FONT_FAMILY_UTF8_CAPACITY);
    return measureEmptyDraftLayout(style, baseFont);
}

SnowTextLayoutSize measureSerialNumberBoundTextLayout(const SnowTextStyle& textStyle,
                                                      const QFont& baseFont) {
    return measureEmptyDraftLayout(textStyle, baseFont);
}

SnowTextLayoutSize measureResizeLayout(const ResizeLayoutMeasurementRequest& request) {
    SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(request.info);
    const QString text = request.completeText.has_value()
                             ? *request.completeText
                             : snow_canvas_text::textFromElementInfo(request.info);
    if (request.info.measure_natural_width != 0) {
        auto maximumWidth = !snow_canvas_element_id::hasElementId(request.info.arrow_id)
                                ? snow_canvas_text_edit_geometry::automaticTextWidthLimit(
                                      item, snow_canvas_text_edit_geometry::topAnchorForItem(item),
                                      request.textEditingBounds)
                                : std::nullopt;
        if (maximumWidth.has_value()) {
            // A corner resize scales the existing wrap rectangle. Keep its
            // line wrapping while fitting the proposed rectangle to the bounds.
            maximumWidth = qMin(*maximumWidth, qMax(1.0, request.info.width));
        }
        const snow_canvas_text_layout::TextMeasuredLayout measured =
            snow_canvas_text_layout::measureAutomaticTextLayout(text, request.baseFont, item,
                                                                maximumWidth);
        return SnowTextLayoutSize{
            qMax(1.0, measured.layout.width()),
            qMax(1.0, measured.layout.height()),
            qMax(1.0, measured.content.width()),
            qMax(1.0, measured.content.height()),
        };
    }

    const double measuredWidth =
        qMax(request.info.width,
             snow_canvas_text_layout::measureMinimumWrappedWidth(request.baseFont, item));
    const snow_canvas_text_layout::TextMeasuredLayout measured =
        snow_canvas_text_layout::measureWrappedTextLayout(text, request.baseFont, item,
                                                          measuredWidth);
    return SnowTextLayoutSize{
        qMax(1.0, measuredWidth),
        qMax(1.0, measured.layout.height()),
        qMax(1.0, measured.content.width()),
        qMax(1.0, measured.content.height()),
    };
}

double steppedFontSize(double current, bool increase) {
    const double resolvedCurrent = snow_canvas_text::resolvedTextFontSize(current);
    return std::clamp(resolvedCurrent + (increase ? 1.0 : -1.0),
                      snow_canvas_style_limits::minimumFontSize,
                      snow_canvas_style_limits::maximumTextFontSize);
}

} // namespace snow_canvas_text_measurement
