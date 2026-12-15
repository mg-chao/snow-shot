#include "snow_shot/presentation/screenshotpresentationservices.h"

#include "../capture/screenshotcaptureperfinstrumentation.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_shot/presentation/screenshotcolorpickercontroller.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotguidelinerendering.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotselectionlimits.h"
#include "snow_shot/presentation/screenshotpresentationframeclock.h"
#include "snow_shot/presentation/screenshotpresentationframescheduler.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotshortcuthints.h"
#include "snow_shot/presentation/screenshottoolbarpresenter.h"
#include "snow_shot/presentation/screenshottoolbarpresentationstatefactory.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QScreen>

#include <cmath>
#include <algorithm>
#include <utility>

namespace {
struct PresentationLifecycle {
    ScreenshotSessionState sessionState = ScreenshotSessionState::IdleCold;
    ScreenshotStartupContext::Phase startupPhase = ScreenshotStartupContext::Phase::Inactive;
    quint64 layoutGeneration = 0;
    quint64 displayRevision = 0;
    bool captureInProgress = false;
    bool suppressed = false;
    bool minimalMode = false;
    bool cursorAvailable = false;
    bool cursorVisible = false;
    bool operator==(const PresentationLifecycle&) const = default;
};
PresentationLifecycle presentationLifecycle(const ScreenshotPresentationServicesContext& context) {
    const auto& startup = context.displaySession.startup;
    return {context.captureState.sessionState,
            startup ? startup->phase : ScreenshotStartupContext::Phase::Inactive,
            startup ? startup->layoutGeneration : 0,
            context.overlayCoordinator.presentationRevision(),
            context.captureState.captureInProgress,
            context.captureState.presentationSuppressed,
            context.displaySession.minimalMode,
            context.displaySession.cursorAvailable,
            context.displaySession.cursorVisible};
}

ScreenshotSelectionViewport
selectionViewport(const ScreenshotPresentationServicesContext& context) {
    const auto scrolling =
        context.activeScrollingViewport ? context.activeScrollingViewport() : std::nullopt;
    return context.interaction.selectionViewport(context.selection, scrolling);
}

ScreenshotSelectionVisualState
selectionVisualState(const ScreenshotPresentationServicesContext& context, bool toolbarHovered,
                     const QRectF& selection) {
    if (context.interaction.usesRectangularViewport())
        return ScreenshotSelectionVisualState::rectangularViewport(selection);

    const bool regionOperation = context.selection.regionOperationActive();
    const bool shaped = regionOperation || context.selection.selectionRegion().rectCount() > 1;
    ScreenshotSelectionVisualState visualState;
    visualState.bounds =
        regionOperation
            ? QRectF(context.selection.confirmedRegion().boundingRect()).united(selection)
            : selection;
    visualState.present = visualState.bounds.isValid() && !visualState.bounds.isEmpty();
    visualState.handlesVisible = !context.interaction.intelligentSelecting() &&
                                 context.interaction.selectionHandlesVisible() &&
                                 context.selection.resizable();
    visualState.backgroundOpacityPercent =
        context.interaction.selectionBackgroundPreviewOpacity().value_or(
            context.selection.backgroundOpacityPercent());
    if (visualState.backgroundOpacityPercent > 0) {
        visualState.backgroundBlurPercent =
            context.interaction.selectionBackgroundPreviewBlur().value_or(
                context.selection.backgroundBlurPercent());
    }
    visualState.cornerRadius = context.selection.cornerRadius();
    visualState.borderType = context.selection.borderType();
    visualState.effectWidth = context.selection.effectWidth();
    visualState.effectColor = context.selection.effectColor();
    visualState.effectOffset = context.selection.effectOffset();
    visualState.toolbarHovered = toolbarHovered;
    visualState.effectEditorsVisible =
        context.interaction.movingSelection() && context.interaction.moveToolActive() &&
        context.selection.resizable() && context.selection.cornerRadiusApplicable() &&
        !toolbarHovered;
    visualState.hoveredEffectHandle = context.interaction.hoveredEffectHandle();
    if (context.interaction.effectGesture())
        visualState.activeEffectHandle = context.interaction.effectGesture()->handle;
    visualState.effectPreviewVisible =
        context.interaction.selectionBackgroundPreviewVisible() ||
        (visualState.effectEditorsVisible &&
         (visualState.hoveredEffectHandle == ScreenshotSelectionEffectHandle::Width ||
          visualState.activeEffectHandle == ScreenshotSelectionEffectHandle::Width));
    if (context.interaction.moveToolActive()) {
        visualState.highlightedRegion = context.selection.highlightedRegion();
        visualState.stationaryRegions = context.selection.stationaryRegionsDuringMove();
        visualState.snapGuides = context.selection.moveSnapGuides();
    }
    visualState.draftPath = context.selection.draftPath();
    visualState.draftVertices = context.selection.draftVertices();
    if (shaped) {
        const bool animatedMarquee = context.interaction.intelligentSelecting() &&
                                     regionOperation && !context.selection.constructionActive();
        // Prepare the authoritative target without replacing the last displayed frame's cache.
        visualState.region = context.selection.selectionRegion();
        visualState.confirmedRegion = context.selection.confirmedRegion();
        visualState.marquee = animatedMarquee ? selection : context.selection.pendingMarquee();
        visualState.subtracting = context.selection.regionOperation() ==
                                  ScreenshotSelectionModel::RegionOperation::Subtract;
        visualState.dangerColor =
            snow_shot::presentation::styles::generateThemeColorScheme().map.colorError;
        visualState.bounds = QRectF(visualState.region->boundingRect())
                                 .united(QRectF(visualState.confirmedRegion.boundingRect()))
                                 .united(visualState.marquee);
        visualState.present = !visualState.bounds.isEmpty();
        visualState.handlesVisible = false;
    }
    return visualState;
}
} // namespace

namespace {
struct PresentationSnapshot {
    ScreenshotToolbarPresentationState toolbar;
    ScreenshotSelectionVisualState visual;
    ScreenshotShortcutHintContext hints;
    PresentationLifecycle lifecycle;
    ScreenshotSelectionDragMode dragMode = ScreenshotSelectionDragMode::None;
    bool operator==(const PresentationSnapshot&) const = default;
};

enum class ColorPickerSource { None, Hover, SelectionDrag };

QColor guideCaptureColor(const CapturedDisplayModel& display, const QPoint& imagePoint,
                         bool cursorVisible) {
    if (!display.image.rect().contains(imagePoint)) {
        return {};
    }
    const auto cursor = screenshotDisplayCursor(display);
    const auto pixel = cursorVisible && cursor.fits(display.image)
                           ? cursor.sample(display.image, imagePoint)
                           : screenshotCapturePixelAt(display.image, imagePoint);
    return QColor(pixel.red, pixel.green, pixel.blue);
}
} // namespace

struct ScreenshotPresentationServices::State {
    QElapsedTimer clock;
    std::unique_ptr<ScreenshotPresentationFrameScheduler> scheduler;
    ScreenshotPresentationFrameClock frameClock;
    ScreenshotToolbarPresentationState toolbar;
    PresentationLifecycle lifecycle;
    ScreenshotSelectionVisualState visual;
    ScreenshotShortcutHintContext hints;
    ScreenshotSelectionDragMode dragMode = ScreenshotSelectionDragMode::None;
    std::optional<PresentationSnapshot> committed;
    ScreenshotShortcutHintMode hintMode = ScreenshotShortcutHintMode::Hidden;
    QPointer<ScreenshotOverlayWindow> pointerOwner;
    QPointer<ScreenshotOverlayWindow> selectionOwner;
    QPointer<ScreenshotOverlayWindow> hintOwner;
    QPointer<ScreenshotOverlayWindow> colorPickerOwner;
    QPointF colorPickerPosition;
    QRect colorPickerCaptureGeometry;
    quint64 colorPickerSessionId = 0;
    quint64 colorPickerLayoutGeneration = 0;
    ColorPickerSource colorPickerSource = ColorPickerSource::None;
    ScreenshotSelectionDragMode colorPickerDragMode = ScreenshotSelectionDragMode::None;
    QRectF selectionGlobal;
    QRectF displayedSelectionBounds;
    QPoint cursorPosition;
    QPointF pointerLocal;
    QRect pointerCaptureGeometry;
    quint64 sessionId = 0;
    qint64 lastFrameNs = 0;
    bool initialized = false;
    bool preferencesDirty = true;
    bool presentationDirty = false;
    bool semanticDirty = false;
    bool selectionDragDirty = false;
    bool selectionEffectsDirty = false;
    bool geometryDirty = false;
    bool pointerDirty = false;
    QPointer<QScreen> externalDragScreen;
    bool externalDragPending = false;
    bool pointerKnown = false;
    bool inFrame = false;
};

ScreenshotPresentationServices::ScreenshotPresentationServices(
    ScreenshotPresentationServicesContext context)
    : m_context(std::move(context)), m_state(std::make_unique<State>()),
      m_smartSelectionTransition([this](const QRectF&) { m_state->geometryDirty = true; }) {
    m_state->clock.start();
    m_state->scheduler = std::make_unique<ScreenshotPresentationFrameScheduler>(
        [this] { return nowNanoseconds(); },
        [this] {
            const qint64 now = nowNanoseconds();
            if (!m_state->externalDragPending && !m_state->semanticDirty &&
                !m_state->selectionDragDirty && !m_state->selectionEffectsDirty &&
                !m_state->geometryDirty && !m_state->pointerDirty &&
                m_state->colorPickerSource == ColorPickerSource::None &&
                !m_smartSelectionTransition.isRunning()) {
                m_state->scheduler->cancelDeadline();
                return;
            }
            if (m_state->frameClock.due(now))
                flushPendingFrame();
            else
                scheduleFrame();
        },
        m_context.frameSchedulerBackend);
    reloadConfiguredShortcuts();
}

ScreenshotPresentationServices::~ScreenshotPresentationServices() = default;

#ifdef SNOW_SHOT_BENCH_INTERNALS
const ScreenshotPresentationFrameScheduler&
ScreenshotPresentationServices::frameSchedulerForTesting() const {
    return *m_state->scheduler;
}
#endif

void ScreenshotPresentationServices::hideToolbar() {
    m_context.toolbarPresenter.hideToolbar();
}

void ScreenshotPresentationServices::hideMainToolbar() {
    m_context.toolbarPresenter.hideMainToolbar();
}

void ScreenshotPresentationServices::showToolbar() {
    if (m_context.captureState.presentationSuppressed)
        return;
    m_context.toolbarPresenter.showToolbar(toolbarPresentationState());
}

void ScreenshotPresentationServices::showSelectionToolbar() {
    if (m_context.captureState.presentationSuppressed)
        return;
    m_context.toolbarPresenter.showSelectionToolbar(toolbarPresentationState());
}

void ScreenshotPresentationServices::moveToolbar() {
    if (m_selectionMovementActive)
        return;
    m_context.toolbarPresenter.moveToolbar(toolbarPresentationState());
}

void ScreenshotPresentationServices::moveToolbarForScrollingSelection() {
    if (m_context.captureState.presentationSuppressed || !m_context.interaction.scrollingCapture())
        return;
    using PlacementMode = ScreenshotToolbarPresenter::PlacementMode;
    m_context.toolbarPresenter.moveToolbar(toolbarPresentationState(),
                                           m_selectionMovementActive
                                               ? PlacementMode::ScrollingDrag
                                               : PlacementMode::ScrollingDragFinished);
}

void ScreenshotPresentationServices::repositionToolbarForContentChange() {
    if (m_selectionMovementActive)
        return;
    m_context.toolbarPresenter.repositionForContentChange(toolbarPresentationState());
}

void ScreenshotPresentationServices::raiseToolbarForCanvasInteraction() {
    if (m_context.captureState.presentationSuppressed)
        return;
    m_context.toolbarPresenter.raiseToolbarForCanvasInteraction(toolbarPresentationState());
}

void ScreenshotPresentationServices::setSelectionToolbarHovered(bool hovered) {
    if (m_selectionToolbarHovered == hovered) {
        return;
    }

    m_selectionToolbarHovered = hovered;
    m_context.interaction.setEffectEditorsSuppressed(hovered);
    updateOverlayState();
}

void ScreenshotPresentationServices::setUiPreferences(const ScreenshotUiPreferences& preferences) {
    const auto normalized = preferences.normalized();
    if (m_uiPreferences == normalized && !m_state->preferencesDirty)
        return;
    m_uiPreferences = normalized;
    m_state->preferencesDirty = true;
    m_smartSelectionTransition.setAnimation(m_uiPreferences.selectionTransitionAnimation,
                                            nowNanoseconds() / 1000000);
    updateOverlayState();
}

void ScreenshotPresentationServices::setGuideLinesVisible(bool visible) {
    if (m_guideLinesVisible == visible) {
        return;
    }
    m_guideLinesVisible = visible;
    m_state->presentationDirty = true;
    updateOverlayState();
}

void ScreenshotPresentationServices::setQuickSelectionDisabledTools(
    const QSet<SnowCanvasTool>& tools) {
    if (m_context.quickSelectionDisabledTools == tools) {
        return;
    }
    m_context.quickSelectionDisabledTools = tools;
    updateOverlayState();
}

void ScreenshotPresentationServices::reloadConfiguredShortcuts() {
    if (!snow_shot::storage::ApplicationStorage::instance().isInitialized()) {
        m_configuredShortcuts.reset();
        return;
    }
    m_configuredShortcuts = snow_shot::storage::ScreenshotShortcutSettings().activeShortcuts();
    if (m_state->initialized)
        updateOverlayState();
}

void ScreenshotPresentationServices::setSelectionMovementActive(bool active) {
    if (m_selectionMovementActive == active)
        return;
    m_selectionMovementActive = active;
    m_state->presentationDirty = true;
    if (m_state->initialized)
        updateOverlayState();
}

qint64 ScreenshotPresentationServices::nowNanoseconds() const {
    return m_context.monotonicNanoseconds ? m_context.monotonicNanoseconds()
                                          : m_state->clock.nsecsElapsed();
}

void ScreenshotPresentationServices::resetPresentation() {
    m_selectionMovementActive = false;
    m_context.overlayCoordinator.updateSelectionGridGuide(nullptr, {}, Qt::transparent);
    m_state->scheduler->stop();
    m_state->frameClock.reset();
    discardColorPickerPresentation();
    (void)m_smartSelectionTransition.update({}, false, nowNanoseconds() / 1000000);
    m_state->toolbar = {};
    m_state->lifecycle = {};
    m_state->visual = {};
    m_state->hints = {};
    m_state->dragMode = ScreenshotSelectionDragMode::None;
    m_state->committed.reset();
    m_state->hintMode = ScreenshotShortcutHintMode::Hidden;
    m_state->pointerOwner.clear();
    m_state->selectionOwner.clear();
    m_state->hintOwner.clear();
    m_state->selectionGlobal = {};
    m_state->displayedSelectionBounds = {};
    m_state->cursorPosition = {};
    m_state->pointerLocal = {};
    m_state->pointerCaptureGeometry = {};
    m_state->sessionId = 0;
    m_state->lastFrameNs = 0;
    m_state->initialized = false;
    m_state->preferencesDirty = true;
    m_state->presentationDirty = false;
    m_state->semanticDirty = false;
    m_state->selectionDragDirty = false;
    m_state->selectionEffectsDirty = false;
    m_state->geometryDirty = false;
    m_state->pointerDirty = false;
    m_state->pointerKnown = false;
    m_state->externalDragPending = false;
    m_state->externalDragScreen.clear();
    // Keep inFrame intact when a semantic subscriber ends the capture reentrantly.
}

void ScreenshotPresentationServices::updateOverlayState() {
    switch (prepareOverlayState()) {
    case Preparation::Unchanged:
        if (!m_context.interaction.intelligentSelecting())
            flushPendingFrame();
        return;
    case Preparation::Frame:
        scheduleFrame();
        return;
    case Preparation::Immediate:
        flushPendingFrame();
        return;
    }
}

void ScreenshotPresentationServices::requestSelectionDragPresentation() {
    const QRectF selection = m_context.selection.normalizedSelection();
    const bool firstSelection = !m_state->toolbar.selectionCanvas.isValid() && selection.isValid();
    if (!m_state->initialized || m_state->sessionId != m_context.captureState.sessionId ||
        !m_context.interaction.manualSelecting() || !m_context.interaction.dragging() ||
        m_context.interaction.dragMode() == ScreenshotSelectionDragMode::None ||
        m_context.interaction.dragMode() != m_state->dragMode ||
        m_context.interaction.mode() != m_state->hints.captureMode || firstSelection ||
        presentationLifecycle(m_context) != m_state->lifecycle || m_state->preferencesDirty ||
        m_state->presentationDirty) {
        updateOverlayState();
        return;
    }
    m_state->selectionDragDirty = true;
    scheduleFrame();
}

void ScreenshotPresentationServices::requestSelectionEffectPresentation() {
    if (!m_state->initialized || m_state->sessionId != m_context.captureState.sessionId ||
        m_context.interaction.dragging() || m_context.interaction.inactive() ||
        m_context.interaction.intelligentSelecting() ||
        m_context.interaction.mode() != m_state->hints.captureMode ||
        m_context.interaction.dragMode() != m_state->dragMode ||
        presentationLifecycle(m_context) != m_state->lifecycle || m_state->preferencesDirty ||
        m_state->presentationDirty) {
        updateOverlayState();
        return;
    }
    m_state->selectionEffectsDirty = true;
    scheduleFrame();
}

ScreenshotPresentationServices::Preparation ScreenshotPresentationServices::prepareOverlayState() {
    m_state->selectionDragDirty = false;
    m_state->selectionEffectsDirty = false;
    const bool newSession =
        !m_state->initialized || m_state->sessionId != m_context.captureState.sessionId;
    if (newSession)
        resetPresentation();
    const auto lifecycle = presentationLifecycle(m_context);
    const bool lifecycleChanged = lifecycle != m_state->lifecycle;
    if (lifecycle.displayRevision != m_state->lifecycle.displayRevision)
        m_state->preferencesDirty = true;
    const bool topologyChanged =
        lifecycle.layoutGeneration != m_state->lifecycle.layoutGeneration ||
        (m_state->pointerOwner &&
         m_state->pointerCaptureGeometry != m_state->pointerOwner->captureGeometry());
    if (topologyChanged) {
        discardColorPickerPresentation();
        m_state->pointerOwner.clear();
        m_state->pointerKnown = false;
        m_state->presentationDirty = true;
    }
    const auto viewport = selectionViewport(m_context);
    const auto toolbar = toolbarPresentationState(viewport);
    const auto visual = selectionVisualState(m_context, m_selectionToolbarHovered, viewport.canvas);
    ScreenshotShortcutHintContext hints{m_context.interaction.activeTool(),
                                        m_context.interaction.mode(),
                                        m_context.quickSelectionDisabledTools};
    hints.configuredShortcuts = m_configuredShortcuts;
    hints.smartSelectionEnabled = m_context.intelligentSelection.smartSelectionEnabled();
    hints.multiRegionEditing = m_context.interaction.canEditSelectionProperties() &&
                               m_context.selection.multiRegionEditing();
    hints.regionOperationActive = m_context.selection.regionOperationActive();
    hints.regionConstructionActive = m_context.selection.constructionActive();
    const bool firstSelection =
        !m_state->toolbar.selectionCanvas.isValid() && toolbar.selectionCanvas.isValid();
    const bool modeChanged =
        !m_state->initialized || hints.captureMode != m_state->hints.captureMode;
    const auto dragMode = m_context.interaction.dragMode();
    const bool dragModeChanged = dragMode != m_state->dragMode;
    if (!newSession && toolbar == m_state->toolbar && visual == m_state->visual &&
        hints == m_state->hints && !dragModeChanged && !lifecycleChanged &&
        !m_state->preferencesDirty && !m_state->presentationDirty) {
        return Preparation::Unchanged;
    }
    if (lifecycle.suppressed || m_context.interaction.inactive() ||
        (m_context.interaction.dragging() && dragModeChanged) ||
        (m_state->colorPickerSource == ColorPickerSource::SelectionDrag &&
         !m_context.interaction.dragging()))
        discardColorPickerPresentation();
    m_state->lifecycle = lifecycle;
    m_state->toolbar = toolbar;
    m_state->visual = visual;
    m_state->hints = std::move(hints);
    m_state->dragMode = dragMode;
    m_state->hintMode = lifecycle.minimalMode
                            ? ScreenshotShortcutHintMode::Hidden
                            : screenshotShortcutHintModeForContext(m_state->hints);
    m_state->sessionId = m_context.captureState.sessionId;
    m_state->initialized = true;
    m_state->semanticDirty = true;
    // Reveal the first result and mode boundaries synchronously. Hover results share
    // the display frame boundary with pointer movement and animation sampling.
    return newSession || modeChanged || dragModeChanged || firstSelection || lifecycleChanged ||
                   !m_context.interaction.intelligentSelecting()
               ? Preparation::Immediate
               : Preparation::Frame;
}

void ScreenshotPresentationServices::updatePointerPresentation(ScreenshotOverlayWindow* overlay,
                                                               const QPointF& localPosition) {
    if (!overlay || !m_state->initialized || m_context.interaction.inactive())
        return;
    const QPoint position = overlay->captureGeometry().topLeft() +
                            QPoint(qFloor(localPosition.x()), qFloor(localPosition.y()));
    if (m_state->pointerKnown && m_state->pointerLocal == localPosition &&
        m_state->pointerOwner == overlay &&
        m_state->pointerCaptureGeometry == overlay->captureGeometry())
        return;
    m_state->pointerKnown = true;
    m_state->cursorPosition = position;
    m_state->pointerLocal = localPosition;
    m_state->pointerCaptureGeometry = overlay->captureGeometry();
    if (m_state->pointerOwner != overlay)
        m_state->pointerOwner = overlay;
    m_state->pointerDirty = true;
    scheduleFrame();
}

void ScreenshotPresentationServices::requestExternalDragFrame(QScreen* screen) {
    m_state->externalDragPending = true;
    m_state->externalDragScreen = screen;
    scheduleFrame();
}

void ScreenshotPresentationServices::scheduleFrame() {
    if (m_state->inFrame)
        return;
    QScreen* screen = m_state->externalDragScreen.data();
    if (!screen && m_state->pointerOwner)
        screen = m_state->pointerOwner->screen();
    if (!screen) {
        const auto* display = m_context.geometry.displayForCanvasRect(
            m_context.displaySession, m_state->toolbar.selectionCanvas);
        if (display)
            screen = display->screen;
    }
    const qreal rate = screen ? screen->refreshRate() : 60.0;
    m_state->frameClock.setRefreshRate(rate, m_state->lastFrameNs);
    m_state->scheduler->setDeadline(m_state->frameClock.nextFrameNanoseconds());
}

void ScreenshotPresentationServices::requestColorPickerPresentation(
    ScreenshotOverlayWindow* overlay, const QPointF& localPosition) {
    if (!overlay || !m_state->initialized || m_context.interaction.inactive() ||
        m_context.interaction.dragging() || m_context.captureState.presentationSuppressed)
        return;
    m_state->colorPickerOwner = overlay;
    m_state->colorPickerPosition = localPosition;
    m_state->colorPickerCaptureGeometry = overlay->captureGeometry();
    m_state->colorPickerSessionId = m_context.captureState.sessionId;
    m_state->colorPickerLayoutGeneration =
        m_context.displaySession.startup ? m_context.displaySession.startup->layoutGeneration : 0;
    m_state->colorPickerSource = ColorPickerSource::Hover;
    scheduleFrame();
}

void ScreenshotPresentationServices::requestSelectionDragColorPickerPresentation(
    const QPointF& canvasPosition) {
    if (!m_state->initialized || !m_context.interaction.manualSelecting() ||
        !m_context.interaction.dragging() ||
        m_context.interaction.dragMode() == ScreenshotSelectionDragMode::None ||
        m_context.captureState.presentationSuppressed)
        return;
    const auto dragMode = m_context.interaction.dragMode();
    const bool firstSample = m_state->colorPickerDragMode != dragMode;
    m_state->colorPickerOwner.clear();
    const bool guideSampleChanged = m_guideLinesVisible && m_uiPreferences.adaptiveGuideColors &&
                                    m_uiPreferences.cursorGuideLineColor.alpha() > 0 &&
                                    (firstSample || m_state->colorPickerPosition != canvasPosition);
    m_state->colorPickerPosition = canvasPosition;
    m_state->colorPickerSessionId = m_context.captureState.sessionId;
    m_state->colorPickerLayoutGeneration =
        m_context.displaySession.startup ? m_context.displaySession.startup->layoutGeneration : 0;
    m_state->colorPickerDragMode = dragMode;
    m_state->colorPickerSource = ColorPickerSource::SelectionDrag;
    if (firstSample) {
        flushColorPickerPresentation();
        if (!guideSampleChanged)
            return;
    }
    if (guideSampleChanged)
        m_state->pointerDirty = true;
    scheduleFrame();
}

void ScreenshotPresentationServices::discardColorPickerPresentation() {
    m_state->colorPickerSource = ColorPickerSource::None;
    m_state->colorPickerDragMode = ScreenshotSelectionDragMode::None;
    m_state->colorPickerOwner.clear();
}

void ScreenshotPresentationServices::flushColorPickerPresentation() {
    const auto source = std::exchange(m_state->colorPickerSource, ColorPickerSource::None);
    if (source == ColorPickerSource::None)
        return;
    const auto owner = m_state->colorPickerOwner;
    m_state->colorPickerOwner.clear();
    const quint64 layoutGeneration =
        m_context.displaySession.startup ? m_context.displaySession.startup->layoutGeneration : 0;
    if (m_state->colorPickerSessionId != m_context.captureState.sessionId ||
        m_state->colorPickerLayoutGeneration != layoutGeneration ||
        m_context.interaction.inactive() || m_context.captureState.presentationSuppressed)
        return;
    if (source == ColorPickerSource::SelectionDrag) {
        // Resolve the anchor against the latest model, including clipboard/format commands
        // that precede the scheduled geometry presentation.
        if (m_context.interaction.manualSelecting() && m_context.interaction.dragging() &&
            m_state->colorPickerDragMode == m_context.interaction.dragMode() &&
            m_context.presentSelectionDragColorPicker)
            m_context.presentSelectionDragColorPicker(m_state->colorPickerPosition);
        return;
    }
    // Raw pointer coordinates survive selection confirmation. Apply current picker
    // visibility and selection state at delivery; dragging owns a different sample anchor.
    if (owner && m_state->colorPickerCaptureGeometry == owner->captureGeometry() &&
        !m_context.interaction.dragging() && m_context.presentColorPicker)
        m_context.presentColorPicker(owner, m_state->colorPickerPosition);
}

void ScreenshotPresentationServices::flushPendingFrame() {
    if (m_state->inFrame || !m_state->initialized)
        return;
    if (m_state->sessionId != m_context.captureState.sessionId) {
        resetPresentation();
        return;
    }
    m_state->inFrame = true;
    if (std::exchange(m_state->externalDragPending, false)) {
        m_state->externalDragScreen.clear();
        if (m_context.sampleExternalDrag)
            m_context.sampleExternalDrag();
        if (!m_state->initialized || m_state->sessionId != m_context.captureState.sessionId) {
            m_state->inFrame = false;
            return;
        }
    }
    if (m_state->selectionDragDirty || m_state->selectionEffectsDirty ||
        m_state->hints.captureMode != m_context.interaction.mode() ||
        m_state->dragMode != m_context.interaction.dragMode() ||
        m_state->lifecycle != presentationLifecycle(m_context)) {
        (void)prepareOverlayState();
    }
    const qint64 now = nowNanoseconds();
    const PresentationSnapshot snapshot{m_state->toolbar, m_state->visual, m_state->hints,
                                        m_state->lifecycle, m_state->dragMode};
    const bool requested = std::exchange(m_state->semanticDirty, false);
    const bool notify = requested && (!m_state->committed || snapshot != *m_state->committed);
    const bool semantic =
        requested && (notify || m_state->preferencesDirty || m_state->presentationDirty);
    if (semantic)
        m_state->presentationDirty = false;
    const bool pointer = std::exchange(m_state->pointerDirty, false);
    if (semantic)
        m_state->committed = snapshot;
    if (semantic) {
        if (std::exchange(m_state->preferencesDirty, false)) {
            m_context.overlayCoordinator.setSelectionBorderColor(
                m_context.displaySession, m_uiPreferences.selectionBorderColor);
            m_context.overlayCoordinator.setSelectionMaskColor(m_context.displaySession,
                                                               m_uiPreferences.selectionMaskColor);
            m_context.overlayCoordinator.setColorPickerCenterGuideLineColor(
                m_uiPreferences.colorPickerCenterGuideLineColor,
                m_uiPreferences.adaptiveGuideColors);
        }
        if (!m_selectionMovementActive)
            m_context.toolbarPresenter.updateSelectionToolbarState(
                m_state->toolbar, !m_context.interaction.intelligentSelecting());
        (void)m_smartSelectionTransition.update(m_state->toolbar.selectionCanvas,
                                                m_context.interaction.intelligentSelecting(),
                                                now / 1000000);
    }
    (void)m_smartSelectionTransition.advance(now / 1000000);
    const bool geometry = std::exchange(m_state->geometryDirty, false);
    const QRectF selection = m_smartSelectionTransition.displayedSelection();
    const bool colorPicker = m_state->colorPickerSource != ColorPickerSource::None;
    if (semantic || geometry || pointer) {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("overlay.present_state");
        presentOverlayState(selection, semantic, geometry);
        if ((semantic || geometry) && m_context.interaction.intelligentSelecting() &&
            !m_selectionMovementActive) {
            auto toolbar = m_state->toolbar;
            toolbar.selectionCanvas = selection;
            m_context.toolbarPresenter.moveSelectionToolbar(toolbar);
        }
    }
    flushColorPickerPresentation();
    if (semantic || geometry || pointer || colorPicker) {
        m_state->lastFrameNs = now;
        m_state->frameClock.advancePast(now);
    }
    // Side effects observe committed semantic changes; animation and pointer frames
    // never restart recognition or rebuild external interaction state.
    if (notify)
        m_context.stateChanged();
    m_state->inFrame = false;
    // Synchronous presentation and semantic callbacks can span several display periods.
    // Skip those elapsed deadlines instead of immediately emitting a catch-up frame.
    m_state->frameClock.advancePast(nowNanoseconds());
    if (m_context.interaction.inactive()) {
        m_state->scheduler->stop();
    } else if (m_state->externalDragPending || m_state->semanticDirty ||
               m_state->selectionDragDirty || m_state->selectionEffectsDirty ||
               m_state->geometryDirty || m_state->pointerDirty ||
               m_state->colorPickerSource != ColorPickerSource::None ||
               m_smartSelectionTransition.isRunning()) {
        scheduleFrame();
    } else {
        // A one-shot wakeup has no idle polling cost. Keep its notifier registered
        // throughout this capture, and cancel only a superseded pending deadline.
        m_state->scheduler->cancelDeadline();
    }
}

void ScreenshotPresentationServices::presentOverlayState(const QRectF& selection,
                                                         bool semanticChanged,
                                                         bool geometryChanged) {
    const bool anchored = m_context.displaySession.anchoredCursorPosition().has_value();
    const QPoint cursorPosition = m_state->pointerKnown && !anchored
                                      ? m_state->cursorPosition
                                      : m_context.displaySession.logicalCursorPosition();
    if (!m_state->pointerKnown && !anchored) {
        m_state->cursorPosition = cursorPosition;
        m_state->pointerKnown = true;
    }
    ScreenshotOverlayWindow* cursorOwner =
        anchored ? m_context.displaySession.startupOverlay() : m_state->pointerOwner.data();
    const auto* cursorDisplay =
        m_context.geometry.displayForOverlay(m_context.displaySession, cursorOwner);
    if (!cursorDisplay) {
        cursorDisplay =
            m_context.geometry.displayForLogicalPoint(m_context.displaySession, cursorPosition);
        cursorOwner = m_context.displaySession.overlayForDisplay(cursorDisplay);
    }
    if (semanticChanged || geometryChanged) {
        ScreenshotSelectionVisualState visualState = m_state->visual;
        visualState.bounds = selection;
        if (m_context.interaction.intelligentSelecting() &&
            m_context.selection.regionOperationActive() &&
            !m_context.selection.constructionActive()) {
            visualState.region = m_context.selection.selectionRegionForMarquee(selection);
            visualState.marquee = selection;
            visualState.bounds = QRectF(visualState.region->boundingRect())
                                     .united(QRectF(visualState.confirmedRegion.boundingRect()))
                                     .united(selection);
        } else if (visualState.region) {
            visualState.bounds = m_state->visual.bounds;
        }
        visualState.present = visualState.bounds.isValid() && !visualState.bounds.isEmpty();
        m_state->displayedSelectionBounds = visualState.present ? visualState.bounds : QRectF();
        SNOW_SHOT_CAPTURE_PERF_SCOPE("overlay.canvas_state");
        m_context.overlayCoordinator.updateOverlayState(
            m_context.displaySession, visualState, m_context.interaction.intelligentSelecting(),
            m_context.interaction.marqueeSelecting(), m_context.interaction.dragging(),
            semanticChanged);
        presentSelectionGridGuide();
        m_state->selectionOwner.clear();
        m_state->selectionGlobal = {};
        if (selection.isValid() && !selection.isEmpty()) {
            const CapturedDisplayModel* display =
                m_context.geometry.displayForCanvasRect(m_context.displaySession, selection);
            m_state->selectionOwner = m_context.displaySession.overlayForDisplay(display);
            if (m_state->selectionOwner && display) {
                const QRectF displayCanvasRect =
                    ScreenshotGeometryMapper::displayCanvasRect(*display);
                const QRectF selectionOnDisplay = selection.intersected(displayCanvasRect);
                if (selectionOnDisplay.isValid() && !selectionOnDisplay.isEmpty()) {
                    m_state->selectionGlobal =
                        QRectF(m_context.geometry.logicalPositionForCanvasPoint(
                                   *display, selectionOnDisplay.topLeft()),
                               m_context.geometry.logicalPositionForCanvasPoint(
                                   *display, selectionOnDisplay.bottomRight()))
                            .normalized();
                }
            }
        }
    }
    const bool showAreaTypeHint = !m_context.displaySession.minimalMode &&
                                  m_uiPreferences.screenshotAreaTypeHintEnabled &&
                                  m_context.interaction.preselectionActive(m_context.selection);
    if (semanticChanged || geometryChanged || showAreaTypeHint) {
        m_context.displaySession.forEachOverlay([&](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay)
                overlay->setRegionTypeControlVisible(showAreaTypeHint && overlay == cursorOwner,
                                                     m_context.selection.regionType(),
                                                     m_state->selectionGlobal, cursorPosition);
        });
    }
    if (semanticChanged || m_guideLinesVisible || m_state->pointerOwner) {
        const QPointF localPosition =
            cursorOwner && cursorOwner == m_state->pointerOwner ? m_state->pointerLocal
            : cursorOwner ? QPointF(cursorOwner->canvasLocalPosition(cursorPosition))
                          : QPointF();
        presentGuideLines(cursorOwner, cursorDisplay, localPosition, anchored);
    }

    const auto& hintContext = m_state->hints;
    const auto hintMode = m_state->hintMode;
    ScreenshotOverlayWindow* hintOwner = nullptr;
    if (hintMode != ScreenshotShortcutHintMode::Hidden) {
        hintOwner = m_state->selectionOwner.data();
        if (hintOwner == nullptr)
            hintOwner = cursorOwner;
    }
    SNOW_SHOT_CAPTURE_PERF_SCOPE("overlay.shortcut_hints");
    if (semanticChanged || geometryChanged || hintOwner != m_state->hintOwner) {
        m_context.overlayCoordinator.updateShortcutHints(hintOwner, hintContext,
                                                         m_uiPreferences.shortcutHintOpacity,
                                                         m_state->selectionGlobal, cursorPosition);
        m_state->hintOwner = hintOwner;
    } else if (hintOwner) {
        m_context.overlayCoordinator.updateShortcutHintPointer(hintOwner, cursorPosition);
    }
}

void ScreenshotPresentationServices::updateOverlayCursors() const {
    const bool selecting =
        m_context.interaction.intelligentSelecting() || m_context.interaction.marqueeSelecting();
    m_context.overlayCoordinator.updateOverlayCursors(m_context.displaySession, selecting,
                                                      m_context.interaction.dragging());
}

void ScreenshotPresentationServices::presentSelectionGridGuide() const {
    const QRectF& bounds = m_state->displayedSelectionBounds;
    const QColor& color = m_uiPreferences.selectionGridGuideLineColor;
    ScreenshotOverlayWindow* owner = nullptr;
    if (m_guideLinesVisible && color.alpha() > 0 && !bounds.isEmpty() &&
        !m_context.interaction.inactive() && !m_context.captureState.presentationSuppressed) {
        const auto& session = m_context.displaySession;
        const auto* display = m_context.geometry.displayForCanvasRect(session, bounds);
        owner = session.overlayForDisplay(display);
        if (owner && !ScreenshotGeometryMapper::displayCanvasRect(*display).intersects(bounds)) {
            // A center in a monitor gap can assign the selection to a nearby display.
            // A wholly off-screen selection has no visible decoration.
            bool visible = false;
            session.forEachActiveOverlay([&](qsizetype, const CapturedDisplayModel& active,
                                             ScreenshotOverlayWindow*) {
                visible = visible ||
                          ScreenshotGeometryMapper::displayCanvasRect(active).intersects(bounds);
            });
            if (!visible) {
                owner = nullptr;
            }
        }
    }
    m_context.overlayCoordinator.updateSelectionGridGuide(owner, bounds, color);
}

void ScreenshotPresentationServices::presentGuideLines(ScreenshotOverlayWindow* owner,
                                                       const CapturedDisplayModel* display,
                                                       const QPointF& localPosition,
                                                       bool anchored) const {
    const bool visible = !m_context.interaction.inactive() && m_guideLinesVisible;
    QColor cursorColor = m_uiPreferences.cursorGuideLineColor;
    QColor selectionColor = m_uiPreferences.selectionCenterGuideLineColor;
    QColor monitorColor = m_uiPreferences.monitorCenterGuideLineColor;
    if (visible && m_uiPreferences.adaptiveGuideColors) {
        const auto& session = m_context.displaySession;
        const auto& geometry = m_context.geometry;
        if (cursorColor.alpha() > 0 && owner && display) {
            ScreenshotColorPickerSamplePoint sample;
            if (anchored && session.startupDisplay() == display) {
                sample = {display, session.startup->physicalPosition};
            } else {
                QPointF canvasPoint =
                    geometry.canvasPositionForOverlayLocalPoint(session, owner, localPosition);
                if (m_context.interaction.dragging()) {
                    const auto mode = m_context.interaction.dragMode();
                    if (m_state->colorPickerDragMode == mode &&
                        mode != ScreenshotSelectionDragMode::None) {
                        canvasPoint = m_state->colorPickerPosition;
                    }
                    canvasPoint = screenshotSelectionDragAnchor(
                                      m_context.selection.normalizedSelection(), mode, canvasPoint,
                                      snow_shot::presentation::kScreenshotSelectionMinimumSize)
                                      .value_or(canvasPoint);
                }
                sample = screenshotColorPickerSamplePoint(geometry, session, canvasPoint);
                if (sample.display == nullptr) {
#ifdef Q_OS_MACOS
                    sample.display = display;
#else
                    sample.display = geometry.displayForPhysicalPoint(session, sample.physical);
#endif
                }
            }
            if (sample.display) {
                const QImage& image = sample.display->image;
                if (!sample.display->physicalRect.isEmpty() && !image.isNull()) {
                    const QPoint clamped = screenshotClampedCaptureImagePoint(
                        image,
                        screenshotCaptureImagePoint(geometry, *sample.display, sample.physical));
                    cursorColor = adaptiveScreenshotGuideColor(
                        cursorColor,
                        guideCaptureColor(*sample.display, clamped, session.cursorVisible));
                }
            }
        }
        if (selectionColor.alpha() > 0 && !m_state->displayedSelectionBounds.isEmpty()) {
            const QPointF center = m_state->displayedSelectionBounds.center();
            if (const auto* source = geometry.displayForCanvasPoint(session, center)) {
                const QRectF bounds =
                    ScreenshotGeometryMapper::displayImageSourceCanvasRect(*source);
                const QPointF offset = center - bounds.topLeft();
                const QPoint imagePoint(
                    qFloor(offset.x() * source->image.width() / bounds.width()),
                    qFloor(offset.y() * source->image.height() / bounds.height()));
                selectionColor = adaptiveScreenshotGuideColor(
                    selectionColor, guideCaptureColor(*source, imagePoint, session.cursorVisible));
            }
        }
        if (monitorColor.alpha() > 0 && owner && display && !display->physicalRect.isEmpty()) {
            const QRect& physicalRect = display->physicalRect;
            const QPoint center = physicalRect.topLeft() +
                                  QPoint(physicalRect.width() / 2, physicalRect.height() / 2);
            monitorColor = adaptiveScreenshotGuideColor(
                monitorColor,
                guideCaptureColor(*display, screenshotCaptureImagePoint(geometry, *display, center),
                                  session.cursorVisible));
        }
    }
    m_context.overlayCoordinator.updateGuideLines(m_context.displaySession, owner, localPosition,
                                                  visible, cursorColor, monitorColor,
                                                  selectionColor);
}

ScreenshotColorPickerContext ScreenshotPresentationServices::colorPickerContext() const {
    ScreenshotColorPickerContext context;
    context.selectionDisplayUnit = m_uiPreferences.selectionDisplayUnit;
    context.active =
        !m_context.interaction.inactive() && !m_context.captureState.presentationSuppressed &&
        !m_context.captureState.captureInProgress && !m_context.interaction.scrollingCapture();
    context.moveToolActive = m_context.interaction.moveToolActive();
    context.intelligentSelecting = m_context.interaction.intelligentSelecting();
    context.manualSelecting = m_context.interaction.manualSelecting();
    context.movingSelection = m_context.interaction.movingSelection();
    context.dragging = m_context.interaction.dragging();
    context.selectionPixels = m_context.selection.pixelSelection();
    context.selectionCanvas = m_context.selection.normalizedSelection();
    context.dragMode = m_context.interaction.dragMode();
    return context;
}

ScreenshotToolbarPresentationState
ScreenshotPresentationServices::toolbarPresentationState() const {
    return toolbarPresentationState(selectionViewport(m_context));
}

ScreenshotToolbarPresentationState ScreenshotPresentationServices::toolbarPresentationState(
    const ScreenshotSelectionViewport& viewport) const {
    auto state = makeScreenshotToolbarPresentationState(m_context.interaction, m_context.selection,
                                                        viewport);
    state.selectionDisplayUnit = m_uiPreferences.selectionDisplayUnit;
    return state;
}
