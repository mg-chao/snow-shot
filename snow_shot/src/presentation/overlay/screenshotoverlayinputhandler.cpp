#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotstylebinding.h"

#include <numbers>

#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotselectionlimits.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/storage/settingsadapters.h"

#include "snow_draw_qt/snow_canvas_path_geometry.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/screenshotregionpreferences.h"
#include <QApplication>
#include <QLineF>
#include "snow_shot/image/screenshotregionpoints.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr qreal kSelectionEdgeTolerance = 8.0;
constexpr qreal kEqualWidthHeightAspectRatio = 1.0;

bool recognitionTool(ScreenshotActiveTool tool) {
    return isScreenshotRecognitionTool(tool);
}

} // namespace

ScreenshotOverlayInputHandler::ScreenshotOverlayInputHandler(
    ScreenshotOverlayInputHandlerContext context)
    : m_context(std::move(context)) {
    m_regionPreviewTimer.setSingleShot(true);
    QObject::connect(&m_regionPreviewTimer, &QTimer::timeout, &m_regionPreviewTimer, [this] {
        if (customRegionInputActive() && m_context.selection.constructionActive())
            updateRegionDraft(m_pendingRegionPointer, m_pendingRegionEdge);
    });
}

ScreenshotOverlayInputHandler::~ScreenshotOverlayInputHandler() {
    // Rollback owns only the selection and a guarded mouse-grab widget, not UI services.
    static_cast<void>(m_context.interaction.cancelEffectDrag());
}

bool ScreenshotOverlayInputHandler::selectionPointerActive() const {
    return m_externalDragActive || m_context.interaction.dragging() ||
           m_context.intelligentSelection.pressActive() || m_freehandPressed;
}

bool ScreenshotOverlayInputHandler::selectionTransactionActive() const {
    return selectionPointerActive() || regionOperationActive();
}

bool ScreenshotOverlayInputHandler::effectDragActive() const {
    return m_context.interaction.effectGesture().has_value();
}

ScreenshotSelectionEffectLayout
ScreenshotOverlayInputHandler::effectLayout(const ScreenshotOverlayWindow* overlay) const {
    if (!m_context.interaction.moveToolActive() || !m_context.interaction.movingSelection() ||
        m_context.interaction.effectEditorsSuppressed() || !m_context.selection.resizable() ||
        !m_context.selection.cornerRadiusApplicable() || m_externalDragActive)
        return {};
    const auto* canvas = m_context.actions.effectCanvas(overlay);
    return screenshotSelectionEffectLayout(
        m_context.selection.normalizedSelection(), m_context.selection.cornerRadius(),
        canvas != nullptr ? canvas->canvasToViewTransform() : QTransform(),
        canvas != nullptr ? QRectF(canvas->rect()) : m_context.geometry.canvasBounds());
}

ScreenshotSelectionEffectHandle
ScreenshotOverlayInputHandler::effectHandleAt(const ScreenshotOverlayWindow* overlay,
                                              const QPointF& localPosition) const {
    const auto layout = effectLayout(overlay);
    if (!layout.available || m_context.interaction.dragging())
        return ScreenshotSelectionEffectHandle::None;
    if (QLineF(localPosition, layout.shadow).length() <= kScreenshotSelectionShadowControlHitRadius)
        return ScreenshotSelectionEffectHandle::Width;
    const auto hovered = m_context.interaction.hoveredEffectHandle();
    if (screenshotSelectionRadiusHandle(hovered) &&
        QLineF(localPosition, layout.position(hovered)).length() <= 8)
        return hovered;
    return layout.nearestCorner(localPosition, 8);
}

bool ScreenshotOverlayInputHandler::updateEffectHover(ScreenshotOverlayWindow* overlay,
                                                      const QPointF& localPosition) {
    const auto layout = effectLayout(overlay);
    auto handle = ScreenshotSelectionEffectHandle::None;
    if (layout.available && !m_context.interaction.dragging()) {
        const auto previous = m_context.interaction.hoveredEffectHandle();
        if (screenshotSelectionRadiusHandle(previous) &&
            QLineF(localPosition, layout.position(previous)).length() <= 24)
            handle = previous;
        else
            handle = layout.nearestCorner(localPosition, 18);
        if (QLineF(localPosition, layout.shadow).length() <=
            kScreenshotSelectionShadowControlHitRadius)
            handle = ScreenshotSelectionEffectHandle::Width;
    }
    if (m_context.interaction.hoveredEffectHandle() != handle) {
        m_context.interaction.setHoveredEffectHandle(handle);
        m_context.actions.updateOverlayState();
    }
    const auto hit = effectHandleAt(overlay, localPosition);
    if (hit != ScreenshotSelectionEffectHandle::None) {
        m_context.actions.setEffectCursor(overlay, hit);
        return true;
    }
    return false;
}

bool ScreenshotOverlayInputHandler::beginEffectDrag(ScreenshotOverlayWindow* overlay,
                                                    const QPointF& localPosition) {
    const auto handle = effectHandleAt(overlay, localPosition);
    if (handle == ScreenshotSelectionEffectHandle::None)
        return false;
    const auto layout = effectLayout(overlay);
    const int original = handle == ScreenshotSelectionEffectHandle::Width
                             ? m_context.selection.effectWidth()
                             : m_context.selection.cornerRadius();
    QPointer<SnowCanvasWidget> grab = m_context.actions.effectCanvas(overlay);
    auto* selection = &m_context.selection;
    if (!m_context.interaction.beginEffectDrag(
            {handle, virtualPositionForOverlay(overlay, localPosition), original,
             layout.maximumRadius, layout.radiusPerCanvasUnit, layout.shadowDragDirection,
             [this, selection, handle, original, grab] {
                 m_consumeEffectRelease = true;
                 m_effectMouseGrab.clear();
                 if (handle == ScreenshotSelectionEffectHandle::Width)
                     static_cast<void>(selection->setEffectWidth(original));
                 else
                     static_cast<void>(selection->setCornerRadius(original));
                 if (grab != nullptr) {
                     grab->clearCursorForLayer(SnowCanvasCursorLayer::Host);
                     if (QWidget::mouseGrabber() == grab)
                         grab->releaseMouse();
                 }
             }}))
        return false;
    m_consumeEffectRelease = false;
    m_effectMouseGrab = grab;
    if (grab != nullptr)
        grab->grabMouse();
    m_context.actions.updateOverlayState();
    m_context.actions.setEffectCursor(overlay, handle);
    return true;
}

void ScreenshotOverlayInputHandler::updateEffectDrag(const QPointF& canvasPosition) {
    if (!effectDragActive())
        return;
    const auto gesture = *m_context.interaction.effectGesture();
    const QPointF delta = canvasPosition - gesture.pressPosition;
    int value = gesture.originalValue;
    if (gesture.handle == ScreenshotSelectionEffectHandle::Width) {
        value = qRound(std::clamp(
            value + delta.x() * gesture.shadowDragDirection, 0.0,
            static_cast<qreal>(snow_shot::presentation::kScreenshotSelectionShadowWidthMax)));
    } else if (!delta.isNull()) {
        const auto direction = screenshotSelectionRadiusInwardDirection(gesture.handle);
        value = qRound(std::clamp(std::min<qreal>(value, gesture.maximumRadius) +
                                      (delta.x() * direction.x() + delta.y() * direction.y()) /
                                          2.0 * gesture.radiusPerCanvasUnit,
                                  0.0, std::floor(gesture.maximumRadius)));
    }
    if (m_context.actions.previewSelectionEffect)
        m_context.actions.previewSelectionEffect(gesture.handle, value);
    else {
        const bool changed = gesture.handle == ScreenshotSelectionEffectHandle::Width
                                 ? m_context.selection.setEffectWidth(value)
                                 : m_context.selection.setCornerRadius(value);
        if (changed)
            m_context.actions.updateOverlayState();
    }
}

void ScreenshotOverlayInputHandler::finishEffectDrag(ScreenshotOverlayWindow* overlay,
                                                     const QPointF& localPosition) {
    const auto gesture = *m_context.interaction.effectGesture();
    updateEffectDrag(virtualPositionForOverlay(overlay, localPosition));
    const int value = gesture.handle == ScreenshotSelectionEffectHandle::Width
                          ? m_context.selection.effectWidth()
                          : m_context.selection.cornerRadius();
    m_context.interaction.finishEffectDrag();
    if (m_effectMouseGrab != nullptr && QWidget::mouseGrabber() == m_effectMouseGrab)
        m_effectMouseGrab->releaseMouse();
    m_effectMouseGrab.clear();
    if (value != gesture.originalValue)
        m_context.actions.commitSelectionEffects();
    m_context.actions.updateOverlayState();
    handleHoverMove(overlay, localPosition);
}

bool ScreenshotOverlayInputHandler::cancelEffectDrag() {
    if (!m_context.interaction.cancelEffectDrag())
        return false;
    m_effectMouseGrab.clear();
    m_consumeEffectRelease = true;
    m_context.actions.updateOverlayState();
    return true;
}

void ScreenshotOverlayInputHandler::leaveEffectEditors() {
    if (!effectDragActive() &&
        m_context.interaction.hoveredEffectHandle() != ScreenshotSelectionEffectHandle::None) {
        m_context.interaction.setHoveredEffectHandle(ScreenshotSelectionEffectHandle::None);
        m_context.actions.updateOverlayState();
    }
}

bool ScreenshotOverlayInputHandler::handleEffectDoubleClick(ScreenshotOverlayWindow* overlay,
                                                            const QPointF& position) {
    return acceptInput() && (effectDragActive() || beginEffectDrag(overlay, position));
}

ScreenshotSelectionDragMode ScreenshotOverlayInputHandler::selectionResizeDragModeAtCanvasPosition(
    const QPointF& canvasPosition) const {
    if (!(m_context.interaction.editing() || m_context.interaction.scrollingCapture() ||
          m_context.interaction.movingSelection())) {
        return ScreenshotSelectionDragMode::None;
    }
    return dragModeForVirtualPosition(canvasPosition, true);
}

bool ScreenshotOverlayInputHandler::beginSelectionResizeAtCanvasPosition(
    const QPointF& canvasPosition) {
    const ScreenshotSelectionDragMode dragMode =
        selectionResizeDragModeAtCanvasPosition(canvasPosition);
    if (dragMode == ScreenshotSelectionDragMode::None || m_context.interaction.dragging()) {
        return false;
    }

    const ScreenshotActiveTool activeTool = m_context.interaction.activeTool();
    if (m_context.interaction.scrollingCapture()) {
        const QRect bounds = m_context.interaction.scrollingViewport.bounds();
        if (bounds.isEmpty())
            return false;
        m_scrollingResize.emplace();
        if (m_context.selection.aspectRatioLocked())
            m_scrollingResize->aspectRatio = qreal(bounds.height()) / bounds.width();
        m_context.actions.pauseScrollingCapture();
        if (!m_scrollingResize)
            return false;
    } else if (m_context.interaction.editing() && activeTool != ScreenshotActiveTool::Move) {
        m_toolBeforeSelectionResize = activeTool;
    } else if (!m_context.interaction.movingSelection()) {
        return false;
    }

    const CapturedDisplayModel* display =
        m_context.geometry.displayForCanvasPoint(m_context.displaySession, canvasPosition);
    ScreenshotOverlayWindow* overlay =
        display != nullptr ? m_context.displaySession.overlayForDisplay(display) : nullptr;
    if (m_toolBeforeSelectionResize.has_value()) {
        if (!m_context.actions.activateTool(ScreenshotActiveTool::Move,
                                            ScreenshotToolActivationReason::SelectionResize)) {
            m_toolBeforeSelectionResize.reset();
            restoreScrollingCaptureAfterFailedResize();
            return false;
        }
    } else {
        m_context.interaction.setMoveTool(m_context.selection.hasPixelSelection(), false);
    }
    beginSelectionDrag(overlay, canvasPosition, dragMode);
    if (!m_context.interaction.dragging()) {
        restoreToolAfterSelectionResize();
        restoreScrollingCaptureAfterFailedResize();
    }
    return m_context.interaction.dragging();
}

void ScreenshotOverlayInputHandler::updateSelectionResizeAtCanvasPosition(
    const QPointF& canvasPosition) {
    if (m_context.interaction.dragging()) {
        updateSelectionDrag(canvasPosition);
    }
}

void ScreenshotOverlayInputHandler::finishSelectionResizeAtCanvasPosition(
    const QPointF& canvasPosition) {
    if (!m_context.interaction.dragging()) {
        return;
    }
    const CapturedDisplayModel* display =
        m_context.geometry.displayForCanvasPoint(m_context.displaySession, canvasPosition);
    ScreenshotOverlayWindow* overlay =
        display != nullptr ? m_context.displaySession.overlayForDisplay(display) : nullptr;
    finishSelectionDrag(overlay, {}, canvasPosition);
}

bool ScreenshotOverlayInputHandler::acceptInput(bool genuine) {
    ScreenshotStartupContext* startup = m_context.displaySession.startup.get();
    if (!startup || !startup->suppressesInput())
        return true;
    if (!genuine || startup->phase == ScreenshotStartupContext::Phase::Preparing)
        return false;
    startup->resumeLiveInput();
    return true;
}

void ScreenshotOverlayInputHandler::handleMousePress(ScreenshotOverlayWindow* overlay,
                                                     const QPointF& localPosition) {
    if (!acceptInput())
        return;
    if (m_externalDragActive)
        return;
    if (m_canvasColorSamplingArmed) {
        m_canvasColorSamplingArmed = false;
        static_cast<void>(m_context.actions.sampleCanvasColor(overlay, localPosition));
        return;
    }
    if (effectDragActive() || beginEffectDrag(overlay, localPosition))
        return;
    m_consumeEffectRelease = false;
    updateGuideLines(overlay, localPosition);
    m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
    const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
    if (multiRegionEditing() && !regionOperationActive() && !m_moveEntireSelectionShortcut &&
        m_context.interaction.moveToolActive() &&
        QRectF(m_context.selection.pixelSelection()).contains(virtualPosition) &&
        !m_context.selection.regionAt(virtualPosition))
        return;
    if (m_context.interaction.movingSelection() && outsideClickRecreatesSelection() &&
        dragModeForVirtualPosition(virtualPosition, false) == ScreenshotSelectionDragMode::None) {
        // The first outside click resets the selection and resumes rectangle smart framing.
        m_context.selection.clearSelection();
        m_context.interaction.returnToSelectionMode(false);
        m_context.captureState.sessionState = ScreenshotSessionState::OverlayVisible;
        m_context.intelligentSelection.clearHitPath();
        static_cast<void>(m_context.actions.returnToIntelligentSelection(
            physicalPositionForCanvasPoint(virtualPosition)));
        m_context.actions.hideMainToolbar();
        m_context.actions.updateOverlayState();
        m_context.actions.setOverlayCursor(overlay, ScreenshotSelectionDragMode::Marquee);
        m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
        return;
    }
    if (customRegionInputActive()) {
        // A retained selection can still be moved while custom-region creation is armed.
        if (!m_context.selection.constructionActive() &&
            !m_context.selection.regionOperationActive() &&
            m_context.selection.hasPixelSelection()) {
            const ScreenshotSelectionDragMode hitMode =
                dragModeForVirtualPosition(virtualPosition, false);
            if (hitMode != ScreenshotSelectionDragMode::None) {
                beginSelectionDrag(overlay, virtualPosition, hitMode);
                return;
            }
            m_context.selection.clearSelection();
        }
        if (!m_context.selection.constructionActive())
            m_regionPoints.clear();
        if (m_context.selection.regionType() == ScreenshotRegionType::Freehand) {
            m_regionPoints.clear();
            m_freehandPressed = true;
            m_freehandRawStart = 0;
            m_freehandFilter.reset(virtualPosition);
        }
        m_context.actions.pauseIntelligentSelection();
        m_context.intelligentSelection.clearTransientState();
        m_context.interaction.returnToSelectionMode(false);
        m_context.actions.hideMainToolbar();
        if (m_regionPoints.size() < 16384 &&
            (m_regionPoints.isEmpty() ||
             QLineF(m_regionPoints.last(), virtualPosition).length() > 0.01))
            m_regionPoints.append(virtualPosition);
        updateRegionDraft(virtualPosition, false);
        return;
    }
    const ScreenshotActiveTool activeTool = m_context.interaction.activeTool();
    const ScreenshotSelectionDragMode borderDragMode =
        dragModeForVirtualPosition(virtualPosition, true);
    if ((m_context.interaction.scrollingCapture() ||
         (m_context.interaction.editing() && activeTool != ScreenshotActiveTool::Move)) &&
        borderDragMode != ScreenshotSelectionDragMode::None) {
        static_cast<void>(beginSelectionResizeAtCanvasPosition(virtualPosition));
        return;
    }
    if (m_context.interaction.movingSelection()) {
        const ScreenshotSelectionDragMode hitMode =
            dragModeForVirtualPosition(virtualPosition, false);
        beginSelectionDrag(overlay, virtualPosition, hitMode);
        return;
    }

    if (m_context.interaction.intelligentSelecting()) {
        handleIntelligentSelectionPress(virtualPosition);
        return;
    }

    if (!m_context.interaction.manualSelecting()) {
        return;
    }

    // Manual mode can retain a live selection (for example while the selector
    // is unavailable or after a selection is restored). In that state, a press
    // inside its bounds must move the existing selection instead of
    // restarting the marquee from the press point.
    const ScreenshotSelectionDragMode hitMode =
        m_context.selection.regionOperationActive()
            ? ScreenshotSelectionDragMode::None
            : dragModeForVirtualPosition(virtualPosition, false);
    beginSelectionDrag(overlay, virtualPosition,
                       hitMode == ScreenshotSelectionDragMode::None
                           ? ScreenshotSelectionDragMode::Marquee
                           : hitMode);
}

void ScreenshotOverlayInputHandler::beginExternalSelectionDrag(const QPointF& canvasPosition) {
    if (m_externalDragActive) {
        beginSelectionDrag(nullptr, canvasPosition, ScreenshotSelectionDragMode::Marquee);
    }
}

void ScreenshotOverlayInputHandler::beginExternalSelectionDrag(const QPointF& start,
                                                               const QPointF& latestEnd) {
    if (m_externalDragActive) {
        beginSelectionDrag(nullptr, start, ScreenshotSelectionDragMode::Marquee, latestEnd);
    }
}

void ScreenshotOverlayInputHandler::updateExternalSelectionDrag(const QPointF& canvasPosition) {
    if (m_externalDragActive && m_context.interaction.dragging()) {
        updateSelectionDrag(canvasPosition);
    }
}

void ScreenshotOverlayInputHandler::applyExternalReleasePosition(const QPointF& canvasPosition) {
    // Confirmation presents the result. A modifier may have changed since the last mouse move.
    if (m_externalDragActive && m_context.interaction.dragging())
        updateSelectionDragState(canvasPosition);
}

void ScreenshotOverlayInputHandler::beginSelectionDrag(ScreenshotOverlayWindow* overlay,
                                                       const QPointF& virtualPosition,
                                                       ScreenshotSelectionDragMode dragMode,
                                                       const std::optional<QPointF>& latestEnd) {
    if (dragMode == ScreenshotSelectionDragMode::None) {
        return;
    }

    const ScreenshotSelectionDragMode requestedDragMode = dragMode;
    if (m_moveEntireSelectionShortcut && dragMode != ScreenshotSelectionDragMode::Marquee) {
        dragMode = ScreenshotSelectionDragMode::All;
        m_moveDragModeBeforeShortcut = requestedDragMode == ScreenshotSelectionDragMode::All
                                           ? ScreenshotSelectionDragMode::None
                                           : requestedDragMode;
    } else {
        m_moveDragModeBeforeShortcut = ScreenshotSelectionDragMode::None;
    }
    if (!m_context.interaction.enterSelectionDrag(dragMode)) {
        return;
    }
    m_selectionWheelSteps.reset();
    m_selectionResizeWheelSteps.reset();
    m_angleWheelSteps.reset();
    m_snappedDuringSelectionDrag = false;
    if (m_keepSelectionAspectRatioShortcut) {
        m_aspectShortcutUsedForSelectionDrag = true;
    }
    m_context.captureState.sessionState = ScreenshotSessionState::OverlayVisible;
    m_context.actions.pauseIntelligentSelection();
    if (dragMode == ScreenshotSelectionDragMode::Marquee) {
        if (!m_context.selection.regionOperationActive()) {
            m_context.selection.clearSelection();
        }
        m_context.selection.setSelectionStartEnd(virtualPosition, virtualPosition);
        m_context.intelligentSelection.clearHitPath();
        m_marqueeAnchor = virtualPosition;
    } else {
        m_marqueeAnchor = QPointF();
    }
    m_lastMoveDragPosition = virtualPosition;
    const bool borderResizeDrag = dragMode != ScreenshotSelectionDragMode::All &&
                                  dragMode != ScreenshotSelectionDragMode::Marquee;
    if (borderResizeDrag && snow_shot::storage::ScreenshotSettings().selectionResizeMode() ==
                                QStringLiteral("follow_mouse_position")) {
        // The grabbed border must sit on the pointer before the drag origin is
        // captured so the delta-based drag math tracks the pointer position.
        const QRectF adjusted = grabAdjustedScreenshotSelectionRect(
            dragMode, m_context.interaction.displayedBounds(m_context.selection), virtualPosition,
            m_context.geometry.canvasBounds(),
            snow_shot::presentation::kScreenshotSelectionMinimumSize);
        if (m_scrollingResize)
            applyDragRect(adjusted);
        else
            m_context.selection.setSelectionRect(adjusted);
    }
    if (m_scrollingResize)
        rebaseSelectionDrag(virtualPosition);
    else
        m_context.selection.beginMoveDrag(virtualPosition, m_moveEntireSelectionShortcut);
    // Global capture already has a buffered endpoint when its hidden first frame is ready.
    // Apply the shared drag transaction before publishing any initial presentation state.
    if (latestEnd) {
        updateSelectionDragState(*latestEnd);
        dragMode = m_context.interaction.dragMode();
    }
    m_context.actions.hideMainToolbar();
    m_context.actions.updateOverlayState();
    m_context.actions.setOverlayCursor(overlay, dragMode);
    m_context.actions.updateColorPickerForSelectionDrag(latestEnd.value_or(virtualPosition));
}

void ScreenshotOverlayInputHandler::handleIntelligentSelectionPress(
    const QPointF& virtualPosition) {
    m_context.intelligentSelection.beginPress(virtualPosition,
                                              m_context.intelligentSelection.currentSelection());
}

bool ScreenshotOverlayInputHandler::shouldHandleMouseEvent(const ScreenshotOverlayWindow* overlay,
                                                           const QPointF& localPosition,
                                                           bool leftButtonActive) const {
    if (effectDragActive() || m_consumeEffectRelease ||
        effectHandleAt(overlay, localPosition) != ScreenshotSelectionEffectHandle::None)
        return true;
    if (m_externalDragActive || customRegionInputActive() || m_consumeRegionRelease)
        return true;
    if (m_canvasColorSamplingArmed) {
        return true;
    }
    const ScreenshotActiveTool activeTool = m_context.interaction.activeTool();
    if ((m_context.interaction.scrollingCapture() ||
         (m_context.interaction.editing() && activeTool != ScreenshotActiveTool::Move)) &&
        dragModeForPosition(overlay, localPosition, true) != ScreenshotSelectionDragMode::None) {
        return true;
    }
    if (recognitionTool(activeTool)) {
        return true;
    }
    if (m_context.interaction.selecting()) {
        return true;
    }
    if (m_context.interaction.dragging()) {
        return true;
    }
    if (m_context.interaction.movingSelection()) {
        return (leftButtonActive && outsideClickRecreatesSelection()) ||
               dragModeForPosition(overlay, localPosition, false) !=
                   ScreenshotSelectionDragMode::None;
    }
    return false;
}

void ScreenshotOverlayInputHandler::handleMouseMove(ScreenshotOverlayWindow* overlay,
                                                    const QPointF& localPosition) {
    if (!acceptInput())
        return;
    if (m_externalDragActive)
        return;
    if (effectDragActive()) {
        updateEffectDrag(virtualPositionForOverlay(overlay, localPosition));
        return;
    }
    if (m_canvasColorSamplingArmed) {
        m_context.actions.previewCanvasColor(overlay, localPosition);
        return;
    }
    updateGuideLines(overlay, localPosition);
    if (customRegionInputActive()) {
        const QPointF pointer = virtualPositionForOverlay(overlay, localPosition);
        if (!m_context.selection.constructionActive() &&
            !m_context.selection.regionOperationActive() &&
            m_context.selection.hasPixelSelection() &&
            dragModeForVirtualPosition(pointer, false) != ScreenshotSelectionDragMode::None) {
            handleHoverMove(overlay, localPosition);
            return;
        }
        if (m_freehandPressed)
            m_freehandFilter.append(pointer);
        if (m_context.selection.constructionActive()) {
            m_pendingRegionPointer = pointer;
            m_pendingRegionEdge = !m_freehandPressed;
            if (!m_regionPreviewTimer.isActive())
                m_regionPreviewTimer.start(0);
        } else
            m_context.actions.updateOverlayState();
        m_context.actions.setOverlayCursor(overlay, ScreenshotSelectionDragMode::Marquee);
        m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
        return;
    }
    if (m_context.interaction.intelligentSelecting()) {
        const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
        handleIntelligentSelectionMove(overlay, localPosition, virtualPosition);
        return;
    }

    if (!m_context.interaction.dragging()) {
        handleHoverMove(overlay, localPosition);
        return;
    }

    const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
    updateSelectionDrag(virtualPosition);
}

void ScreenshotOverlayInputHandler::handleIntelligentSelectionMove(ScreenshotOverlayWindow* overlay,
                                                                   const QPointF& localPosition,
                                                                   const QPointF& virtualPosition) {
    if (m_context.intelligentSelection.pressActive()) {
        if (m_context.intelligentSelection.shouldStartManualDrag(
                virtualPosition, QApplication::startDragDistance())) {
            const QPointF pressPosition = m_context.intelligentSelection.pressPosition();
            m_context.intelligentSelection.clearPress();
            beginSelectionDrag(overlay, pressPosition, ScreenshotSelectionDragMode::Marquee);
            updateSelectionDrag(virtualPosition);
        }
        return;
    }

    requestIntelligentSelectionHitTest(virtualPosition);
    m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
}

void ScreenshotOverlayInputHandler::handleHoverMove(ScreenshotOverlayWindow* overlay,
                                                    const QPointF& localPosition) {
    if (updateEffectHover(overlay, localPosition))
        return;
    const ScreenshotActiveTool activeTool = m_context.interaction.activeTool();
    if (multiRegionEditing() &&
        m_context.selection.setHoveredRegion(activeTool == ScreenshotActiveTool::Move
                                                 ? virtualPositionForOverlay(overlay, localPosition)
                                                 : QPointF(qQNaN(), qQNaN())))
        m_context.actions.updateOverlayState();
    if (m_context.interaction.movingSelection() ||
        (m_context.interaction.manualSelecting() && m_context.selection.hasPixelSelection()) ||
        m_context.interaction.scrollingCapture() ||
        (m_context.interaction.editing() && activeTool != ScreenshotActiveTool::Move)) {
        const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
        const bool borderOnly =
            m_context.interaction.editing() || m_context.interaction.scrollingCapture();
        ScreenshotSelectionDragMode dragMode =
            dragModeForVirtualPosition(virtualPosition, borderOnly);
        if (m_context.interaction.manualSelecting() &&
            dragMode == ScreenshotSelectionDragMode::None) {
            dragMode = ScreenshotSelectionDragMode::Marquee;
        }
        if (m_context.interaction.movingSelection() && outsideClickRecreatesSelection() &&
            dragMode == ScreenshotSelectionDragMode::None &&
            (!m_context.selection.multiRegionEditing() ||
             !QRectF(m_context.selection.pixelSelection()).contains(virtualPosition))) {
            dragMode = ScreenshotSelectionDragMode::Marquee;
        }
        m_context.actions.setOverlayCursor(overlay, dragMode);
    }
    m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
}

void ScreenshotOverlayInputHandler::updateSelectionDrag(const QPointF& virtualPosition) {
    const auto revision = [this] {
        return m_scrollingResize ? m_context.interaction.scrollingViewport.revision()
                                 : m_context.selection.changeRevision();
    };
    const quint64 before = revision();
    updateSelectionDragState(virtualPosition);
    if ((!m_scrollingResize && !multiRegionEditing()) || revision() != before) {
        if (m_context.actions.requestSelectionDragPresentation)
            m_context.actions.requestSelectionDragPresentation();
        else
            m_context.actions.updateOverlayState();
    }
    m_context.actions.updateColorPickerForSelectionDrag(virtualPosition);
}

void ScreenshotOverlayInputHandler::updateRegionSnapModifiers(Qt::KeyboardModifiers modifiers,
                                                              bool recompute) {
    const bool enabled = modifiers.testFlag(Qt::ControlModifier);
    if (m_regionSnapCtrl == enabled)
        return;
    m_regionSnapCtrl = enabled;
    if (recompute && m_context.interaction.dragging() && multiRegionEditing() &&
        !m_moveEntireSelectionShortcut && !regionOperationActive())
        updateSelectionDrag(m_lastMoveDragPosition);
}

void ScreenshotOverlayInputHandler::clearRegionSnapping() {
    m_regionSnapCtrl = false;
    if (!m_context.selection.moveSnapGuides().isEmpty()) {
        m_context.selection.clearMoveSnapGuides();
        m_context.actions.updateOverlayState();
    }
}

void ScreenshotOverlayInputHandler::rebaseSelectionDrag(const QPointF& position) {
    if (m_scrollingResize) {
        m_scrollingResize->origin = m_context.interaction.scrollingViewport.bounds();
        m_scrollingResize->pointer = position;
    } else {
        m_context.selection.rebaseMoveDrag(position);
    }
}

void ScreenshotOverlayInputHandler::applyDragRect(const QRectF& rect) {
    if (m_scrollingResize) {
        if (!rect.isEmpty())
            m_context.interaction.scrollingViewport.setBounds(
                screenshotPixelRectForSelection(rect));
    } else {
        m_context.selection.setDraggedSelectionRect(rect, m_context.interaction.dragMode());
    }
}

void ScreenshotOverlayInputHandler::updateSelectionDragState(const QPointF& virtualPosition) {
    const QRectF previousSelection = m_context.interaction.displayedBounds(m_context.selection);
    m_lastMoveDragPosition = virtualPosition;
    if (m_keepSelectionAspectRatioShortcut && m_context.interaction.dragging()) {
        m_aspectShortcutUsedForSelectionDrag = true;
    }
    const QRectF dragged = selectionRectForDrag(m_context.interaction.dragMode(), virtualPosition);
    if (m_context.interaction.dragMode() == ScreenshotSelectionDragMode::All &&
        m_moveDragModeBeforeShortcut == ScreenshotSelectionDragMode::Marquee) {
        // Follow the actual bounded translation, not the raw pointer delta.
        m_marqueeAnchor += dragged.topLeft() - previousSelection.topLeft();
    }
    applyDragRect(dragged);
    if (m_moveEntireSelectionShortcut &&
        m_context.interaction.dragMode() == ScreenshotSelectionDragMode::Marquee &&
        m_context.selection.hasPixelSelection()) {
        // Space may be pressed immediately after mouse-down, before the
        // marquee has a non-zero size. Defer the mode switch until the first
        // usable rectangle exists so movement still translates that rectangle.
        m_moveDragModeBeforeShortcut = ScreenshotSelectionDragMode::Marquee;
        m_context.selection.rebaseMoveDrag(virtualPosition);
        static_cast<void>(
            m_context.interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All));
    }
}

void ScreenshotOverlayInputHandler::handleMouseRelease(ScreenshotOverlayWindow* overlay,
                                                       const QPointF& localPosition) {
    if (!acceptInput())
        return;
    if (m_externalDragActive)
        return;
    if (effectDragActive()) {
        finishEffectDrag(overlay, localPosition);
        return;
    }
    if (m_consumeEffectRelease) {
        m_consumeEffectRelease = false;
        return;
    }
    const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
    if (m_consumeRegionRelease) {
        m_consumeRegionRelease = false;
        return;
    }
    if (customRegionInputActive()) {
        if (m_freehandPressed) {
            m_freehandFilter.append(virtualPosition);
            flushFreehandPoints(true);
            m_freehandPressed = false;
            if (!finishRegionDraft()) {
                m_regionPoints.clear();
                m_context.selection.clearDraftRegion();
                m_context.actions.updateOverlayState();
            }
        }
        return;
    }
    if (m_context.interaction.intelligentSelecting()) {
        handleIntelligentSelectionRelease(virtualPosition);
        return;
    }

    if (!m_context.interaction.dragging()) {
        return;
    }
    finishSelectionDrag(overlay, localPosition, virtualPosition);
}

void ScreenshotOverlayInputHandler::handleIntelligentSelectionRelease(
    const QPointF& virtualPosition) {
    if (!m_context.intelligentSelection.pressActive()) {
        return;
    }

    const QRectF pressSelection = m_context.intelligentSelection.takePressSelection();
    if (pressSelection.isValid() && !pressSelection.isEmpty() &&
        pressSelection.contains(virtualPosition)) {
        m_context.selection.setSelectionRect(pressSelection);
        confirmSelection();
        return;
    }

    requestIntelligentSelectionHitTest(virtualPosition);
}

void ScreenshotOverlayInputHandler::finishSelectionDrag(ScreenshotOverlayWindow* overlay,
                                                        const QPointF& localPosition,
                                                        const QPointF& virtualPosition) {
    if (m_keepSelectionAspectRatioShortcut && m_context.interaction.dragging()) {
        m_aspectShortcutUsedForSelectionDrag = true;
    }
    m_lastMoveDragPosition = virtualPosition;
    const QRectF dragged = selectionRectForDrag(m_context.interaction.dragMode(), virtualPosition);
    applyDragRect(dragged);
    m_context.interaction.finishDrag();
    finishTransientDrag();
    const bool resumingScrollingCapture = m_scrollingResize.has_value();
    const quint64 sessionId = m_context.captureState.sessionId;
    confirmSelection();
    if (!canPresentSelection(sessionId))
        return;
    if (m_context.interaction.manualSelecting()) {
        m_context.actions.updateOverlayState();
    }
    if (!resumingScrollingCapture && !m_context.interaction.manualSelecting()) {
        m_context.actions.showSelectionToolbar();
        m_context.actions.setOverlayCursor(
            overlay, dragModeForVirtualPosition(virtualPosition, m_context.interaction.editing()));
    }
    m_context.actions.updateColorPickerForOverlay(overlay, localPosition);
}

bool ScreenshotOverlayInputHandler::backTakesPriority(ScreenshotOverlayWindow* overlay,
                                                      const QPointF& local) const {
    if (m_externalDragActive || effectDragActive() || m_canvasColorSamplingArmed ||
        m_context.selection.regionOperationActive() || m_context.selection.constructionActive())
        return true;
    if (m_context.interaction.moveToolActive())
        return !overlay || !overlay->canvas() ||
               !overlay->canvas()->hasQuickSelectionTargetAt(local, Qt::RightButton);
    if (overlay && overlay->canvas() && QWidget::mouseGrabber() == overlay->canvas())
        return false;
    return m_context.interaction.editing() && m_context.selection.hasPixelSelection() &&
           !QRectF(m_context.selection.pixelSelection())
                .contains(virtualPositionForOverlay(overlay, local));
}

ScreenshotOverlayRightClickResult
ScreenshotOverlayInputHandler::handleRightClick(ScreenshotOverlayWindow* overlay,
                                                const QPointF& localPosition) {
    if (!acceptInput())
        return ScreenshotOverlayRightClickResult::Handled;
    if (m_externalDragActive)
        return ScreenshotOverlayRightClickResult::Handled;
    if (cancelEffectDrag())
        return ScreenshotOverlayRightClickResult::Handled;
    if (m_canvasColorSamplingArmed) {
        cancelCanvasColorSampling();
        return ScreenshotOverlayRightClickResult::Handled;
    }
    if (cancelRegionOperation()) {
        return ScreenshotOverlayRightClickResult::Handled;
    }
    const QPointF virtualPosition = virtualPositionForOverlay(overlay, localPosition);
    const ScreenshotActiveTool activeTool = m_context.interaction.activeTool();
    const bool reselectWithTool = !m_context.interaction.moveToolActive();
    if (reselectWithTool) {
        if (!m_context.interaction.editing() || !m_context.selection.hasPixelSelection() ||
            QRectF(m_context.selection.pixelSelection()).contains(virtualPosition)) {
            return recognitionTool(activeTool) ? ScreenshotOverlayRightClickResult::Handled
                                               : ScreenshotOverlayRightClickResult::Ignored;
        }
        // A canvas gesture keeps pointer ownership until it releases its grab.
        if (overlay != nullptr && overlay->canvas() != nullptr &&
            QWidget::mouseGrabber() == overlay->canvas()) {
            return ScreenshotOverlayRightClickResult::Ignored;
        }
    }
    if (!reselectWithTool && overlay != nullptr && overlay->canvas() != nullptr &&
        overlay->canvas()->hasQuickSelectionTargetAt(localPosition, Qt::RightButton)) {
        return ScreenshotOverlayRightClickResult::Ignored;
    }
    if (reselectWithTool) {
        if (!m_context.actions.activateTool(ScreenshotActiveTool::Move,
                                            ScreenshotToolActivationReason::Reselection)) {
            return ScreenshotOverlayRightClickResult::Handled;
        }
        m_toolBeforeReselection = activeTool;
    }

    const QPoint physicalPoint = physicalPositionForCanvasPoint(virtualPosition);
    if (m_context.interaction.preselectionActive(m_context.selection)) {
        return ScreenshotOverlayRightClickResult::CancelCapture;
    }

    if (m_scrollingResize) {
        resetTransientShortcuts();
        return ScreenshotOverlayRightClickResult::Handled;
    }
    if (m_context.interaction.manualSelecting() || m_context.interaction.movingSelection()) {
        resetTransientShortcuts();
        if (m_context.actions.reselectHistoricalScreenshot())
            return ScreenshotOverlayRightClickResult::ReselectingHistory;
        m_context.actions.returnToIntelligentSelection(physicalPoint);
        return ScreenshotOverlayRightClickResult::Handled;
    }

    return ScreenshotOverlayRightClickResult::Ignored;
}

void ScreenshotOverlayInputHandler::completeRightClickCancellation() {
    resetTransientShortcuts();
    m_context.actions.cancelCapture();
}

bool ScreenshotOverlayInputHandler::handleWheel(ScreenshotOverlayWindow* overlay,
                                                const QWheelEvent& event) {
    auto* canvas = overlay != nullptr ? overlay->canvas() : nullptr;
    if (canvas != m_angleWheelCanvas) {
        QObject::disconnect(m_angleTargetConnection);
        m_angleWheelSteps.reset();
        m_angleWheelCanvas = canvas;
        if (canvas != nullptr)
            m_angleTargetConnection =
                QObject::connect(canvas, &SnowCanvasWidget::angleAdjustmentTargetChanged,
                                 &m_regionPreviewTimer, [this]() { m_angleWheelSteps.reset(); });
    }
    const bool smartSelection =
        m_context.selection.regionType() == ScreenshotRegionType::Rectangle &&
        m_context.interaction.intelligentSelecting();
    const bool resizeSelection =
        m_context.interaction.moveToolActive() && m_context.interaction.canResizeSelection() &&
        !m_context.interaction.dragging() && m_context.selection.resizable() &&
        !m_context.selection.regionOperationActive() && m_context.selection.hasPixelSelection();
    if (!smartSelection || m_externalDragActive)
        m_selectionWheelSteps.reset();
    if (!resizeSelection || m_externalDragActive)
        m_selectionResizeWheelSteps.reset();
    if (!acceptInput()) {
        m_selectionWheelSteps.reset();
        m_selectionResizeWheelSteps.reset();
        return true;
    }
    if (m_externalDragActive)
        return true;
    if (m_context.interaction.scrollingCapture()) {
        return false;
    }
    if (recognitionTool(m_context.interaction.activeTool())) {
        return true;
    }
    if (resizeSelection) {
        m_angleWheelSteps.reset();
        const int steps = m_selectionResizeWheelSteps.consume(event);
        if (steps == 0)
            return true;

        const QRectF selection = m_context.selection.normalizedSelection();
        const qreal maximumInset = std::max<qreal>(
            0, std::floor((std::min(selection.width(), selection.height()) -
                           snow_shot::presentation::kScreenshotSelectionMinimumSize) /
                          2.0));
        qreal delta = std::max<qreal>(steps, -maximumInset);
        const QRectF bounds = m_context.geometry.canvasBounds();
        if (delta > 0 && !bounds.isNull()) {
            const qreal maximumOutset = std::floor(std::min(
                {selection.left() - bounds.left(), selection.top() - bounds.top(),
                 bounds.right() - selection.right(), bounds.bottom() - selection.bottom()}));
            delta = std::min(delta, std::max<qreal>(0, maximumOutset));
        }
        const int adjustment = static_cast<int>(delta);
        if (adjustment != 0) {
            // Move every edge by whole canvas units, keeping the center fixed without scaling.
            m_context.actions.adjustSelectionFromToolbar(-adjustment, -adjustment, adjustment,
                                                         adjustment);
        }
        return true;
    }
    if (overlay != nullptr && overlay->canvas() != nullptr &&
        snow_shot::presentation::angleWheelTarget(*overlay->canvas())) {
        if ((event.modifiers() & ~Qt::ShiftModifier) != Qt::NoModifier) {
            m_angleWheelSteps.reset();
            return false;
        }
        const int steps = m_angleWheelSteps.consume(event);
        if (steps != 0)
            static_cast<void>(overlay->canvas()->adjustAngleValue(
                steps * (event.modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1.0) *
                std::numbers::pi / 180.0));
        return true;
    }
    m_angleWheelSteps.reset();
    if (canvas != nullptr && canvas->hasMagnifierAdjustmentTarget())
        return canvas->adjustMagnifierFromWheel(event);
    const int deltaY =
        !event.pixelDelta().isNull() ? event.pixelDelta().y() : event.angleDelta().y();
    if (deltaY && canvas && m_context.interaction.activeTool() == ScreenshotActiveTool::Bracket &&
        canvas->canvasBracketStyle().symbolType != SnowCanvasSymbolType::Bracket)
        return event.modifiers() == Qt::NoModifier &&
               m_context.actions.stepStrokeWidth(deltaY > 0 ? 1 : -1);
    if (deltaY != 0 &&
        snow_shot::presentation::strokeWidthWheelTarget(m_context.interaction.activeTool())) {
        return m_context.actions.stepStrokeWidth(deltaY > 0 ? 1 : -1);
    }
    if (m_context.interaction.activeTool() == ScreenshotActiveTool::Select && deltaY != 0) {
        return m_context.actions.stepSelectionOpacity(deltaY > 0 ? 1 : -1);
    }
    if (m_context.interaction.activeTool() == ScreenshotActiveTool::Spotlight && deltaY != 0) {
        return m_context.actions.stepSpotlightOpacity(deltaY > 0 ? 1 : -1);
    }
    if ((m_context.interaction.activeTool() == ScreenshotActiveTool::RectangleFilter ||
         m_context.interaction.activeTool() == ScreenshotActiveTool::AutoFilter) &&
        deltaY != 0) {
        return m_context.actions.stepFilterIntensity(deltaY > 0 ? 1 : -1);
    }
    if ((m_context.interaction.activeTool() == ScreenshotActiveTool::BrushFilter ||
         m_context.interaction.activeTool() == ScreenshotActiveTool::BrushEraser) &&
        deltaY != 0) {
        return m_context.actions.stepBrushFilterStrokeWidth(deltaY > 0 ? 1 : -1);
    }
    if (m_context.interaction.activeTool() == ScreenshotActiveTool::Watermark && deltaY != 0) {
        return m_context.actions.stepWatermarkFontSize(deltaY > 0 ? 1 : -1);
    }

    if (!smartSelection) {
        return false;
    }

    const int steps = m_selectionWheelSteps.consume(event);
    if (steps == 0)
        return true;

    const QPointF virtualPosition = virtualPositionForOverlay(overlay, event.position());
    requestIntelligentSelectionHitTest(virtualPosition);
    setIntelligentSelectionIndex(m_context.intelligentSelection.index() + steps);

    m_context.actions.updateOverlayState();
    return true;
}

bool ScreenshotOverlayInputHandler::shouldBlockUnhandledKeyInput() const {
    return m_externalDragActive || recognitionTool(m_context.interaction.activeTool());
}

bool ScreenshotOverlayInputHandler::activateMoveEntireSelectionShortcut() {
    if (effectDragActive())
        return false;
    if (!(m_context.interaction.movingSelection() || m_context.interaction.modifyingSelection() ||
          m_context.interaction.manualSelecting()) ||
        !m_context.actions.localShortcutInputAllowed()) {
        return false;
    }

    if (m_context.interaction.manualSelecting() && !m_context.selection.hasPixelSelection() &&
        !(m_context.interaction.dragging() &&
          m_context.interaction.dragMode() == ScreenshotSelectionDragMode::Marquee)) {
        return false;
    }

    if (m_moveEntireSelectionShortcut)
        return true;
    m_moveEntireSelectionShortcut = true;
    if (m_context.interaction.dragging() && multiRegionEditing() && !regionOperationActive()) {
        m_context.selection.rebaseMoveDrag(m_lastMoveDragPosition, true);
        m_context.actions.updateOverlayState();
    } else if (m_context.interaction.dragging() &&
               m_context.interaction.dragMode() != ScreenshotSelectionDragMode::All &&
               (m_context.selection.hasPixelSelection() ||
                m_context.interaction.dragMode() != ScreenshotSelectionDragMode::Marquee)) {
        m_moveDragModeBeforeShortcut = m_context.interaction.dragMode();
        // Rebase immediately so the next pointer delta translates the
        // current resized rectangle instead of being discarded.
        rebaseSelectionDrag(m_lastMoveDragPosition);
        static_cast<void>(
            m_context.interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All));
    }
    return true;
}

bool ScreenshotOverlayInputHandler::activateKeepSelectionAspectRatioShortcut(
    bool cycleColorFormatIfUnused) {
    if (effectDragActive())
        return false;
    // The shortcut must arm in every state a constrained selection drag can
    // start from. Intelligent selection is the pre-selection state, where the
    // key is held in advance of the pointer drag.
    if (!(m_context.interaction.movingSelection() || m_context.interaction.modifyingSelection() ||
          m_context.interaction.manualSelecting() || m_context.interaction.editing() ||
          m_context.interaction.intelligentSelecting()) ||
        recognitionTool(m_context.interaction.activeTool()) ||
        !m_context.actions.localShortcutInputAllowed()) {
        return false;
    }

    if (m_keepSelectionAspectRatioShortcut) {
        return true;
    }
    m_aspectShortcutUsedForSelectionDrag = m_context.interaction.dragging();
    m_cycleColorFormatIfAspectShortcutUnused = cycleColorFormatIfUnused;
    if (m_context.interaction.dragging() &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::All &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::Marquee &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::None) {
        rebaseSelectionDrag(m_lastMoveDragPosition);
    }
    m_keepSelectionAspectRatioShortcut = true;
    return true;
}

bool ScreenshotOverlayInputHandler::canActivateSelectionAspectRatioSnapShortcut() const {
    if (effectDragActive() || m_externalDragActive ||
        (!m_scrollingResize &&
         m_context.selection.regionType() != ScreenshotRegionType::Rectangle) ||
        m_context.selection.regionOperationActive() ||
        recognitionTool(m_context.interaction.activeTool()) ||
        !m_context.actions.localShortcutInputAllowed()) {
        return false;
    }
    if (!m_context.interaction.dragging()) {
        // Smart framing and manual selection can both precede a marquee. Accept the
        // held shortcut now so the drag consumes it when usable geometry exists.
        return m_context.interaction.selecting() ||
               (m_context.interaction.canResizeSelection() && m_context.selection.resizable() &&
                m_context.selection.aspectRatioLocked());
    }
    const auto dragMode = m_context.interaction.dragMode();
    return dragMode != ScreenshotSelectionDragMode::None &&
           dragMode != ScreenshotSelectionDragMode::All &&
           (m_scrollingResize || dragMode == ScreenshotSelectionDragMode::Marquee ||
            m_context.selection.resizable());
}

bool ScreenshotOverlayInputHandler::activateSelectionAspectRatioSnapShortcut() {
    if (!canActivateSelectionAspectRatioSnapShortcut()) {
        return false;
    }
    if (m_selectionAspectRatioSnapShortcut != AspectRatioSnapShortcutState::Released) {
        return true;
    }
    if (m_scrollingResize ? m_scrollingResize->aspectRatio > 0
                          : m_context.selection.aspectRatioLocked()) {
        m_selectionAspectRatioSnapShortcut = AspectRatioSnapShortcutState::Unlocking;
        m_snappedDuringSelectionDrag = false;
        if (m_scrollingResize) {
            m_scrollingResize->aspectRatio = 0;
        } else {
            static_cast<void>(m_context.selection.setAspectRatioLockEnabled(
                false, snow_shot::presentation::kScreenshotSelectionMinimumSize));
            m_context.actions.persistSelectionAspectRatioPreference(
                ScreenshotSelectionAspectRatioPreset::Free, false);
        }
        if (m_context.interaction.dragging()) {
            if (m_context.interaction.dragMode() == ScreenshotSelectionDragMode::Marquee &&
                m_context.selection.hasPixelSelection()) {
                // Continue from the snapped rectangle rather than recreating the raw marquee.
                const bool right = m_lastMoveDragPosition.x() >= m_marqueeAnchor.x();
                const bool bottom = m_lastMoveDragPosition.y() >= m_marqueeAnchor.y();
                const auto corner = right ? (bottom ? ScreenshotSelectionDragMode::BottomRight
                                                    : ScreenshotSelectionDragMode::TopRight)
                                          : (bottom ? ScreenshotSelectionDragMode::BottomLeft
                                                    : ScreenshotSelectionDragMode::TopLeft);
                static_cast<void>(m_context.interaction.enterSelectionDrag(corner));
            }
            rebaseSelectionDrag(m_lastMoveDragPosition);
            m_context.actions.updateColorPickerForSelectionDrag(m_lastMoveDragPosition);
        }
        m_context.actions.updateOverlayState();
        return true;
    }
    m_selectionAspectRatioSnapShortcut = AspectRatioSnapShortcutState::Snapping;
    if (!m_context.interaction.dragging()) {
        return true;
    }
    updateSelectionDrag(m_lastMoveDragPosition);
    // Snap is an explicit command; commit its geometry and queued drag sample together.
    if (m_context.actions.requestSelectionDragPresentation)
        m_context.actions.updateOverlayState();
    return true;
}

bool ScreenshotOverlayInputHandler::releaseSelectionAspectRatioSnapShortcut() {
    if (m_selectionAspectRatioSnapShortcut == AspectRatioSnapShortcutState::Released) {
        return false;
    }
    m_selectionAspectRatioSnapShortcut = AspectRatioSnapShortcutState::Released;
    return true;
}

void ScreenshotOverlayInputHandler::cancelSelectionAspectRatioSnapShortcut() {
    static_cast<void>(releaseSelectionAspectRatioSnapShortcut());
}

bool ScreenshotOverlayInputHandler::releaseMoveEntireSelectionShortcut() {
    if (!m_moveEntireSelectionShortcut) {
        return false;
    }
    if (m_context.interaction.dragging() && multiRegionEditing() && !regionOperationActive()) {
        rebaseSelectionDrag(m_lastMoveDragPosition);
        m_context.actions.updateOverlayState();
    } else if (m_context.interaction.dragging() &&
               m_moveDragModeBeforeShortcut == ScreenshotSelectionDragMode::Marquee) {
        // Resume the original marquee from its translated fixed corner. The
        // visible rectangle remains unchanged at the modifier transition.
        static_cast<void>(
            m_context.interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee));
        m_context.selection.beginMoveDrag(m_marqueeAnchor);
    } else if (m_context.interaction.dragging() &&
               m_moveDragModeBeforeShortcut != ScreenshotSelectionDragMode::None) {
        // Space is a temporary movement modifier. Resume the original edge
        // resize mode from the current pointer position so releasing it does
        // not leave the gesture translating the whole selection.
        static_cast<void>(m_context.interaction.enterSelectionDrag(m_moveDragModeBeforeShortcut));
        rebaseSelectionDrag(m_lastMoveDragPosition);
    }
    m_moveEntireSelectionShortcut = false;
    m_moveDragModeBeforeShortcut = ScreenshotSelectionDragMode::None;
    return true;
}

void ScreenshotOverlayInputHandler::cancelKeepSelectionAspectRatioShortcut() {
    m_cycleColorFormatIfAspectShortcutUnused = false;
    static_cast<void>(releaseKeepSelectionAspectRatioShortcut());
}

bool ScreenshotOverlayInputHandler::releaseKeepSelectionAspectRatioShortcut() {
    if (!m_keepSelectionAspectRatioShortcut) {
        return false;
    }
    if (m_context.interaction.dragging()) {
        m_aspectShortcutUsedForSelectionDrag = true;
    }
    if (m_context.interaction.dragging() &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::All &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::Marquee &&
        m_context.interaction.dragMode() != ScreenshotSelectionDragMode::None) {
        m_aspectShortcutUsedForSelectionDrag = true;
        rebaseSelectionDrag(m_lastMoveDragPosition);
    }
    const bool cycleColorFormat =
        m_cycleColorFormatIfAspectShortcutUnused && !m_aspectShortcutUsedForSelectionDrag;
    m_keepSelectionAspectRatioShortcut = false;
    m_aspectShortcutUsedForSelectionDrag = false;
    m_cycleColorFormatIfAspectShortcutUnused = false;
    if (cycleColorFormat) {
        static_cast<void>(m_context.actions.cycleColorPickerFormat());
    }
    return true;
}

bool ScreenshotOverlayInputHandler::toggleIntelligentSelectionTargetShortcut() {
    if (m_context.selection.regionType() != ScreenshotRegionType::Rectangle ||
        !m_context.interaction.intelligentSelecting() ||
        !m_context.intelligentSelection.toggleSelectionTarget()) {
        return false;
    }

    m_selectionWheelSteps.reset();
    m_angleWheelSteps.reset();
    m_context.intelligentSelection.clearPress();
    if (m_context.intelligentSelection.hasCurrentSelection()) {
        m_context.selection.setSelectionRect(m_context.intelligentSelection.currentSelection());
    } else {
        m_context.selection.setSelectionRect({});
    }
    m_context.actions.requestUiSelectorHitTest(m_context.geometry.physicalPositionForLogicalPoint(
        m_context.displaySession, m_context.displaySession.logicalCursorPosition()));
    m_context.actions.updateOverlayState();
    return true;
}

void ScreenshotOverlayInputHandler::requestIntelligentSelectionHitTest(
    const QPointF& virtualPosition) {
    if (m_context.selection.regionType() != ScreenshotRegionType::Rectangle)
        return;
    const QPoint point = physicalPositionForCanvasPoint(virtualPosition);
    if (m_context.actions.requestUiSelectorHitTestOnDisplay) {
        const auto* display =
            m_context.geometry.displayForCanvasPoint(m_context.displaySession, virtualPosition);
        m_context.actions.requestUiSelectorHitTestOnDisplay(point,
                                                            display ? display->nativeDisplayId : 0);
    } else {
        m_context.actions.requestUiSelectorHitTest(point);
    }
}

void ScreenshotOverlayInputHandler::setIntelligentSelectionIndex(int index) {
    if (!m_context.intelligentSelection.selectIndex(index)) {
        m_context.selection.setSelectionRect({});
        return;
    }

    m_context.selection.setSelectionRect(m_context.intelligentSelection.currentSelection());
}

bool ScreenshotOverlayInputHandler::canSelectCurrentScreen() const {
    return !m_externalDragActive && !m_context.interaction.dragging() && !regionOperationActive() &&
           m_context.actions.localShortcutInputAllowed() &&
           m_context.interaction.moveToolActive() &&
           (m_context.interaction.selecting() || m_context.interaction.movingSelection());
}

bool ScreenshotOverlayInputHandler::selectCurrentScreen() {
    if (!canSelectCurrentScreen() || !acceptInput())
        return false;
    const auto* display = m_context.geometry.displayForLogicalPoint(
        m_context.displaySession, m_context.actions.currentLogicalCursorPosition());
    if (display == nullptr)
        return false;
    const QRectF screen = ScreenshotGeometryMapper::displayCanvasRect(*display);
    if (screen.isEmpty())
        return false;

    const QRectF allScreens = m_context.geometry.canvasBounds();
    const QRectF selected(m_context.selection.pixelSelection());
    // Smart-selection previews still select their current display on the first press.
    // Once confirmed, expand a whole display to the desktop and keep it selected.
    const bool expandToAllScreens = m_context.interaction.movingSelection() &&
                                    m_context.selection.resizable() &&
                                    (selected == screen || selected == allScreens);

    resetTransientShortcuts();
    // Replacing the region confirms the action that opened this capture, just
    // like a mouse selection or restoring a previous region. Only an explicit
    // toolbar command may supersede that pending action.
    m_context.actions.prepareSelection(ScreenshotSelectionIntent::PreserveLaunchAction);
    m_context.selection.setSelectionRect(expandToAllScreens ? allScreens : screen);
    // A full-screen replacement must retain the target's exact extent, even
    // when the preceding selection used a remembered aspect ratio preset.
    m_context.selection.clearAspectRatioPresetForReplacement();
    m_context.intelligentSelection.clearTransientState();
    confirmSelection();
    return true;
}

bool ScreenshotOverlayInputHandler::canPrepareSelectionForToolbarShortcut() const {
    return m_context.interaction.selecting() && !m_externalDragActive &&
           !m_context.selection.constructionActive() && !regionOperationActive() &&
           m_context.selection.hasPixelSelection();
}

bool ScreenshotOverlayInputHandler::activateToolbarShortcutForSelection(
    const std::function<bool()>& activate) {
    if (!activate || !canPrepareSelectionForToolbarShortcut()) {
        return false;
    }
    const bool consumeRelease =
        m_context.interaction.dragging() || m_context.intelligentSelection.pressActive();
    m_context.interaction.finishDrag();
    // The requested command supersedes the tool being resized. Do not restore
    // that tool from resetTransientShortcuts() or from the later mouse release.
    m_toolBeforeSelectionResize.reset();
    discardReselectionTool();
    const bool resumeScrolling = std::exchange(m_scrollingResize, std::nullopt).has_value();
    resetTransientShortcuts();
    m_consumeRegionRelease = consumeRelease;
    m_context.actions.prepareSelection(ScreenshotSelectionIntent::SupersedeWithCommand);
    bool activated = false;
    confirmSelection([&] {
        if (resumeScrolling) {
            m_context.actions.resumeScrollingCapture();
        }
        activated = activate();
    });
    return activated;
}

void ScreenshotOverlayInputHandler::confirmSelection() {
    confirmSelection({});
}

void ScreenshotOverlayInputHandler::discardReselectionTool() {
    m_toolBeforeReselection.reset();
}

bool ScreenshotOverlayInputHandler::restorePreviousSelection(
    const ScreenshotSelectionParams& params) {
    if (multiRegionEditing() || regionOperationActive() ||
        !m_context.interaction.moveToolActive() || m_context.interaction.inactive() ||
        m_context.interaction.dragging() || m_context.interaction.scrollingCapture() ||
        m_externalDragActive) {
        return false;
    }
    const QRectF canvasBounds = m_context.geometry.canvasBounds();
    if (canvasBounds.isEmpty()) {
        return false;
    }
    const QRect bounds = ScreenshotHalfOpenRect::fromRectF(canvasBounds).toAlignedQRect();
    const auto restored = clampScreenshotSelectionParamsForRestore(params, bounds);
    if (!restored || !m_context.selection.applyParams(*restored, bounds)) {
        return false;
    }
    m_context.intelligentSelection.clearTransientState();
    if (confirmSelection({}))
        m_context.actions.showSelectionToolbar();
    return true;
}

bool ScreenshotOverlayInputHandler::canPresentSelection(quint64 sessionId) const {
    return m_context.captureState.sessionId == sessionId && !m_context.interaction.inactive() &&
           !m_context.captureState.presentationSuppressed;
}

bool ScreenshotOverlayInputHandler::confirmSelection(
    const std::function<void()>& beforePresentation) {
    if (m_context.interaction.dragging() || m_context.selection.constructionActive()) {
        return false;
    }
    if (m_context.selection.regionOperationActive()) {
        m_context.selection.commitRegionOperation();
        if (!m_context.selection.hasPixelSelection()) {
            m_context.actions.pauseIntelligentSelection();
            m_context.interaction.returnToSelectionMode(false);
            m_context.intelligentSelection.clearTransientState();
            m_context.actions.updateOverlayState();
            return false;
        }
        // Boolean region edits are exact replacements, even when their result
        // collapses to a single rectangle. Keep that operand authoritative
        // instead of reshaping it to the previously selected preset.
        m_context.selection.clearAspectRatioPresetForReplacement();
    }
    const bool scrollingResize = m_context.interaction.scrollingViewport.present();
    if (!scrollingResize)
        static_cast<void>(m_context.selection.finalizeAspectRatio(
            m_context.geometry.canvasBounds(),
            snow_shot::presentation::kScreenshotSelectionMinimumSize));
    const QRect selection = m_context.interaction.displayedPixels(m_context.selection);
    if (selection.width() < 1 || selection.height() < 1) {
        return false;
    }

    if (m_context.interaction.intelligentSelecting()) {
        m_context.actions.pauseIntelligentSelection();
    }
    cancelSelectionAspectRatioSnapShortcut();
    m_context.interaction.confirmSelection();
    m_selectionWheelSteps.reset();
    m_angleWheelSteps.reset();
    m_context.captureState.sessionState = ScreenshotSessionState::Editing;
    m_context.intelligentSelection.clearPress();
    const quint64 sessionId = m_context.captureState.sessionId;
    if (beforePresentation) {
        beforePresentation();
        // Export and recording commands can retire the capture synchronously.
        // Never show its toolbar again, or notify a replacement capture session.
        if (!canPresentSelection(sessionId))
            return false;
    }
    restoreToolAfterSelectionResize();
    if (std::exchange(m_scrollingResize, std::nullopt))
        m_context.actions.resumeScrollingCapture();
    restoreToolAfterReselection();
    if (m_context.captureState.sessionId != sessionId || m_context.interaction.inactive())
        return false;
    if (!scrollingResize)
        m_context.actions.selectionConfirmed();
    if (!canPresentSelection(sessionId))
        return false;
    m_context.actions.updateOverlayState();
    m_context.actions.showToolbar();
    return canPresentSelection(sessionId);
}

bool ScreenshotOverlayInputHandler::allowMouseCompletionBeforeSelection(
    ScreenshotOverlayWindow* overlay, const QPointF& position) const {
    return !m_externalDragActive && !m_canvasColorSamplingArmed && !customRegionInputActive() &&
           !m_consumeRegionRelease && !effectDragActive() &&
           effectHandleAt(overlay, position) == ScreenshotSelectionEffectHandle::None &&
           (m_context.interaction.selecting() || m_context.interaction.movingSelection());
}
void ScreenshotOverlayInputHandler::handleMouseCompletion(snow_shot::mouse::Action action,
                                                          ScreenshotOverlayWindow* overlay,
                                                          const QPointF& position) {
    using enum snow_shot::mouse::Action;
    if (!acceptInput())
        return;
    if (action == ShotCancel) {
        m_context.actions.cancelCapture();
        return;
    }
    if (effectDragActive() || m_externalDragActive || customRegionInputActive() ||
        m_consumeRegionRelease || m_canvasColorSamplingArmed)
        return;
    const bool smartPreview = m_context.interaction.intelligentSelecting();
    if (smartPreview) {
        if (!canPrepareSelectionForToolbarShortcut() ||
            !m_context.actions.localShortcutInputAllowed())
            return;
    } else if (!(m_context.interaction.movingSelection() || m_context.interaction.editing() ||
                 m_context.interaction.scrollingCapture()) ||
               !m_context.selection.hasPixelSelection()) {
        return;
    }
    QString actionId;
    switch (action) {
    case ShotCopy:
        actionId = QStringLiteral("copy_to_clipboard");
        break;
    case ShotSave:
        actionId = QStringLiteral("save_as_file");
        break;
    case ShotQuickSave:
        actionId = QStringLiteral("quick_save");
        break;
    case ShotPin:
        actionId = QStringLiteral("pin_to_screen");
        break;
    case ShotOcr:
        actionId = QStringLiteral("text_recognition");
        break;
    case ShotOcrCopy:
        actionId = QStringLiteral("text_recognition_copy");
        break;
    default:
        return;
    }
    const auto activate = [&] { return m_context.actions.activateScreenshotShortcut(actionId); };
    if (!smartPreview) {
        static_cast<void>(activate());
        return;
    }

    // The selector can still be resolving the window under the release point.
    const auto preview =
        ScreenshotHalfOpenRect::fromRectF(m_context.selection.normalizedSelection());
    if (!preview.contains(virtualPositionForOverlay(overlay, position)))
        return;

    if (m_context.actions.canActivateScreenshotShortcut(actionId)) {
        static_cast<void>(activateToolbarShortcutForSelection(activate));
    }
}

void ScreenshotOverlayInputHandler::updateGuideLines(ScreenshotOverlayWindow* overlay,
                                                     const QPointF& localPosition) const {
    m_context.actions.updateGuideLinesForOverlay(overlay, localPosition);
}

QPointF
ScreenshotOverlayInputHandler::virtualPositionForOverlay(const ScreenshotOverlayWindow* overlay,
                                                         const QPointF& localPosition) const {
    return m_context.geometry.canvasPositionForOverlayLocalPoint(m_context.displaySession, overlay,
                                                                 localPosition);
}

QPoint ScreenshotOverlayInputHandler::physicalPositionForCanvasPoint(const QPointF& point) const {
    return m_context.geometry.physicalPositionForCanvasPoint(m_context.displaySession, point);
}

ScreenshotSelectionDragMode
ScreenshotOverlayInputHandler::dragModeForVirtualPosition(const QPointF& virtualPosition,
                                                          bool borderOnly) const {
    if (m_context.selection.regionOperationActive())
        return ScreenshotSelectionDragMode::None;
    if (m_context.interaction.activeTool() != ScreenshotActiveTool::Move &&
        !snow_shot::storage::ScreenshotSettings().quickSelectionModification()) {
        return ScreenshotSelectionDragMode::None;
    }
    if (m_context.interaction.scrollingViewport.present())
        return screenshotSelectionDragModeForPoint(
            m_context.interaction.scrollingViewport.bounds(), virtualPosition, true,
            kSelectionEdgeTolerance, snow_shot::presentation::kScreenshotSelectionMinimumSize);
    if (multiRegionEditing())
        return !borderOnly &&
                       (m_context.selection.regionAt(virtualPosition) ||
                        (m_moveEntireSelectionShortcut &&
                         QRectF(m_context.selection.pixelSelection()).contains(virtualPosition)))
                   ? ScreenshotSelectionDragMode::All
                   : ScreenshotSelectionDragMode::None;
    if (!m_context.selection.rectangular()) {
        return !borderOnly && m_context.selection.pixelSelection().contains(
                                  QPoint(qFloor(virtualPosition.x()), qFloor(virtualPosition.y())))
                   ? ScreenshotSelectionDragMode::All
                   : ScreenshotSelectionDragMode::None;
    }
    if (!borderOnly && outsideClickRecreatesSelection()) {
        // Custom screenshot types use distant outside presses to begin a new region.
        // Keep their rectangular selections limited to the visible border handles.
        const QRectF outer = m_context.selection.normalizedSelection().adjusted(
            -kSelectionEdgeTolerance, -kSelectionEdgeTolerance, kSelectionEdgeTolerance,
            kSelectionEdgeTolerance);
        if (!outer.contains(virtualPosition))
            return ScreenshotSelectionDragMode::None;
    }
    return screenshotSelectionDragModeForPoint(
        m_context.selection.normalizedSelection(), virtualPosition, borderOnly,
        kSelectionEdgeTolerance, snow_shot::presentation::kScreenshotSelectionMinimumSize);
}

ScreenshotSelectionDragMode ScreenshotOverlayInputHandler::dragModeForPosition(
    const ScreenshotOverlayWindow* overlay, const QPointF& localPosition, bool borderOnly) const {
    return dragModeForVirtualPosition(virtualPositionForOverlay(overlay, localPosition),
                                      borderOnly);
}

bool ScreenshotOverlayInputHandler::outsideClickRecreatesSelection() const {
    return m_context.selection.hasPixelSelection() &&
           (m_context.selection.multiRegionEditing() ||
            m_context.selection.regionType() != ScreenshotRegionType::Rectangle ||
            !m_context.selection.resizable());
}

QRectF ScreenshotOverlayInputHandler::selectionRectForDrag(ScreenshotSelectionDragMode dragMode,
                                                           const QPointF& position) {
    const QRectF bounds = m_context.geometry.canvasBounds();
    constexpr qreal minimumSize = snow_shot::presentation::kScreenshotSelectionMinimumSize;
    if (dragMode == ScreenshotSelectionDragMode::All && multiRegionEditing()) {
        const auto candidate =
            m_context.selection.selectionRectForDrag(dragMode, position, bounds, minimumSize);
        const auto* display =
            m_context.geometry.displayForCanvasPoint(m_context.displaySession, position);
        if (!display)
            display = m_context.geometry.displayForCanvasRect(m_context.displaySession, candidate);
        const qreal scale =
            display ? ScreenshotGeometryMapper::canvasToLogicalScale(*display) : 1.0;
        return m_context.selection.snapIndividualRegionMove(
            candidate, bounds, scale, m_regionSnapCtrl && !m_moveEntireSelectionShortcut);
    }
    const auto drag = [&](qreal ratio = -1.0) {
        if (m_scrollingResize)
            return draggedScreenshotSelectionRect(
                dragMode, m_scrollingResize->origin, m_scrollingResize->pointer, position, bounds,
                minimumSize, ratio < 0 ? m_scrollingResize->aspectRatio : ratio);
        return m_context.selection.selectionRectForDrag(dragMode, position, bounds, minimumSize,
                                                        ratio);
    };
    if (dragMode == ScreenshotSelectionDragMode::All ||
        dragMode == ScreenshotSelectionDragMode::None)
        return drag();
    const bool resizingRectangle =
        m_scrollingResize ||
        (m_context.selection.regionType() == ScreenshotRegionType::Rectangle &&
         !m_context.selection.regionOperationActive() &&
         (dragMode == ScreenshotSelectionDragMode::Marquee || m_context.selection.resizable()));
    if (m_selectionAspectRatioSnapShortcut == AspectRatioSnapShortcutState::Snapping &&
        resizingRectangle) {
        const auto preset = screenshotSelectionClosestAspectRatioPreset(drag(0.0));
        if (preset != ScreenshotSelectionAspectRatioPreset::Free) {
            const qreal ratio = screenshotSelectionAspectRatioHeightOverWidth(preset);
            const QRectF snapped = drag(ratio);
            if (!snapped.isEmpty()) {
                m_snappedDuringSelectionDrag = true;
                if (m_scrollingResize)
                    m_scrollingResize->aspectRatio = ratio;
                else if (m_context.selection.setDraggedAspectRatioPreset(preset))
                    m_context.actions.persistSelectionAspectRatioPreference(preset, true);
                return snapped;
            }
        }
    }
    if (m_snappedDuringSelectionDrag && resizingRectangle)
        return m_scrollingResize ? drag()
                                 : drag(screenshotSelectionAspectRatioHeightOverWidth(
                                       m_context.selection.aspectRatioPreset()));
    if (m_keepSelectionAspectRatioShortcut &&
        (m_scrollingResize || dragMode == ScreenshotSelectionDragMode::Marquee ||
         !m_context.selection.moveOriginalSelection().isEmpty()))
        return drag(kEqualWidthHeightAspectRatio);
    return drag();
}

void ScreenshotOverlayInputHandler::finishTransientDrag() {
    if (!m_context.interaction.scrollingViewport.present())
        m_context.selection.finishMoveDrag();
    m_selectionAspectRatioSnapShortcut = AspectRatioSnapShortcutState::Released;
    m_moveDragModeBeforeShortcut = ScreenshotSelectionDragMode::None;
    m_marqueeAnchor = QPointF();
    m_lastMoveDragPosition = QPointF();
    m_snappedDuringSelectionDrag = false;
}

void ScreenshotOverlayInputHandler::restoreToolAfterSelectionResize() {
    if (!m_toolBeforeSelectionResize.has_value()) {
        return;
    }

    const ScreenshotActiveTool previousTool = *m_toolBeforeSelectionResize;
    m_toolBeforeSelectionResize.reset();
    if (!m_context.interaction.moveToolActive() ||
        !(m_context.interaction.movingSelection() || m_context.interaction.modifyingSelection())) {
        return;
    }
    if (!m_context.actions.activateTool(previousTool,
                                        ScreenshotToolActivationReason::SelectionResize)) {
        m_toolBeforeSelectionResize = previousTool;
    }
}

void ScreenshotOverlayInputHandler::restoreToolAfterReselection() {
    if (!m_toolBeforeReselection.has_value()) {
        return;
    }
    if (!m_context.interaction.moveToolActive()) {
        m_toolBeforeReselection.reset();
        return;
    }
    if (!m_context.interaction.movingSelection() || !m_context.selection.hasPixelSelection()) {
        return;
    }
    const ScreenshotActiveTool tool = *std::exchange(m_toolBeforeReselection, std::nullopt);
    static_cast<void>(
        m_context.actions.activateTool(tool, ScreenshotToolActivationReason::Reselection));
}

void ScreenshotOverlayInputHandler::restoreScrollingCaptureAfterFailedResize() {
    if (!m_scrollingResize) {
        return;
    }
    m_scrollingResize.reset();
    m_context.actions.resumeScrollingCapture();
}

void ScreenshotOverlayInputHandler::resetTransientShortcuts() {
    m_regionSnapCtrl = false;
    m_selectionWheelSteps.reset();
    m_selectionResizeWheelSteps.reset();
    m_angleWheelSteps.reset();
    static_cast<void>(cancelEffectDrag());
    leaveEffectEditors();
    cancelCanvasColorSampling();
    restoreToolAfterSelectionResize();
    restoreScrollingCaptureAfterFailedResize();
    m_moveEntireSelectionShortcut = false;
    m_keepSelectionAspectRatioShortcut = false;
    m_selectionAspectRatioSnapShortcut = AspectRatioSnapShortcutState::Released;
    m_aspectShortcutUsedForSelectionDrag = false;
    m_cycleColorFormatIfAspectShortcutUnused = false;
    finishTransientDrag();
    if (!m_context.selection.constructionActive()) {
        m_regionPoints.clear();
        m_freehandPressed = false;
        m_consumeRegionRelease = false;
    }
}

void ScreenshotOverlayInputHandler::discardScrollingResize() {
    if (!m_scrollingResize)
        return;
    m_context.interaction.cancelDrag();
    finishTransientDrag();
    m_scrollingResize.reset();
}

void ScreenshotOverlayInputHandler::endCaptureSession() {
    // Tool/scrolling restoration belongs to an interrupted gesture in a live capture.
    m_toolBeforeSelectionResize.reset();
    m_toolBeforeReselection.reset();
    discardScrollingResize();
    resetTransientShortcuts();
    m_regionPreviewTimer.stop();
    QVector<QPointF>().swap(m_regionPoints);
    m_freehandFilter.clear();
    m_freehandRawStart = 0;
    m_pendingRegionPointer = {};
    m_pendingRegionEdge = false;
    m_freehandPressed = false;
    m_consumeRegionRelease = false;
    m_consumeEffectRelease = false;
    m_externalDragActive = false;
    m_effectMouseGrab.clear();
    QObject::disconnect(m_angleTargetConnection);
    m_angleTargetConnection = {};
    m_angleWheelCanvas.clear();
}

bool ScreenshotOverlayInputHandler::canvasColorSamplingActive() const {
    return m_canvasColorSamplingArmed;
}

void ScreenshotOverlayInputHandler::armCanvasColorSampling() {
    m_canvasColorSamplingArmed = true;
}

void ScreenshotOverlayInputHandler::cancelCanvasColorSampling() {
    if (!m_canvasColorSamplingArmed) {
        return;
    }
    m_canvasColorSamplingArmed = false;
    m_context.actions.cancelCanvasColorSampling();
}

bool ScreenshotOverlayInputHandler::canActivateRegionOperationShortcut() const {
    return m_context.interaction.moveToolActive() && m_context.interaction.movingSelection() &&
           !selectionTransactionActive() && !m_canvasColorSamplingArmed &&
           !m_context.captureState.captureInProgress && m_context.selection.hasPixelSelection() &&
           m_context.actions.localShortcutInputAllowed() &&
           m_context.actions.regionOperationAvailable();
}

void ScreenshotOverlayInputHandler::beginRegionOperation(bool subtract) {
    if (m_context.interaction.scrollingViewport.present() || m_context.interaction.dragging() ||
        !m_context.selection.hasPixelSelection())
        return;
    resetTransientShortcuts();
    m_context.actions.pauseIntelligentSelection();
    m_context.selection.beginRegionOperation(
        subtract ? ScreenshotSelectionModel::RegionOperation::Subtract
                 : ScreenshotSelectionModel::RegionOperation::Add);
    m_context.interaction.returnToSelectionMode(false);
    m_context.intelligentSelection.clearHitPath();
    static_cast<void>(m_context.actions.returnToIntelligentSelection(
        m_context.geometry.physicalPositionForLogicalPoint(
            m_context.displaySession, m_context.displaySession.logicalCursorPosition())));
    m_context.actions.hideMainToolbar();
    m_context.actions.updateOverlayState();
}

bool ScreenshotOverlayInputHandler::regionOperationActive() const {
    return m_context.selection.regionOperationActive() || m_context.selection.constructionActive();
}

bool ScreenshotOverlayInputHandler::multiRegionEditing() const {
    return !m_context.interaction.scrollingViewport.present() &&
           m_context.selection.multiRegionEditing();
}

bool ScreenshotOverlayInputHandler::canDuplicateLatestRegion() const {
    return multiRegionEditing() && !m_context.interaction.inactive() &&
           !m_context.interaction.scrollingCapture() && m_context.interaction.moveToolActive() &&
           m_context.actions.localShortcutInputAllowed();
}

bool ScreenshotOverlayInputHandler::duplicateLatestRegion() {
    const QPoint physical = m_context.geometry.physicalPositionForLogicalPoint(
        m_context.displaySession, m_context.actions.currentLogicalCursorPosition());
    return duplicateLatestRegionAt(
        m_context.geometry.canvasPositionForPhysicalPoint(m_context.displaySession, physical));
}

bool ScreenshotOverlayInputHandler::duplicateLatestRegionAt(const QPointF& canvasPosition) {
    if (!canDuplicateLatestRegion())
        return false;
    // Consume the contextual command even when its current source/gesture cannot be copied.
    if (m_context.interaction.dragging() || m_context.intelligentSelection.pressActive() ||
        m_context.selection.constructionActive() || effectDragActive() || m_externalDragActive ||
        m_canvasColorSamplingArmed || !acceptInput())
        return true;
    if (!m_context.selection.duplicateLatestRegion(
            canvasPosition, m_context.geometry.canvasBounds().toAlignedRect()))
        return true;
    m_context.actions.pauseIntelligentSelection();
    m_context.intelligentSelection.clearTransientState();
    resetTransientShortcuts();
    if (confirmSelection({}))
        m_context.actions.showSelectionToolbar();
    return true;
}

bool ScreenshotOverlayInputHandler::cancelRegionOperation() {
    if (m_context.selection.constructionActive()) {
        m_regionPoints.clear();
        m_freehandPressed = false;
        m_context.selection.clearDraftRegion();
        if (!m_context.selection.regionOperationActive()) {
            m_context.selection.clearSelection();
            m_context.interaction.returnToSelectionMode(false);
            m_context.actions.updateOverlayState();
            return true;
        }
    }
    if (!m_context.selection.regionOperationActive())
        return false;
    resetTransientShortcuts();
    m_context.interaction.cancelDrag();
    m_context.selection.cancelRegionOperation();
    m_context.interaction.confirmSelection();
    m_context.captureState.sessionState = ScreenshotSessionState::Editing;
    m_context.actions.updateOverlayState();
    m_context.actions.showToolbar();
    return true;
}

bool ScreenshotOverlayInputHandler::customRegionInputActive() const {
    return !m_externalDragActive &&
           m_context.selection.regionType() != ScreenshotRegionType::Rectangle &&
           !m_context.interaction.modifyingSelection() &&
           (m_context.interaction.selecting() || m_context.selection.regionOperationActive());
}

void ScreenshotOverlayInputHandler::setRegionType(ScreenshotRegionType type) {
    if (m_context.interaction.scrollingViewport.present())
        return;
    static_cast<void>(cancelEffectDrag());
    if (type == m_context.selection.regionType())
        return;
    m_regionPreviewTimer.stop();
    const bool selecting =
        m_context.interaction.selecting() || m_context.selection.regionOperationActive();
    m_regionPoints.clear();
    m_freehandPressed = false;
    m_consumeRegionRelease = m_context.interaction.dragging();
    m_context.interaction.cancelDrag();
    m_context.selection.finishMoveDrag();
    if (selecting) {
        m_context.selection.clearDraftRegion();
        if (!m_context.selection.regionOperationActive())
            m_context.selection.clearSelection();
    }
    m_context.selection.setRegionType(type);
    setScreenshotRegionPreference(type);
    m_context.actions.pauseIntelligentSelection();
    m_context.intelligentSelection.clearTransientState();
    if (selecting) {
        m_context.interaction.returnToSelectionMode(false);
        static_cast<void>(m_context.actions.returnToIntelligentSelection(
            m_context.geometry.physicalPositionForLogicalPoint(
                m_context.displaySession, m_context.displaySession.logicalCursorPosition())));
    }
    m_context.actions.updateOverlayState();
}

bool ScreenshotOverlayInputHandler::cycleRegionType(bool reverse) {
    if (m_context.interaction.scrollingViewport.present() || m_externalDragActive ||
        !m_context.actions.localShortcutInputAllowed() ||
        !(m_context.interaction.selecting() || m_context.interaction.moveToolActive()))
        return false;
    setRegionType(
        ScreenshotRegionType((int(m_context.selection.regionType()) + (reverse ? 3 : 1)) % 4));
    return true;
}

bool ScreenshotOverlayInputHandler::removeRegionVertex() {
    if (!m_context.selection.constructionActive() || m_freehandPressed || m_regionPoints.isEmpty())
        return false;
    m_regionPoints.removeLast();
    updateRegionDraft(m_regionPoints.isEmpty() ? QPointF() : m_regionPoints.last(), false);
    return true;
}

void ScreenshotOverlayInputHandler::flushFreehandPoints(bool finish) {
    const auto points = m_freehandFilter.takePoints(finish);
    if (points.isEmpty())
        return;
    qreal scale = 1.0;
    m_context.displaySession.forEachActiveDisplay(
        [&](qsizetype, const CapturedDisplayModel& display) {
            if (display.canvasUsesPoints)
                scale = std::max(scale, display.backingScale);
        });
    for (const auto& point : points) {
        if (m_regionPoints.size() >= 65532)
            break;
        m_regionPoints.append(point);
        // Compact fixed windows so batch size cannot change the geometry or
        // make a delayed preview simplify an unbounded tail in one operation.
        if (m_regionPoints.size() - m_freehandRawStart >= 128) {
            const auto tail = simplifyScreenshotRegionPoints(m_regionPoints.mid(m_freehandRawStart),
                                                             0.125 / scale);
            m_regionPoints.resize(m_freehandRawStart);
            m_regionPoints.append(tail);
            m_freehandRawStart = m_regionPoints.size() - 1;
        }
    }
    // Reserve room for the release endpoint even when the stroke reaches its cap.
    if (finish && (m_regionPoints.isEmpty() || m_regionPoints.last() != points.last()))
        m_regionPoints.append(points.last());
}

void ScreenshotOverlayInputHandler::updateRegionDraft(const QPointF& pointer, bool includePointer) {
    m_regionPreviewTimer.stop();
    if (m_freehandPressed)
        flushFreehandPoints();
    auto vertices = m_regionPoints;
    if (includePointer && !vertices.isEmpty() && QLineF(vertices.last(), pointer).length() > 0.01)
        vertices.append(pointer);
    const auto type = m_context.selection.regionType();
    if (type == ScreenshotRegionType::Freehand && vertices.size() > 1 &&
        vertices.last() == vertices.first())
        vertices.removeLast();
    QPainterPath path;
    if (type == ScreenshotRegionType::Curve || type == ScreenshotRegionType::Freehand) {
        path = snowCanvasCatmullRomPath(vertices, vertices.size() >= 3);
    } else if (!vertices.isEmpty()) {
        path.moveTo(vertices.first());
        for (qsizetype i = 1; i < vertices.size(); ++i)
            path.lineTo(vertices[i]);
        if (vertices.size() >= 3)
            path.closeSubpath();
    }
    path.setFillRule(Qt::OddEvenFill);
    auto draft = ScreenshotRegionGeometry::fromPath(path, m_context.selection.regionType());
    m_context.selection.setDraftRegion(draft, m_context.selection.regionType() ==
                                                      ScreenshotRegionType::Freehand
                                                  ? QVector<QPointF>()
                                                  : m_regionPoints);
    m_context.actions.updateOverlayState();
}

bool ScreenshotOverlayInputHandler::finishRegionDraft() {
    if (m_regionPoints.size() < 3)
        return false;
    if (m_context.selection.regionType() == ScreenshotRegionType::Freehand) {
        qreal scale = 1.0;
        m_context.displaySession.forEachActiveDisplay(
            [&](qsizetype, const CapturedDisplayModel& display) {
                if (display.canvasUsesPoints)
                    scale = std::max(scale, display.backingScale);
            });
        m_regionPoints = simplifyScreenshotRegionPoints(m_regionPoints, 0.125 / scale);
        if (m_regionPoints.size() < 3)
            return false;
    }
    updateRegionDraft(m_regionPoints.last(), false);
    // A line (including collinear clicks) has no filled area.
    if (m_context.selection.draftPath().simplified().isEmpty())
        return false;
    m_context.selection.commitDraftRegion(m_context.geometry.canvasBounds().toAlignedRect());
    m_regionPoints.clear();
    m_context.interaction.finishDrag();
    if (!m_context.selection.hasPixelSelection()) {
        m_context.interaction.returnToSelectionMode(false);
        m_context.actions.updateOverlayState();
        return true;
    }
    confirmSelection();
    return true;
}

bool ScreenshotOverlayInputHandler::handleRegionDoubleClick(ScreenshotOverlayWindow* overlay,
                                                            const QPointF& position) {
    if (!customRegionInputActive())
        return false;
    m_consumeRegionRelease = true;
    if (m_context.selection.regionType() == ScreenshotRegionType::Freehand)
        return true;
    const auto point = virtualPositionForOverlay(overlay, position);
    if (m_regionPoints.isEmpty())
        m_regionPoints.append(point);
    else
        m_regionPoints.last() = point;
    static_cast<void>(finishRegionDraft());
    return true;
}
