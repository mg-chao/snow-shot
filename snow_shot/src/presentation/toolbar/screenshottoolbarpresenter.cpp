#include "snow_shot/presentation/screenshottoolbarpresenter.h"
#include "screenshottoolbarplacement.h"

#include "../capture/screenshotcaptureperfinstrumentation.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotselectiontoolbarwidget.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"

#include <QTimer>
#include <QPointer>

namespace {
constexpr int kSelectionToolbarGap = 4;

[[nodiscard]] bool hasValidSelection(const QRect& selection) {
    return selection.width() >= 1 && selection.height() >= 1;
}

void updateOcrAvailability(ScreenshotOverlayCoordinator& overlayCoordinator, bool available) {
    if (ScreenshotToolbarWindow* toolbar = overlayCoordinator.toolbar()) {
        toolbar->setRecognitionEnabled(available);
    }
}
} // namespace

ScreenshotToolbarPresenter::ScreenshotToolbarPresenter(
    ScreenshotOverlayCoordinator& overlayCoordinator, const ScreenshotGeometryMapper& geometry,
    const ScreenshotDisplaySession& displaySession)
    : m_overlayCoordinator(overlayCoordinator), m_geometry(geometry),
      m_displaySession(displaySession) {}

void ScreenshotToolbarPresenter::hideToolbar() {
    m_overlayCoordinator.hideToolbar();
}

void ScreenshotToolbarPresenter::hideMainToolbar() {
    ScreenshotToolbarWindow* toolbar = m_overlayCoordinator.toolbar();
    if (toolbar != nullptr) {
        toolbar->hide();
    }
}

void ScreenshotToolbarPresenter::showToolbar(const ScreenshotToolbarPresentationState& state) {
    m_overlayCoordinator.ensureToolbar();
    updateOcrAvailability(m_overlayCoordinator, state.ocrAvailable);
    updateSelectionToolbarState(state);
    moveToolbar(state);
    m_overlayCoordinator.showToolbar();
}

void ScreenshotToolbarPresenter::hideSelectionToolbar() {
    m_overlayCoordinator.hideSelectionToolbar();
}

void ScreenshotToolbarPresenter::showSelectionToolbar(
    const ScreenshotToolbarPresentationState& state) {
    updateOcrAvailability(m_overlayCoordinator, state.ocrAvailable);
    if (!hasValidSelection(state.selectionPixels) || state.inactive) {
        hideSelectionToolbar();
        return;
    }

    updateSelectionToolbarState(state);
}

void ScreenshotToolbarPresenter::repositionForContentChange(
    const ScreenshotToolbarPresentationState& state) {
    if (!state.selectionToolbarMode && !state.editing) {
        return;
    }

    ScreenshotToolbarWindow* toolbar = m_overlayCoordinator.toolbar();
    if (toolbar == nullptr || !toolbar->isVisible()) {
        return;
    }

    moveToolbar(state);
    if (state.selectionToolbarMode)
        moveSelectionToolbar(state);
}

void ScreenshotToolbarPresenter::updateSelectionToolbarState(
    const ScreenshotToolbarPresentationState& state, bool reposition) {
    if (auto* toolbar = m_overlayCoordinator.toolbar()) {
        if (auto* palette = toolbar->palette())
            palette->setScreenshotShortcutContext(state.shortcutContext);
        toolbar->setSelectionBackgroundOpacityState(state.backgroundOpacityPercent,
                                                    state.backgroundOpacityAvailable);
        toolbar->setSelectionBackgroundBlurPercent(state.backgroundBlurPercent);
        toolbar->setScreenshotRegionType(state.regionType);
        toolbar->setSelectionDisplayUnit(state.selectionDisplayUnit);
        const auto* display =
            m_geometry.displayForCanvasRect(m_displaySession, state.selectionPixels);
        toolbar->setLayoutCompactionState(state.layoutCompaction, state.layoutCompactionAvailable,
                                          display && display->canvasUsesPoints);
    }
    updateOcrAvailability(m_overlayCoordinator, state.ocrAvailable);
    if (m_overlayCoordinator.selectionToolbarHidden()) {
        return;
    }
    if (!state.selectionToolbarMode || !hasValidSelection(state.selectionPixels)) {
        m_overlayCoordinator.hideSelectionToolbar();
        return;
    }

    ScreenshotSelectionToolbarWidget* toolbarWidget = m_overlayCoordinator.selectionToolbar();
    if (toolbarWidget == nullptr) {
        return;
    }

    {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("toolbar.set_selection_state");
        const auto conversion = screenshotSelectionDisplayConversion(
            m_geometry, m_displaySession, state.selectionPixels, state.selectionDisplayUnit);
        toolbarWidget->setPointerInteractionEnabled(!state.selectionDragging);
        toolbarWidget->setSelectionEditCapabilities(state.selectionEditable,
                                                    state.selectionResizable);
        toolbarWidget->setCornerRadiusApplicable(state.cornerRadiusApplicable);
        toolbarWidget->setBorderType(state.borderType);
        toolbarWidget->setSelectionState(
            state.selectionPixels, state.aspectRatioLocked, state.cornerRadius, state.effectWidth,
            state.intelligentSelecting ? ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly
                                       : ScreenshotSelectionToolbarWidget::DisplayMode::Full,
            conversion.canvasUsesPoints, conversion.selection, state.aspectRatioPreset);
    }

    if (reposition) {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("toolbar.move_selection_toolbar");
        moveSelectionToolbar(state);
    }
    if (!toolbarWidget->isVisible()) {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("toolbar.show_selection_toolbar");
        m_overlayCoordinator.showSelectionToolbar();
    }
}

void ScreenshotToolbarPresenter::raiseToolbarForCanvasInteraction(
    const ScreenshotToolbarPresentationState& state) {
    ScreenshotToolbarWindow* toolbar = m_overlayCoordinator.toolbar();
    if (!state.editing || toolbar == nullptr || !toolbar->isVisible()) {
        return;
    }

    const QPointer<ScreenshotToolbarPresenter> lifetime(this);
    toolbar->raise();
    if (!lifetime)
        return;
    m_overlayCoordinator.raiseSelectionToolbar();
    if (!lifetime)
        return;
    QTimer::singleShot(0, this, [this]() {
        const QPointer<ScreenshotToolbarPresenter> lifetime(this);
        ScreenshotToolbarWindow* delayedToolbar = m_overlayCoordinator.toolbar();
        if (delayedToolbar != nullptr && delayedToolbar->isVisible()) {
            delayedToolbar->raise();
            if (!lifetime)
                return;
            m_overlayCoordinator.raiseSelectionToolbar();
        }
    });
}

void ScreenshotToolbarPresenter::moveToolbar(const ScreenshotToolbarPresentationState& state,
                                             PlacementMode mode) {
    ScreenshotToolbarWindow* toolbar = m_overlayCoordinator.toolbar();
    if (toolbar == nullptr) {
        return;
    }

    const QRect selection = state.selectionPixels;
    const CapturedDisplayModel* display = displayForCanvasPoint(state.selectionCanvas.center());
    if (display == nullptr) {
        display = displayForCanvasRect(selection);
    }

    ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display);
    const ScreenshotDisplayPlacementGeometry placementGeometry =
        ScreenshotGeometryMapper::displayPlacementGeometry(
            display, overlay != nullptr ? overlay->captureGeometry() : QRect());
    if (!placementGeometry.valid) {
        return;
    }

    const bool dragging = mode == PlacementMode::ScrollingDrag;
    toolbar->setPlacementContext(placementGeometry.screen, placementGeometry.logicalBounds,
                                 placementGeometry.physicalBounds, dragging);
    if (!dragging)
        toolbar->prepareForDisplay();

    const ScreenshotToolbarPlacementSnapshot toolbarGeometry = toolbar->placementSnapshot();
    if (!toolbarGeometry.bottom.isValid()) {
        return;
    }

    const ScreenshotAnchoredToolbarPlacement placement =
        snow_shot::presentation::screenshotToolbarPlacement(
            state, m_geometry, display, toolbarGeometry, placementGeometry.logicalBounds,
            kSelectionToolbarGap);

    if (mode == PlacementMode::Standard || (!dragging && toolbar->parentWidget() != overlay))
        m_overlayCoordinator.attachToolbarToOverlay(overlay);
    if (mode == PlacementMode::Standard ||
        toolbar->styleToolbarAboveMain() != placement.usesTopRightPlacement)
        toolbar->setStyleToolbarAboveMain(placement.usesTopRightPlacement);
    toolbar->resetPositionForSelection(placement.contentPosition);
}

void ScreenshotToolbarPresenter::moveSelectionToolbar(
    const ScreenshotToolbarPresentationState& state) {
    if (m_overlayCoordinator.selectionToolbarHidden()) {
        return;
    }
    ScreenshotSelectionToolbarWidget* toolbarWidget = m_overlayCoordinator.selectionToolbar();
    if (toolbarWidget == nullptr) {
        return;
    }

    const QRectF selection = state.selectionCanvas;
    if (!selection.isValid() || selection.isEmpty()) {
        return;
    }

    const QSize toolbarSize = toolbarWidget->contentSizeHint();
    const CapturedDisplayModel* display = displayForCanvasRect(selection);
    ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display);
    if (display == nullptr || overlay == nullptr) {
        m_overlayCoordinator.hideSelectionToolbar();
        return;
    }

    {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("toolbar.attach_to_overlay");
        m_overlayCoordinator.attachSelectionToolbarToOverlay(overlay);
    }
    const ScreenshotDisplayPlacementGeometry placementGeometry =
        ScreenshotGeometryMapper::displayPlacementGeometry(display, overlay->captureGeometry());
    if (!placementGeometry.valid) {
        m_overlayCoordinator.hideSelectionToolbar();
        return;
    }

    const QPoint logicalTopLeft = logicalPositionForCanvasPoint(*display, selection.topLeft());
    const QPoint logicalBottomRight =
        logicalPositionForCanvasPoint(*display, selection.bottomRight());
    const QPoint pos = ScreenshotGeometryMapper::selectionToolbarContentPosition(
        QRectF(logicalTopLeft, logicalBottomRight).normalized(), toolbarSize,
        placementGeometry.logicalBounds, kSelectionToolbarGap);

    const QPoint overlayOrigin = overlay->geometry().topLeft();
    toolbarWidget->moveContentTo(pos - overlayOrigin);
}

const CapturedDisplayModel*
ScreenshotToolbarPresenter::displayForCanvasPoint(const QPointF& point) const {
    return m_geometry.displayForCanvasPoint(m_displaySession, point);
}

const CapturedDisplayModel*
ScreenshotToolbarPresenter::displayForCanvasRect(const QRectF& rect) const {
    return m_geometry.displayForCanvasRect(m_displaySession, rect);
}

QPoint
ScreenshotToolbarPresenter::logicalPositionForCanvasPoint(const CapturedDisplayModel& display,
                                                          const QPointF& point) const {
    return m_geometry.logicalPositionForCanvasPoint(display, point).toPoint();
}
