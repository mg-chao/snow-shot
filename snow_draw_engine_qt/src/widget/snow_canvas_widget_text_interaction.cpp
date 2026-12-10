#include "snow_canvas_widget_text_interaction.h"

#include "snow_canvas_cursor_controller.h"
#include "snow_canvas_element_id.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_text_render.h"
#include "snow_canvas_text_edit_target.h"
#include "snow_canvas_text_editor_connector.h"
#include "snow_canvas_text_measurement.h"
#include "snow_canvas_widget_repaint.h"

#include <QByteArray>
#include <QFont>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPoint>
#include <QRect>
#include <QRegion>
#include <QStyleHints>
#include <QWidget>

#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace {

int caretBlinkPhaseDuration(int flashTimeMs) {
    // Qt reports the complete visible-plus-hidden flash cycle.
    return qMax(1, flashTimeMs / 2);
}

void updateInputMethod() {
    if (QInputMethod* inputMethod = QGuiApplication::inputMethod()) {
        inputMethod->update(Qt::ImEnabled | Qt::ImHints | Qt::ImCursorRectangle |
                            Qt::ImCursorPosition | Qt::ImAnchorPosition | Qt::ImSurroundingText |
                            Qt::ImCurrentSelection);
    }
}

void resetInputMethod() {
    if (QInputMethod* inputMethod = QGuiApplication::inputMethod()) {
        inputMethod->reset();
    }
}

void commitInputMethod() {
    if (QInputMethod* inputMethod = QGuiApplication::inputMethod()) {
        inputMethod->commit();
    }
}

QRegion committedTextRegion(const QRegion& editorRegion, const SnowCanvasDisplayCache& displayCache,
                            const QRect& widgetRect) {
    return editorRegion +
           snow_canvas_display::dirtyRectsToRegion(displayCache.sceneDirtyRects(),
                                                   displayCache.sceneDirtyRectCount(), widgetRect) +
           snow_canvas_display::dirtyRectsToRegion(
               displayCache.overlayDirtyRects(), displayCache.overlayDirtyRectCount(), widgetRect);
}

} // namespace

SnowCanvasWidgetTextInteraction::SnowCanvasWidgetTextInteraction(
    QWidget& widget, SnowCanvasCursorController& cursorController)
    : m_widget(widget), m_cursorController(cursorController) {
    m_caretBlinkTimer.setTimerType(Qt::CoarseTimer);
    QObject::connect(&m_caretBlinkTimer, &QTimer::timeout, &m_caretBlinkTimer,
                     [this]() { handleCaretBlinkTimeout(); });
    QObject::connect(qGuiApp, &QGuiApplication::fontDatabaseChanged, &m_caretBlinkTimer,
                     [this]() { invalidateArrowTextMetrics(); });

    if (QStyleHints* styleHints = QGuiApplication::styleHints()) {
        setCaretFlashTime(styleHints->cursorFlashTime());
        QObject::connect(styleHints, &QStyleHints::cursorFlashTimeChanged, &m_caretBlinkTimer,
                         [this](int flashTimeMs) { setCaretFlashTime(flashTimeMs); });
    }
}

SnowCanvasTextEditorSession& SnowCanvasWidgetTextInteraction::session() {
    return m_session;
}

const SnowCanvasTextEditorSession& SnowCanvasWidgetTextInteraction::session() const {
    return m_session;
}

snow_canvas_commands::MutationResult SnowCanvasWidgetTextInteraction::setTextEditingBounds(
    const std::optional<QRectF>& bounds, SnowRuntime runtime, SnowViewport viewport,
    const SnowCanvasDisplayCache& displayCache, const QFont& baseFont) {
    snow_canvas_commands::MutationResult result;
    result.success = true;
    if (m_session.textEditingBounds() == bounds) {
        return result;
    }
    QRegion updateRegion = editingRegion(displayCache, baseFont);
    if (!m_session.setTextEditingBounds(bounds, baseFont)) {
        return result;
    }

    updateRegion += editingRegion(displayCache, baseFont);
    result = publishActiveDraftPresentation(runtime, viewport);
    updateRegion += resetCaretBlink(displayCache, baseFont);
    snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
    updateInputMethod();
    return result;
}

void SnowCanvasWidgetTextInteraction::invalidateArrowTextMetrics() {
    m_arrowNaturalLayouts.clear();
    snow_canvas_text_render::resetLayoutCacheForCurrentThread();
    m_arrowMetricsInvalid = true;
    m_bubbleLayouts.clear();
    m_bubbleMetricsInvalid = true;
}

void SnowCanvasWidgetTextInteraction::resetDocumentRetainedState() {
    const bool hadDistanceValue = m_session.isDistanceValue();
    m_session.releaseRetainedState();
    if (hadDistanceValue) {
        setInputMethodEnabled(false);
        stopCaretBlink();
        m_selectionDragging = false;
        resetInputMethod();
    }
    invalidateArrowTextMetrics();
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::refreshActiveDraftMetrics(SnowRuntime runtime,
                                                           SnowViewport viewport) {
    if (!m_session.isActive()) {
        snow_canvas_commands::MutationResult result;
        result.success = true;
        return result;
    }
    m_session.invalidateFontMetrics(m_widget.font());
    updateInputMethod();
    return publishActiveDraftPresentation(runtime, viewport);
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::measureArrowText(SnowRuntime runtime, SnowViewport viewport) {
    snow_canvas_commands::MutationResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }
    if (m_arrowMetricsInvalid || m_arrowLayoutFont != m_widget.font()) {
        if (snow_viewport_invalidate_arrow_text_layouts(runtime, viewport) != SNOW_OK) {
            return result;
        }
        m_arrowLayoutFont = m_widget.font();
        m_arrowMetricsInvalid = false;
    }
    std::uint32_t count = 0;
    if (snow_viewport_get_arrow_text_layout_requests(runtime, viewport, nullptr, 0, &count) !=
        SNOW_OK) {
        return result;
    }
    result.success = true;
    if (count == 0) {
        return result;
    }
    std::vector<SnowArrowTextLayoutRequest> requests(count);
    if (snow_viewport_get_arrow_text_layout_requests(runtime, viewport, requests.data(), count,
                                                     &count) != SNOW_OK) {
        result.success = false;
        return result;
    }
    std::vector<SnowArrowTextLayoutMetrics> layouts;
    layouts.reserve(requests.size());
    for (const auto& request : requests) {
        SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(request.info);
        snow_canvas_text::applyTextStyleToSceneItem(item, request.style);
        QString text = snow_canvas_text::textFromElementInfo(request.info);
        if (request.info.text_truncated != 0) {
            std::uint32_t length = 0;
            if (snow_runtime_get_text_utf8(runtime, request.info.id, nullptr, 0, &length) !=
                SNOW_OK) {
                result.success = false;
                return result;
            }
            QByteArray utf8(static_cast<qsizetype>(length), Qt::Uninitialized);
            if (snow_runtime_get_text_utf8(runtime, request.info.id,
                                           reinterpret_cast<std::uint8_t*>(utf8.data()), length,
                                           &length) != SNOW_OK) {
                result.success = false;
                return result;
            }
            text = QString::fromUtf8(utf8);
        }
        const snow_canvas_text_layout::TextMeasuredLayout natural =
            m_arrowNaturalLayouts.measure(text, m_widget.font(), item);
        const double width = qMin(natural.layout.width(), request.max_width);
        const snow_canvas_text_layout::TextMeasuredLayout wrapped =
            width == natural.layout.width() ? natural
                                            : snow_canvas_text_layout::measureWrappedTextLayout(
                                                  text, m_widget.font(), item, width);
        layouts.push_back(SnowArrowTextLayoutMetrics{
            request.info.id,
            request.key,
            {width, wrapped.layout.height(), wrapped.content.width(), wrapped.content.height()},
            natural.layout.width(),
            request.distance_value_chars == 0
                ? 0.0
                : m_arrowNaturalLayouts
                      .measure(text.left(static_cast<qsizetype>(request.distance_value_chars)),
                               m_widget.font(), item)
                      .layout.width(),
        });
    }
    result.success =
        snow_viewport_apply_arrow_text_layout_metrics_ex(
            runtime, viewport, layouts.data(), static_cast<std::uint32_t>(layouts.size()),
            result.changedViewports.outParam()) == SNOW_OK;
    return result;
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::measureSpeechBubbleText(SnowRuntime runtime,
                                                         SnowViewport viewport) {
    snow_canvas_commands::MutationResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }
    if (m_bubbleMetricsInvalid || m_bubbleLayoutFont != m_widget.font()) {
        // Bound labels share the native font generation. measureArrowText runs first
        // and invalidates that generation for all owners.
        m_bubbleLayoutFont = m_widget.font();
        m_bubbleMetricsInvalid = false;
    }
    std::uint32_t count = 0;
    if (snow_viewport_get_speech_bubble_text_layout_requests(runtime, viewport, nullptr, 0,
                                                             &count) != SNOW_OK) {
        return result;
    }
    result.success = true;
    if (count == 0) {
        return result;
    }
    std::vector<SnowSpeechBubbleTextLayoutRequest> requests(count);
    if (snow_viewport_get_speech_bubble_text_layout_requests(runtime, viewport, requests.data(),
                                                             count, &count) != SNOW_OK) {
        result.success = false;
        return result;
    }
    std::vector<SnowSpeechBubbleTextLayoutMetrics> layouts;
    layouts.reserve(count);
    for (const auto& request : requests) {
        SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(request.info);
        snow_canvas_text::applyTextStyleToSceneItem(item, request.style);
        QString text = snow_canvas_text::textFromElementInfo(request.info);
        if (request.info.text_truncated != 0) {
            std::uint32_t length = 0;
            if (snow_runtime_get_text_utf8(runtime, request.info.id, nullptr, 0, &length) !=
                SNOW_OK) {
                result.success = false;
                return result;
            }
            QByteArray utf8(static_cast<qsizetype>(length), Qt::Uninitialized);
            if (snow_runtime_get_text_utf8(runtime, request.info.id,
                                           reinterpret_cast<std::uint8_t*>(utf8.data()), length,
                                           &length) != SNOW_OK) {
                result.success = false;
                return result;
            }
            text = QString::fromUtf8(utf8);
        }
        const auto glyphs = m_bubbleLayouts.graphemes(text, m_widget.font(), item);
        double bodyWidth = 0.0;
        double bodyHeight = 0.0;
        double contentWidth = 0.0;
        double contentHeight = 0.0;
        if (snow_speech_bubble_resolve_text_layout(&request.info, glyphs.minimumWidth,
                                                   glyphs.inkReserve, 0.0, &bodyWidth, &bodyHeight,
                                                   &contentWidth, &contentHeight) != SNOW_OK) {
            result.success = false;
            return result;
        }
        const auto wrapped = m_bubbleLayouts.wrapped(text, m_widget.font(), item, contentWidth);
        layouts.push_back(SnowSpeechBubbleTextLayoutMetrics{
            request.info.id,
            request.key,
            {contentWidth, wrapped.layout.height(), wrapped.content.width(),
             wrapped.layout.height()},
            glyphs.minimumWidth,
            glyphs.inkReserve,
        });
    }
    result.success =
        snow_viewport_apply_speech_bubble_text_layout_metrics_ex(
            runtime, viewport, layouts.data(), static_cast<std::uint32_t>(layouts.size()),
            result.changedViewports.outParam()) == SNOW_OK;
    return result;
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::measureSerialLabelLayout(SnowRuntime runtime,
                                                          SnowViewport viewport) {
    snow_canvas_commands::MutationResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }
    SnowSerialLabelLayoutRequest request{};
    std::uint8_t hasRequest = 0;
    if (snow_viewport_get_bound_label_layout_request(runtime, viewport, &request, &hasRequest) !=
        SNOW_OK) {
        return result;
    }
    result.success = true;
    if (hasRequest == 0) {
        return result;
    }
    const SnowTextLayoutSize layout =
        snow_canvas_text_measurement::measureSerialLabelLayout(request, m_widget.font());
    result.success =
        snow_viewport_apply_bound_label_layout_ex(runtime, viewport, request.text_id, layout,
                                                  result.changedViewports.outParam()) == SNOW_OK;
    return result;
}

bool SnowCanvasWidgetTextInteraction::isActive() const {
    return m_session.isActive();
}

bool SnowCanvasWidgetTextInteraction::editorContains(const SnowCanvasDisplayCache& displayCache,
                                                     const QPointF& position) const {
    return m_session.containsViewPosition(displayCache.sceneInfo(), position, m_widget.font());
}

bool SnowCanvasWidgetTextInteraction::hasSelectionInteraction() const {
    return m_session.isActive() && m_session.arrowId().generation == 0 &&
           m_session.bubbleId().generation == 0;
}

const SnowSceneDisplayItem* SnowCanvasWidgetTextInteraction::previewItem() const {
    return m_session.previewItem();
}

SnowTextStyle SnowCanvasWidgetTextInteraction::currentTextStyle() const {
    return m_session.currentTextStyle();
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::publishActiveDraftPresentation(SnowRuntime runtime,
                                                                SnowViewport viewport) const {
    snow_canvas_commands::MutationResult result;
    const SnowSceneDisplayItem* preview = m_session.previewItem();
    if (preview == nullptr || preview->kind != SNOW_SCENE_DISPLAY_ITEM_TEXT) {
        result.success = true;
        return result;
    }

    if (m_session.isDistanceValue()) {
        const QByteArray value = m_session.distanceValuePresentationText().toUtf8();
        result.success = snow_viewport_set_distance_value_draft_ex(
                             runtime, viewport, m_session.arrowId(), value.constData(),
                             static_cast<std::uint32_t>(value.size()),
                             SnowTextLayoutSize{preview->width, preview->height,
                                                preview->content_width, preview->content_height},
                             result.changedViewports.outParam()) == SNOW_OK;
        return result;
    }
    const QByteArray utf8 = m_session.presentationText().toUtf8();
    return snow_canvas_commands::setActiveTextDraftPresentation(
        runtime, viewport,
        snow_canvas_commands::ActiveTextDraftPresentationRequest{
            preview->element_id,
            m_session.activeDraftHasExistingElement(),
            preview->center_x,
            preview->center_y,
            preview->width,
            preview->height,
            preview->rotation,
            preview->content_width,
            preview->content_height,
            utf8.constData(),
            static_cast<std::uint32_t>(utf8.size()),
            snow_canvas_text::textStyleFromSceneItem(*preview),
            m_session.activeDraftAutoResize(),
            m_session.arrowId(),
            m_session.bubbleId(),
            m_session.minimumGraphemeWidth(),
            m_session.textInkReserve(),
        });
}

snow_canvas_commands::MutationResult
SnowCanvasWidgetTextInteraction::clearActiveDraftPresentation(SnowRuntime runtime,
                                                              SnowViewport viewport) const {
    return snow_canvas_commands::clearActiveTextDraftPresentation(runtime, viewport);
}

void SnowCanvasWidgetTextInteraction::renderEditorOverlay(
    QPainter& painter, const QFont& baseFont, const SnowCanvasDisplayCache& displayCache) {
    m_caretUpdateRegion = m_session.caretRegion(baseFont, displayCache.sceneInfo());
    m_session.renderEditorOverlay(painter, baseFont, displayCache.sceneInfo(), m_caretVisible);
}

SnowCanvasWidgetTextInteraction::StyleChangeResult SnowCanvasWidgetTextInteraction::applyTextStyle(
    SnowRuntime runtime, SnowViewport viewport, SnowCanvasDisplayCache& displayCache,
    const SnowTextStyle& style, std::uint32_t properties) {
    StyleChangeResult result;
    if (m_session.isDistanceValue() || (properties & ~SNOW_TEXT_STYLE_ALL_PROPERTIES) != 0) {
        return result;
    }
    if (properties == 0) {
        result.success = true;
        return result;
    }
    if (m_session.isActive()) {
        const SnowTextStyle patched =
            snow_canvas_text::patchedTextStyle(m_session.currentTextStyle(), style, properties);
        const QRegion updateRegion = applyEditorTextStyle(patched, displayCache, m_widget.font());
        snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
        snow_canvas_commands::MutationResult draftResult =
            publishActiveDraftPresentation(runtime, viewport);
        result.success = draftResult.success;
        result.changedViewports = std::move(draftResult.changedViewports);
        result.toolbarStateChanged = true;
        return result;
    }

    const snow_canvas_text_measurement::TextLayoutOverrideMeasurement layoutOverrides =
        snow_canvas_text_measurement::measureSelectedAutoResizeLayoutOverrides(
            snow_canvas_text_measurement::SelectedTextLayoutMeasurementRequest{
                runtime,
                viewport,
                style,
                m_widget.font(),
                properties,
                m_session.textEditingBounds(),
            });
    if (!layoutOverrides.success) {
        return result;
    }

    snow_canvas_commands::MutationResult mutation = snow_canvas_commands::setTextStyle(
        runtime, viewport, style, properties, layoutOverrides.layouts);
    if (!mutation.success) {
        return result;
    }

    result.success = true;
    result.changedViewports = std::move(mutation.changedViewports);
    return result;
}

QRegion SnowCanvasWidgetTextInteraction::applyEditorTextStyle(
    const SnowTextStyle& style, const SnowCanvasDisplayCache& displayCache, const QFont& baseFont) {
    QRegion region = editingRegion(displayCache, baseFont);
    region += m_session.applyTextStyle(style, baseFont, displayCache.sceneInfo());
    region += editingRegion(displayCache, baseFont);
    region += resetCaretBlink(displayCache, baseFont);
    updateInputMethod();
    return region;
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginRequestedDistanceValue(SnowRuntime runtime,
                                                             SnowViewport viewport,
                                                             SnowCanvasDisplayCache& displayCache,
                                                             QMouseEvent* event) {
    BeginResult result;
    if (event == nullptr || event->button() != Qt::LeftButton) {
        return result;
    }
    SnowTextElementInfo info{};
    SnowTextStyle style{};
    std::uint8_t found = 0;
    if (snow_viewport_take_distance_value_edit_target(runtime, viewport, &info, &style, &found) !=
            SNOW_OK ||
        found == 0)
        return result;
    if (!beginForElement(info, displayCache, event->position(), &style, false, runtime))
        return result;
    m_session.beginDistanceValue(m_widget.font());
    if (!m_session.isDistanceValue() ||
        !handleEditorMousePress(event, displayCache, m_widget.font())) {
        static_cast<void>(cancel(runtime, viewport, displayCache));
        return result;
    }
    auto published = publishActiveDraftPresentation(runtime, viewport);
    if (!published.success) {
        static_cast<void>(cancel(runtime, viewport, displayCache));
        return result;
    }
    result.started = true;
    result.firstChangedViewports = std::move(published.changedViewports);
    return result;
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginArrow(SnowRuntime runtime, SnowViewport viewport,
                                            SnowCanvasDisplayCache& displayCache,
                                            const QPointF& viewPosition, bool selected) {
    BeginResult result;
    SnowTextElementInfo info{};
    SnowTextStyle style{};
    std::uint8_t found = 0;
    const QPointF point = viewToCanvasPoint(displayCache, viewPosition);
    if (snow_viewport_get_arrow_text_target(runtime, viewport, selected ? 0 : 1, point.x(),
                                            point.y(), &info, &style, &found) != SNOW_OK ||
        found == 0) {
        return result;
    }
    result.started = beginForElement(
        info, displayCache, canvasToViewPoint(displayCache, QPointF(info.center_x, info.center_y)),
        &style, false, runtime);
    if (!result.started) {
        return result;
    }
    auto selection = snow_canvas_commands::selectElement(runtime, viewport, info.arrow_id);
    result.firstChangedViewports = std::move(selection.changedViewports);
    auto draft = publishActiveDraftPresentation(runtime, viewport);
    result.secondChangedViewports = std::move(draft.changedViewports);
    return result;
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginSpeechBubble(SnowRuntime runtime, SnowViewport viewport,
                                                   SnowCanvasDisplayCache& displayCache,
                                                   const QPointF& viewPosition, bool selected) {
    BeginResult result;
    SnowTextElementInfo info{};
    SnowTextStyle style{};
    std::uint8_t found = 0;
    const QPointF point = viewToCanvasPoint(displayCache, viewPosition);
    if (snow_viewport_get_speech_bubble_text_target(runtime, viewport, selected ? 0 : 1, point.x(),
                                                    point.y(), &info, &style, &found) != SNOW_OK ||
        found == 0) {
        return result;
    }
    return beginSpeechBubbleTarget(runtime, viewport, displayCache, info, style, true);
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginSpeechBubbleTarget(SnowRuntime runtime, SnowViewport viewport,
                                                         SnowCanvasDisplayCache& displayCache,
                                                         const SnowTextElementInfo& info,
                                                         const SnowTextStyle& style,
                                                         bool selectOwner) {
    BeginResult result;
    result.started = beginForElement(
        info, displayCache, canvasToViewPoint(displayCache, QPointF(info.center_x, info.center_y)),
        &style, false, runtime);
    if (!result.started) {
        return result;
    }
    if (selectOwner) {
        auto selection = snow_canvas_commands::selectElement(runtime, viewport, info.bubble_id);
        result.firstChangedViewports = std::move(selection.changedViewports);
    }
    auto draft = publishActiveDraftPresentation(runtime, viewport);
    result.secondChangedViewports = std::move(draft.changedViewports);
    return result;
}

SnowCanvasWidgetTextInteraction::BeginResult SnowCanvasWidgetTextInteraction::beginAt(
    SnowRuntime runtime, SnowViewport viewport, SnowCanvasDisplayCache& displayCache,
    const QPointF& viewPosition, const SnowTextStyle& newTextStyle, bool allowCreate) {
    BeginResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }

    if (allowCreate) {
        BeginResult bubble = beginSpeechBubble(runtime, viewport, displayCache, viewPosition);
        if (bubble.started) {
            return bubble;
        }
        BeginResult arrow = beginArrow(runtime, viewport, displayCache, viewPosition);
        if (arrow.started) {
            return arrow;
        }
    }
    const std::optional<SnowTextElementInfo> target =
        snow_canvas_text_edit_target::resolveTextEditTarget(
            runtime, viewport, viewToCanvasPoint(displayCache, viewPosition), m_widget.font(),
            newTextStyle, allowCreate);
    if (!target.has_value()) {
        return result;
    }

    const bool existingText = snow_canvas_element_id::hasElementId(target->id);
    result.started = beginForElement(*target, displayCache, viewPosition,
                                     existingText ? nullptr : &newTextStyle, true, runtime);
    if (!result.started || !existingText) {
        if (result.started) {
            snow_canvas_commands::MutationResult draftResult =
                publishActiveDraftPresentation(runtime, viewport);
            result.firstChangedViewports = std::move(draftResult.changedViewports);
        }
        return result;
    }

    snow_canvas_commands::MutationResult selectResult =
        snow_canvas_commands::selectElement(runtime, viewport, target->id);
    if (selectResult.success) {
        result.firstChangedViewports = std::move(selectResult.changedViewports);
    }
    snow_canvas_commands::MutationResult draftResult =
        publishActiveDraftPresentation(runtime, viewport);
    if (draftResult.success) {
        result.secondChangedViewports = std::move(draftResult.changedViewports);
    }
    return result;
}

SnowCanvasWidgetTextInteraction::BeginResult SnowCanvasWidgetTextInteraction::beginSelectedAt(
    SnowRuntime runtime, SnowViewport viewport, SnowCanvasDisplayCache& displayCache,
    const QPointF& viewPosition, bool requireSerialBoundText) {
    BeginResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }

    const std::optional<SnowTextElementInfo> target =
        snow_canvas_text_edit_target::resolveSelectedTextEditTarget(
            runtime, viewport, viewToCanvasPoint(displayCache, viewPosition),
            requireSerialBoundText);
    if (!target.has_value()) {
        return result;
    }

    result.started = beginForElement(*target, displayCache, viewPosition, nullptr, true, runtime);
    if (result.started) {
        snow_canvas_commands::MutationResult draftResult =
            publishActiveDraftPresentation(runtime, viewport);
        result.firstChangedViewports = std::move(draftResult.changedViewports);
    }
    return result;
}

bool SnowCanvasWidgetTextInteraction::beginForElement(const SnowTextElementInfo& info,
                                                      const SnowCanvasDisplayCache& displayCache,
                                                      const QPointF& fallbackViewPosition,
                                                      const SnowTextStyle* newTextStyle,
                                                      bool placeCursorFromViewPosition,
                                                      SnowRuntime runtime) {
    const SnowSceneDisplayItem* existingSceneItem = nullptr;
    if (snow_canvas_element_id::hasElementId(info.id)) {
        existingSceneItem = findTextSceneItem(displayCache, info.id);
    }

    QString completeText;
    if (info.text_truncated != 0 && snow_canvas_element_id::hasElementId(info.id)) {
        if (runtime != nullptr) {
            std::uint32_t length = 0;
            if (snow_runtime_get_text_utf8(runtime, info.id, nullptr, 0, &length) != SNOW_OK) {
                return false;
            }
            QByteArray utf8(static_cast<qsizetype>(length), Qt::Uninitialized);
            if (snow_runtime_get_text_utf8(runtime, info.id,
                                           reinterpret_cast<std::uint8_t*>(utf8.data()), length,
                                           &length) != SNOW_OK) {
                return false;
            }
            completeText = QString::fromUtf8(utf8);
        } else if (existingSceneItem != nullptr) {
            completeText = snow_canvas_text::textFromSceneItem(*existingSceneItem);
        } else {
            return false;
        }
    }
    if (!m_session.begin(info, existingSceneItem, m_widget.font(), newTextStyle,
                         info.text_truncated != 0 ? &completeText : nullptr)) {
        return false;
    }
    const bool attached =
        attachEditor(displayCache, fallbackViewPosition, placeCursorFromViewPosition);
    if (!attached) {
        m_session.cancel();
        setInputMethodEnabled(false);
    }
    return attached;
}

SnowCanvasWidgetTextInteraction::BeginResult SnowCanvasWidgetTextInteraction::beginCreatedText(
    SnowRuntime runtime, SnowViewport viewport,
    const snow_canvas_commands::CreateSerialNumberTextResult& result,
    const SnowCanvasDisplayCache& displayCache) {
    BeginResult beginResult;
    if (!result.success) {
        return beginResult;
    }

    if (!result.hasTextId) {
        beginResult.started = true;
        return beginResult;
    }

    if (runtime == nullptr) {
        return beginResult;
    }

    SnowTextElementInfo textInfo{};
    if (snow_runtime_get_text_element(runtime, result.textId, &textInfo) == SNOW_OK) {
        const bool started = beginForElement(
            textInfo, displayCache,
            canvasToViewPoint(displayCache, QPointF(textInfo.center_x, textInfo.center_y)), nullptr,
            false);
        if (started) {
            snow_canvas_commands::MutationResult draftResult =
                publishActiveDraftPresentation(runtime, viewport);
            beginResult.started = true;
            if (draftResult.success) {
                beginResult.firstChangedViewports = std::move(draftResult.changedViewports);
            }
            return beginResult;
        }
    }
    return beginResult;
}

snow_canvas_commands::CreateSerialNumberTextResult
SnowCanvasWidgetTextInteraction::createSerialNumberText(SnowRuntime runtime, SnowViewport viewport,
                                                        const SnowTextStyle& textStyle) {
    const SnowTextLayoutSize layout =
        snow_canvas_text_measurement::measureSerialNumberBoundTextLayout(textStyle,
                                                                         m_widget.font());
    return snow_canvas_commands::createSerialNumberText(runtime, viewport, layout);
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginRequestedTextEdit(SnowRuntime runtime, SnowViewport viewport,
                                                        SnowCanvasDisplayCache& displayCache) {
    SnowTextElementInfo info{};
    SnowTextStyle style{};
    std::uint8_t found = 0;
    if (snow_viewport_take_speech_bubble_text_edit_target(runtime, viewport, &info, &style,
                                                          &found) != SNOW_OK) {
        return {};
    }
    if (found != 0) {
        return beginSpeechBubbleTarget(runtime, viewport, displayCache, info, style, false);
    }
    snow_canvas_commands::CreateSerialNumberTextResult request;
    std::uint8_t hasTextId = 0;
    if (snow_viewport_take_text_edit_request(runtime, viewport, &request.textId, &hasTextId) !=
            SNOW_OK ||
        hasTextId == 0) {
        return {};
    }
    request.success = true;
    request.hasTextId = true;
    return beginCreatedText(runtime, viewport, request, displayCache);
}

SnowCanvasWidgetTextInteraction::BeginResult
SnowCanvasWidgetTextInteraction::beginRequestedNewTextDraft(SnowRuntime runtime,
                                                            SnowViewport viewport,
                                                            SnowCanvasDisplayCache& displayCache,
                                                            const QPointF& viewPosition,
                                                            const SnowTextStyle& newTextStyle) {
    BeginResult result;
    if (runtime == nullptr || viewport == nullptr) {
        return result;
    }
    std::uint8_t requested = 0;
    if (snow_viewport_take_new_text_draft_request(runtime, viewport, &requested) != SNOW_OK ||
        requested == 0) {
        return result;
    }
    const SnowTextElementInfo target = snow_canvas_text::newTextInfoAt(
        viewToCanvasPoint(displayCache, viewPosition), m_widget.font(), newTextStyle);
    result.started =
        beginForElement(target, displayCache, viewPosition, &newTextStyle, true, runtime);
    if (result.started) {
        snow_canvas_commands::MutationResult draftResult =
            publishActiveDraftPresentation(runtime, viewport);
        result.firstChangedViewports = std::move(draftResult.changedViewports);
    }
    return result;
}

SnowCanvasWidgetTextInteraction::ActiveResizeMeasurementState
SnowCanvasWidgetTextInteraction::activeResizeMeasurementState(SnowRuntime runtime,
                                                              SnowViewport viewport) const {
    ActiveResizeMeasurementState state;
    const snow_canvas_commands::TextResizeMeasurementResult measurement =
        snow_canvas_commands::activeTextResizeMeasurement(runtime, viewport);
    if (!measurement.success) {
        return state;
    }

    state.success = true;
    state.active = measurement.active;
    return state;
}

SnowCanvasWidgetTextInteraction::ActiveResizeMeasurementResult
SnowCanvasWidgetTextInteraction::applyActiveResizeMeasurementIfNeeded(SnowRuntime runtime,
                                                                      SnowViewport viewport) {
    ActiveResizeMeasurementResult result;
    const snow_canvas_commands::TextResizeMeasurementResult measurement =
        snow_canvas_commands::activeTextResizeMeasurement(runtime, viewport);
    if (!measurement.success) {
        return result;
    }
    if (!measurement.active) {
        result.success = true;
        return result;
    }

    // An active draft can differ from the committed element, or have no ID yet.
    // Its editor owns the complete text, including input-method preedit.
    const auto completeText =
        m_session.isActive()
            ? std::optional<QString>(m_session.presentationText())
            : snow_canvas_text::completeTextFromElementInfo(measurement.info, runtime);
    if (!completeText.has_value()) {
        return result;
    }
    const SnowTextLayoutSize layout = snow_canvas_text_measurement::measureResizeLayout(
        snow_canvas_text_measurement::ResizeLayoutMeasurementRequest{
            measurement.info,
            m_widget.font(),
            m_session.textEditingBounds(),
            completeText,
        });
    snow_canvas_commands::MutationResult mutation =
        snow_canvas_commands::applyActiveTextResizeMeasurement(runtime, viewport, layout);
    if (!mutation.success) {
        return result;
    }

    result.success = true;
    result.active = true;
    result.changedViewports = std::move(mutation.changedViewports);
    return result;
}

SnowCanvasWidgetTextInteraction::CommitResult
SnowCanvasWidgetTextInteraction::commit(SnowRuntime runtime, SnowViewport viewport,
                                        bool hasViewport, SnowCanvasDisplayCache& displayCache,
                                        bool refocusWidget, bool deleteElement) {
    CommitResult commitResult;
    if (!m_session.isActive()) {
        return commitResult;
    }

    if (!deleteElement) {
        commitInputMethod();
    }
    QRegion updateRegion = editingRegion(displayCache, m_widget.font());
    SnowCanvasTextEditorSession::FinishedEdit edit = m_session.finish(m_widget.font());
    if (deleteElement) {
        edit.text.clear();
    }
    setInputMethodEnabled(false);
    stopCaretBlink();
    m_selectionDragging = false;
    commitResult.sessionEnded = true;
    commitResult.success = hasViewport;
    commitResult.finishedExistingEdit.elementId =
        snow_canvas_element_id::hasElementId(edit.bubbleId)  ? edit.bubbleId
        : snow_canvas_element_id::hasElementId(edit.arrowId) ? edit.arrowId
                                                             : edit.elementId;
    std::uint8_t selected = 0;
    // An element ID also exists for labels inserted during a creation gesture.
    // Restore only a live selection, preserving the creation policy for every label type.
    commitResult.finishedExistingEdit.hasElement =
        snow_canvas_element_id::hasElementId(commitResult.finishedExistingEdit.elementId) &&
        snow_viewport_is_element_selected(
            runtime, viewport, commitResult.finishedExistingEdit.elementId, &selected) == SNOW_OK &&
        selected != 0;

    if (edit.distanceValue) {
        if (hasViewport && edit.distanceValueChanged && edit.parsedDistanceValue.has_value()) {
            commitResult.success = snow_viewport_commit_distance_value_ex(
                                       runtime, viewport, edit.arrowId, *edit.parsedDistanceValue,
                                       commitResult.changedViewports.outParam()) == SNOW_OK;
        }
        auto cleared = clearActiveDraftPresentation(runtime, viewport);
        commitResult.success = commitResult.success && cleared.success;
        if (commitResult.changedViewports.get() == nullptr)
            commitResult.changedViewports = std::move(cleared.changedViewports);
        updateRegion = committedTextRegion(updateRegion, displayCache, m_widget.rect());
    } else if (edit.shouldCommit(hasViewport)) {
        const QByteArray utf8 = edit.text.toUtf8();
        snow_canvas_commands::MutationResult result = snow_canvas_commands::commitText(
            runtime, viewport,
            snow_canvas_commands::CommitTextRequest{
                edit.elementId,
                edit.hasExistingElement,
                edit.canvasCenter.x(),
                edit.canvasCenter.y(),
                utf8.constData(),
                static_cast<std::uint32_t>(utf8.size()),
                edit.measuredLayout,
                edit.style,
                edit.autoResize,
                false, // Explicit style edits already updated creation preferences.
                edit.arrowId,
                edit.bubbleId,
                edit.minimumGraphemeWidth,
                edit.textInkReserve,
            });
        commitResult.success = result.success;
        if (result.success) {
            commitResult.changedViewports = std::move(result.changedViewports);
        } else {
            snow_canvas_commands::MutationResult clearResult =
                clearActiveDraftPresentation(runtime, viewport);
            if (clearResult.success) {
                commitResult.changedViewports = std::move(clearResult.changedViewports);
            }
        }
        updateRegion = committedTextRegion(updateRegion, displayCache, m_widget.rect());
    } else {
        snow_canvas_commands::MutationResult clearResult =
            clearActiveDraftPresentation(runtime, viewport);
        commitResult.success = clearResult.success;
        if (clearResult.success) {
            commitResult.changedViewports = std::move(clearResult.changedViewports);
        }
    }

    resetInputMethod();
    if (refocusWidget) {
        m_widget.setFocus(Qt::OtherFocusReason);
    }
    snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
    return commitResult;
}

SnowCanvasWidgetTextInteraction::SelectionRestoreResult
SnowCanvasWidgetTextInteraction::restoreFinishedExistingSelection(
    SnowRuntime runtime, SnowViewport viewport, const FinishedExistingEdit& edit) {
    SelectionRestoreResult result;
    if (!edit.hasElement) {
        return result;
    }

    snow_canvas_commands::MutationResult selectResult =
        snow_canvas_commands::selectElement(runtime, viewport, edit.elementId);
    if (!selectResult.success) {
        return result;
    }

    result.restored = true;
    result.changedViewports = std::move(selectResult.changedViewports);
    return result;
}

SnowCanvasWidgetTextInteraction::CancelResult
SnowCanvasWidgetTextInteraction::cancel(SnowRuntime runtime, SnowViewport viewport,
                                        const SnowCanvasDisplayCache& displayCache) {
    CancelResult result;
    if (!m_session.isActive()) {
        return result;
    }

    const QRegion updateRegion = editingRegion(displayCache, m_widget.font());
    m_session.cancel();
    setInputMethodEnabled(false);
    stopCaretBlink();
    m_selectionDragging = false;
    snow_canvas_commands::MutationResult clearResult =
        clearActiveDraftPresentation(runtime, viewport);
    result.changedViewports = std::move(clearResult.changedViewports);
    result.sessionEnded = true;
    resetInputMethod();
    m_widget.setFocus(Qt::OtherFocusReason);
    snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
    return result;
}

bool SnowCanvasWidgetTextInteraction::handleEditorMousePress(
    QMouseEvent* event, const SnowCanvasDisplayCache& displayCache, const QFont& baseFont) {
    m_selectionDragging = false;
    if (event == nullptr || !m_session.isActive() || event->button() != Qt::LeftButton) {
        return false;
    }
    if (!editorContains(displayCache, event->position())) {
        return false;
    }

    m_widget.setFocus(Qt::MouseFocusReason);
    m_selectionDragging = true;
    setCursorFromViewPosition(displayCache, baseFont, event->position(),
                              (event->modifiers() & Qt::ShiftModifier) != 0);
    event->accept();
    return true;
}

bool SnowCanvasWidgetTextInteraction::handleEditorMouseMove(
    QMouseEvent* event, const SnowCanvasDisplayCache& displayCache, const QFont& baseFont) {
    if (event == nullptr || !m_session.isActive()) {
        return false;
    }

    if (!m_selectionDragging) {
        if (event->buttons() != Qt::NoButton) {
            return false;
        }

        if (editorContains(displayCache, event->position())) {
            m_cursorController.setCursor(SnowCanvasCursorLayer::CanvasTool,
                                         QCursor(Qt::IBeamCursor));
            event->accept();
            return true;
        }
        if (m_session.isDistanceValue())
            m_cursorController.clearCursor(SnowCanvasCursorLayer::CanvasTool);
        return false;
    }

    setCursorFromViewPosition(displayCache, baseFont, event->position(), true);
    event->accept();
    return true;
}

bool SnowCanvasWidgetTextInteraction::handleEditorMouseRelease(QMouseEvent* event) {
    if (event == nullptr || !m_selectionDragging || event->button() != Qt::LeftButton) {
        return false;
    }

    m_selectionDragging = false;
    event->accept();
    return true;
}

SnowCanvasWidgetTextInteraction::EditorEventResult SnowCanvasWidgetTextInteraction::handleKeyPress(
    QKeyEvent* event, SnowRuntime runtime, SnowViewport viewport, bool hasViewport,
    SnowCanvasDisplayCache& displayCache, bool deleteTextAfterCursor) {
    EditorEventResult result;
    if (!m_session.isActive()) {
        return result;
    }

    const QRegion beforeRegion = editingRegion(displayCache, m_widget.font());
    const SnowCanvasTextEditorSession::KeyResult keyResult = m_session.handleKeyPress(
        event, m_widget.font(), displayCache.sceneInfo(), deleteTextAfterCursor);
    if (!keyResult.handled) {
        return result;
    }

    result.handled = true;
    result.consume = true;
    if (event != nullptr) {
        event->accept();
    }
    switch (keyResult.command) {
    case SnowCanvasTextEditorSession::EventCommand::Cancel: {
        auto canceled = cancel(runtime, viewport, displayCache);
        result.changedViewports = std::move(canceled.changedViewports);
        result.sessionEnded = canceled.sessionEnded;
        return result;
    }
    case SnowCanvasTextEditorSession::EventCommand::DeleteElement:
    case SnowCanvasTextEditorSession::EventCommand::Commit: {
        if (m_session.isDistanceValue()) {
            commitInputMethod();
            if (!m_session.parsedDistanceValue().has_value())
                return result;
        }
        CommitResult commitResult =
            commit(runtime, viewport, hasViewport, displayCache, true,
                   keyResult.command == SnowCanvasTextEditorSession::EventCommand::DeleteElement);
        result.finishedExistingEdit = commitResult.finishedExistingEdit;
        result.changedViewports = std::move(commitResult.changedViewports);
        result.sessionEnded = commitResult.sessionEnded;
        return result;
    }
    case SnowCanvasTextEditorSession::EventCommand::None:
    default:
        break;
    }

    const QRegion caretResetRegion = resetCaretBlink(displayCache, m_widget.font());
    if (keyResult.changed) {
        snow_canvas_commands::MutationResult draftResult =
            publishActiveDraftPresentation(runtime, viewport);
        result.changedViewports = std::move(draftResult.changedViewports);
        QRegion updateRegion = beforeRegion;
        updateRegion += editingRegion(displayCache, m_widget.font());
        updateRegion += caretResetRegion;
        snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
        updateInputMethod();
    } else {
        snow_canvas_widget_repaint::updateClipped(m_widget, caretResetRegion);
    }
    return result;
}

bool SnowCanvasWidgetTextInteraction::handleKeyRelease(QKeyEvent* event) {
    if (!m_session.isActive()) {
        return false;
    }
    if (event != nullptr) {
        event->accept();
    }
    return true;
}

SnowCanvasWidgetTextInteraction::InputMethodEventResult
SnowCanvasWidgetTextInteraction::handleInputMethodEvent(QInputMethodEvent* event,
                                                        SnowRuntime runtime, SnowViewport viewport,
                                                        const SnowCanvasDisplayCache& displayCache,
                                                        const QFont& baseFont) {
    InputMethodEventResult result;
    if (!m_session.isActive()) {
        return result;
    }

    QRegion updateRegion = editingRegion(displayCache, baseFont);
    const bool changed = m_session.handleInputMethodEvent(event, baseFont);
    updateRegion += editingRegion(displayCache, baseFont);
    const QRegion caretResetRegion = resetCaretBlink(displayCache, baseFont);
    if (changed) {
        snow_canvas_commands::MutationResult draftResult =
            publishActiveDraftPresentation(runtime, viewport);
        result.changedViewports = std::move(draftResult.changedViewports);
        updateRegion += caretResetRegion;
        snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
        updateInputMethod();
    } else {
        snow_canvas_widget_repaint::updateClipped(m_widget, caretResetRegion);
    }
    if (event != nullptr) {
        event->accept();
    }
    result.handled = true;
    return result;
}

QVariant
SnowCanvasWidgetTextInteraction::inputMethodQuery(Qt::InputMethodQuery query,
                                                  const SnowCanvasDisplayCache& displayCache,
                                                  const QFont& baseFont) const {
    if (!m_session.isActive()) {
        return {};
    }
    return m_session.inputMethodQuery(query, baseFont, displayCache.sceneInfo());
}

QRegion SnowCanvasWidgetTextInteraction::setCursorFromViewPosition(
    const SnowCanvasDisplayCache& displayCache, const QFont& baseFont, const QPointF& viewPosition,
    bool keepSelection) {
    if (!m_session.isActive()) {
        return {};
    }

    QRegion updateRegion = editingRegion(displayCache, baseFont);
    const bool changed = m_session.setCursorFromViewPosition(baseFont, displayCache.sceneInfo(),
                                                             viewPosition, keepSelection);
    const QRegion caretResetRegion = resetCaretBlink(displayCache, baseFont);
    if (!changed && caretResetRegion.isEmpty()) {
        return {};
    }
    if (changed) {
        updateRegion += editingRegion(displayCache, baseFont);
    } else {
        updateRegion = {};
    }
    updateRegion += caretResetRegion;
    snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
    updateInputMethod();
    return updateRegion;
}

QRegion SnowCanvasWidgetTextInteraction::editingRegion(const SnowCanvasDisplayCache& displayCache,
                                                       const QFont& baseFont) const {
    QRegion region = m_session.editingRegion(baseFont, displayCache.sceneInfo());
    region += snow_canvas_text_editor_connector::connectorRegion(
        displayCache.sceneInfo(), displayCache.sceneItems(), displayCache.sceneItemCount(),
        m_session.previewItem());
    return region;
}

const SnowSceneDisplayItem*
SnowCanvasWidgetTextInteraction::findTextSceneItem(const SnowCanvasDisplayCache& displayCache,
                                                   SnowElementId id) const {
    if (!snow_canvas_element_id::hasElementId(id)) {
        return nullptr;
    }
    const SnowCanvasSceneItem* sceneItems = displayCache.sceneItems();
    const std::uint32_t sceneItemCount = displayCache.sceneItemCount();
    for (std::uint32_t index = 0; index < sceneItemCount; ++index) {
        const SnowSceneDisplayItem& item = sceneItems[index];
        if (item.kind == SNOW_SCENE_DISPLAY_ITEM_TEXT &&
            snow_canvas_element_id::sameElementId(item.element_id, id)) {
            return &item;
        }
    }
    return nullptr;
}

QPointF
SnowCanvasWidgetTextInteraction::viewToCanvasPoint(const SnowCanvasDisplayCache& displayCache,
                                                   const QPointF& viewPosition) const {
    const SceneDisplayInfo& sceneInfo = displayCache.sceneInfo();
    return snow_canvas_render_geometry::viewToCanvas(
        sceneInfo.camera_center_x, sceneInfo.camera_center_y, sceneInfo.camera_zoom,
        sceneInfo.surface_width, sceneInfo.surface_height, viewPosition);
}

QPointF
SnowCanvasWidgetTextInteraction::canvasToViewPoint(const SnowCanvasDisplayCache& displayCache,
                                                   const QPointF& canvasPosition) const {
    const SceneDisplayInfo& sceneInfo = displayCache.sceneInfo();
    return snow_canvas_render_geometry::canvasToView(
        sceneInfo.camera_center_x, sceneInfo.camera_center_y, sceneInfo.camera_zoom,
        sceneInfo.surface_width, sceneInfo.surface_height, canvasPosition.x(), canvasPosition.y());
}

bool SnowCanvasWidgetTextInteraction::attachEditor(const SnowCanvasDisplayCache& displayCache,
                                                   const QPointF& fallbackViewPosition,
                                                   bool placeCursorFromViewPosition) {
    if (!m_session.isActive()) {
        return false;
    }

    setInputMethodEnabled(true);
    resetInputMethod();
    QRegion updateRegion = editingRegion(displayCache, m_widget.font());
    m_session.updatePreviewFromState(m_widget.font());
    updateRegion += editingRegion(displayCache, m_widget.font());
    if (placeCursorFromViewPosition) {
        if (m_session.setCursorFromViewPosition(m_widget.font(), displayCache.sceneInfo(),
                                                fallbackViewPosition)) {
            updateRegion += editingRegion(displayCache, m_widget.font());
        }
    }
    updateRegion += resetCaretBlink(displayCache, m_widget.font());

    m_widget.setFocus(Qt::MouseFocusReason);
    snow_canvas_widget_repaint::updateCoalesced(m_widget, updateRegion);
    updateInputMethod();
    return true;
}

void SnowCanvasWidgetTextInteraction::setInputMethodEnabled(bool enabled) {
    if (m_widget.testAttribute(Qt::WA_InputMethodEnabled) == enabled) {
        return;
    }

    m_widget.setAttribute(Qt::WA_InputMethodEnabled, enabled);
    if (m_widget.hasFocus()) {
        updateInputMethod();
    }
}

QRegion SnowCanvasWidgetTextInteraction::resetCaretBlink(const SnowCanvasDisplayCache& displayCache,
                                                         const QFont& baseFont) {
    const QRegion previousCaretRegion = m_caretUpdateRegion;
    m_caretUpdateRegion = m_session.caretRegion(baseFont, displayCache.sceneInfo());

    QRegion repaintRegion;
    if (!m_caretVisible) {
        repaintRegion = previousCaretRegion + m_caretUpdateRegion;
    }
    m_caretVisible = true;
    if (m_caretFlashTimeMs > 0 && m_session.isActive()) {
        m_caretBlinkTimer.start(caretBlinkPhaseDuration(m_caretFlashTimeMs));
    } else {
        m_caretBlinkTimer.stop();
    }
    return repaintRegion;
}

void SnowCanvasWidgetTextInteraction::setCaretFlashTime(int flashTimeMs) {
    m_caretFlashTimeMs = qMax(0, flashTimeMs);
    if (!m_session.isActive()) {
        m_caretBlinkTimer.stop();
        m_caretVisible = true;
        return;
    }

    const bool needsRepaint = !m_caretVisible;
    m_caretVisible = true;
    if (m_caretFlashTimeMs > 0) {
        m_caretBlinkTimer.start(caretBlinkPhaseDuration(m_caretFlashTimeMs));
    } else {
        m_caretBlinkTimer.stop();
    }
    if (needsRepaint) {
        snow_canvas_widget_repaint::updateClipped(m_widget, m_caretUpdateRegion);
    }
}

void SnowCanvasWidgetTextInteraction::stopCaretBlink() {
    m_caretBlinkTimer.stop();
    m_caretUpdateRegion = {};
    m_caretVisible = true;
}

void SnowCanvasWidgetTextInteraction::handleCaretBlinkTimeout() {
    if (!m_session.isActive() || m_caretFlashTimeMs <= 0) {
        stopCaretBlink();
        return;
    }

    m_caretVisible = !m_caretVisible;
    snow_canvas_widget_repaint::updateClipped(m_widget, m_caretUpdateRegion);
}
