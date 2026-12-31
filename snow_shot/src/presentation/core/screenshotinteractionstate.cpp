#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"

bool ScreenshotInteractionState::beginEffectDrag(EffectGesture gesture) {
    if (!movingSelection() || !moveToolActive() || dragging() || m_effectEditorsSuppressed ||
        gesture.handle == ScreenshotSelectionEffectHandle::None)
        return false;
    m_hoveredEffectHandle = gesture.handle;
    m_effectGesture = std::move(gesture);
    return true;
}

void ScreenshotInteractionState::finishEffectDrag() {
    m_effectGesture.reset();
}

bool ScreenshotInteractionState::cancelEffectDrag() {
    if (!m_effectGesture)
        return false;
    auto gesture = std::move(*m_effectGesture);
    m_effectGesture.reset();
    m_hoveredEffectHandle = ScreenshotSelectionEffectHandle::None;
    if (gesture.rollback)
        gesture.rollback();
    return true;
}

void ScreenshotInteractionState::resetEffectEditors() {
    m_selectionBackgroundPreviewVisible = false;
    m_selectionBackgroundPreviewOpacity.reset();
    m_selectionBackgroundPreviewBlur.reset();
    static_cast<void>(cancelEffectDrag());
    m_hoveredEffectHandle = ScreenshotSelectionEffectHandle::None;
}

void ScreenshotInteractionState::reset() {
    ++m_selectionModeRevision;
    resetEffectEditors();
    m_effectEditorsSuppressed = false;
    m_activeTool = ScreenshotActiveTool::Move;
    m_mode = ScreenshotCaptureMode::Inactive;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::beginCapture() {
    ++m_selectionModeRevision;
    resetEffectEditors();
    m_activeTool = ScreenshotActiveTool::Move;
    m_mode = ScreenshotCaptureMode::ManualSelecting;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::enterOverlayVisible(bool selectorReady) {
    ++m_selectionModeRevision;
    resetEffectEditors();
    m_activeTool = ScreenshotActiveTool::Move;
    m_mode = selectorReady ? ScreenshotCaptureMode::IntelligentSelecting
                           : ScreenshotCaptureMode::ManualSelecting;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::setMoveTool(bool hasSelection, bool selectorReady) {
    resetEffectEditors();
    m_activeTool = ScreenshotActiveTool::Move;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
    if (hasSelection) {
        m_mode = ScreenshotCaptureMode::MovingSelection;
        return;
    }
    ++m_selectionModeRevision;
    m_mode = selectorReady ? ScreenshotCaptureMode::IntelligentSelecting
                           : ScreenshotCaptureMode::ManualSelecting;
}

void ScreenshotInteractionState::setCanvasTool(ScreenshotActiveTool tool) {
    resetEffectEditors();
    m_activeTool = tool;
    m_mode = ScreenshotCaptureMode::Editing;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::setOcrTool() {
    setCanvasTool(ScreenshotActiveTool::Ocr);
}

void ScreenshotInteractionState::setTableTool() {
    setCanvasTool(ScreenshotActiveTool::Table);
}

void ScreenshotInteractionState::setQrTool() {
    setCanvasTool(ScreenshotActiveTool::Qr);
}

void ScreenshotInteractionState::confirmSelection() {
    if (dragging()) {
        return;
    }
    // Applying a preset or finishing a resize confirms geometry without changing tools.
    m_mode =
        moveToolActive() ? ScreenshotCaptureMode::MovingSelection : ScreenshotCaptureMode::Editing;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::enterScrollingCapture() {
    if (!scrollingCapture())
        ++m_selectionModeRevision;
    resetEffectEditors();
    m_activeTool = ScreenshotActiveTool::Move;
    m_mode = ScreenshotCaptureMode::ScrollingCapture;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::returnToSelectionMode(bool selectorReady) {
    ++m_selectionModeRevision;
    resetEffectEditors();
    m_activeTool = ScreenshotActiveTool::Move;
    m_mode = selectorReady ? ScreenshotCaptureMode::IntelligentSelecting
                           : ScreenshotCaptureMode::ManualSelecting;
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

bool ScreenshotInteractionState::enterSelectionDrag(ScreenshotSelectionDragMode dragMode) {
    if (scrollingCapture() || dragMode == ScreenshotSelectionDragMode::None)
        return false;
    resetEffectEditors();

    if (!m_dragging) {
        ++m_selectionModeRevision;
        m_marqueeGesture = dragMode == ScreenshotSelectionDragMode::Marquee;
    }
    // A selection is unconfirmed for the entire create/move/resize transaction.
    m_mode = ScreenshotCaptureMode::ManualSelecting;
    m_dragMode = dragMode;
    m_dragging = true;
    return true;
}

void ScreenshotInteractionState::finishDrag() {
    resetEffectEditors();
    m_dragMode = ScreenshotSelectionDragMode::None;
    m_dragging = false;
}

void ScreenshotInteractionState::cancelDrag() {
    finishDrag();
}

ScreenshotActiveTool ScreenshotInteractionState::activeTool() const {
    return m_activeTool;
}

ScreenshotCaptureMode ScreenshotInteractionState::mode() const {
    return m_mode;
}

ScreenshotSelectionDragMode ScreenshotInteractionState::dragMode() const {
    return m_dragMode;
}

bool ScreenshotInteractionState::dragging() const {
    return m_dragging || m_effectGesture.has_value();
}

bool ScreenshotInteractionState::inactive() const {
    return m_mode == ScreenshotCaptureMode::Inactive;
}

bool ScreenshotInteractionState::moveToolActive() const {
    return m_activeTool == ScreenshotActiveTool::Move;
}

bool ScreenshotInteractionState::intelligentSelecting() const {
    return m_mode == ScreenshotCaptureMode::IntelligentSelecting;
}

bool ScreenshotInteractionState::manualSelecting() const {
    return m_mode == ScreenshotCaptureMode::ManualSelecting;
}

bool ScreenshotInteractionState::marqueeSelecting() const {
    return manualSelecting() && (!m_dragging || m_dragMode == ScreenshotSelectionDragMode::Marquee);
}

bool ScreenshotInteractionState::modifyingSelection() const {
    return manualSelecting() && m_dragging && m_dragMode != ScreenshotSelectionDragMode::Marquee;
}

bool ScreenshotInteractionState::movingSelection() const {
    return m_mode == ScreenshotCaptureMode::MovingSelection;
}

bool ScreenshotInteractionState::editing() const {
    return m_mode == ScreenshotCaptureMode::Editing;
}

bool ScreenshotInteractionState::scrollingCapture() const {
    return m_mode == ScreenshotCaptureMode::ScrollingCapture;
}

bool ScreenshotInteractionState::usesRectangularViewport() const {
    return scrollingCapture() || isScreenshotRecognitionTool(m_activeTool);
}

ScreenshotSelectionViewport
ScreenshotInteractionState::selectionViewport(const ScreenshotSelectionModel& selection,
                                              std::optional<QRect> scrollingViewport) const {
    const auto canvas = selection.normalizedSelection();
    const auto pixels = scrollingViewport.value_or(screenshotPixelRectForSelection(canvas));
    return {pixels, usesRectangularViewport() ? QRectF(pixels) : canvas};
}

snow_shot::shortcuts::LocalShortcutContext
ScreenshotInteractionState::shortcutContext(bool multiRegionEditing, bool toolOptions) const {
    using Context = snow_shot::shortcuts::LocalShortcutContext;
    if (isScreenshotRecognitionTool(activeTool()))
        return Context::ScreenshotRecognition;
    if (moveToolActive() && multiRegionEditing)
        return Context::ScreenshotMultiRegion;
    if (selecting())
        return Context::ScreenshotSelection;
    if (moveToolActive())
        return Context::ScreenshotMoving;
    return {Context::ScreenshotEditing, toolOptions};
}

bool ScreenshotInteractionState::selecting() const {
    return intelligentSelecting() || manualSelecting();
}

bool ScreenshotInteractionState::preselectionActive(
    const ScreenshotSelectionModel& selection) const {
    if (!selecting() || m_dragging || selection.constructionActive() ||
        selection.regionOperationActive()) {
        return false;
    }
    return intelligentSelecting() || !selection.hasPixelSelection();
}

bool ScreenshotInteractionState::cursorMovementEnabled() const {
    // Cursor navigation belongs to the screenshot interaction, independently of the active tool
    // and its hint rows. Input ownership and physical cursor availability are guarded by callers.
    return selecting() || movingSelection() || editing();
}

bool ScreenshotInteractionState::guidesAvailable() const {
    return !inactive() && !usesRectangularViewport();
}

bool ScreenshotInteractionState::canEditSelectionProperties() const {
    return !inactive() && !usesRectangularViewport();
}

bool ScreenshotInteractionState::canResizeSelectionFromBorder() const {
    return movingSelection() || editing();
}

bool ScreenshotInteractionState::canResizeSelection() const {
    return canResizeSelectionFromBorder() && canEditSelectionProperties();
}

bool ScreenshotInteractionState::selectionHandlesVisible() const {
    return !usesRectangularViewport() && (!manualSelecting() || (m_dragging && !m_marqueeGesture));
}
