#include "snow_shot/presentation/screenshotcolorpickercontroller.h"

#include "snow_shot/platform/physicalcursor.h"
#include "snow_shot/presentation/screenshotcolorpickerwindow.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotselectionlimits.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>

#include <algorithm>
#include <cmath>
#include <optional>

namespace {
constexpr int kSelectionVisibilityTolerance = 4;
} // namespace

ScreenshotColorPickerSamplePoint
screenshotColorPickerSamplePoint(const ScreenshotGeometryMapper& geometry,
                                 const ScreenshotDisplaySession& session,
                                 const QPointF& canvasPoint) {
    const auto* display = geometry.displayForCanvasPoint(session, canvasPoint);
    return {display, display ? geometry.physicalPositionForCanvasPoint(*display, canvasPoint)
                             : geometry.physicalPositionForCanvasPoint(session, canvasPoint)};
}

ScreenshotColorPickerController::ScreenshotColorPickerController(
    ScreenshotOverlayCoordinator& overlayCoordinator, const ScreenshotGeometryMapper& geometry,
    const ScreenshotDisplaySession& displaySession,
    const snow_shot::platform::PhysicalCursor& physicalCursor)
    : m_overlayCoordinator(overlayCoordinator), m_geometry(geometry),
      m_displaySession(displaySession), m_physicalCursor(physicalCursor) {}

void ScreenshotColorPickerController::reset() {
    m_overlay = nullptr;
    m_suppressed = false;
    m_sessionOverride.reset();
    clearKeyboardNudge();
    m_lastVisible = false;
}

void ScreenshotColorPickerController::hide() const {
    m_overlayCoordinator.hideColorPicker();
}

void ScreenshotColorPickerController::setSuppressed(bool suppressed) {
    if (m_suppressed == suppressed) {
        return;
    }

    m_suppressed = suppressed;
    if (m_suppressed) {
        hide();
    }
}

void ScreenshotColorPickerController::setDisplayMode(ScreenshotColorPickerDisplayMode mode) {
    if (m_displayMode == mode) {
        return;
    }
    m_displayMode = mode;
    m_sessionOverride.reset();
    clearKeyboardNudge();
    m_lastVisible = false;
    if (m_displayMode == ScreenshotColorPickerDisplayMode::AlwaysHide ||
        m_displayMode == ScreenshotColorPickerDisplayMode::OnDemand) {
        hide();
    }
}

void ScreenshotColorPickerController::updateForOverlay(
    ScreenshotOverlayWindow* overlay, const QPointF& localPosition,
    const ScreenshotColorPickerContext& context) {
    if (overlay == nullptr || !enabled(context)) {
        clearKeyboardNudge();
        hide();
        return;
    }

    const QPointF virtualPosition =
        m_geometry.canvasPositionForOverlayLocalPoint(m_displaySession, overlay, localPosition);
    if (!isKeyboardNudgeWarpEcho(virtualPosition)) {
        clearKeyboardNudge();
    }
    updateAtCanvasPoint(virtualPosition, context);
}

void ScreenshotColorPickerController::updateAtCanvasPoint(
    const QPointF& point, const ScreenshotColorPickerContext& context,
    std::optional<QPoint> cursorLogicalPosition) {
    const auto sample = screenshotColorPickerSamplePoint(m_geometry, m_displaySession, point);
    updateAtPhysicalPoint(sample.physical, context, sample.display, cursorLogicalPosition);
}

void ScreenshotColorPickerController::updateAtPhysicalPoint(
    const QPoint& physicalPoint, const ScreenshotColorPickerContext& context,
    const CapturedDisplayModel* display, std::optional<QPoint> cursorLogicalPosition) {
    if (!enabled(context)) {
        hide();
        return;
    }

    if (!display)
        display = displayForPhysicalPoint(physicalPoint);
    ScreenshotOverlayWindow* overlay = m_displaySession.overlayForDisplay(display);
    if (display == nullptr || overlay == nullptr) {
        hide();
        return;
    }

    const QPoint logicalPoint = logicalPositionForPhysicalPoint(physicalPoint, *display);
    if (m_overlayCoordinator.screenshotUiContainsGlobalPoint(
            cursorLogicalPosition.value_or(logicalPoint))) {
        hide();
        return;
    }
    const auto patch = m_displaySession.cursorVisible ? screenshotDisplayCursor(*display)
                                                      : ScreenshotCursorPatch{};
    const auto imagePoint = screenshotCaptureImagePoint(m_geometry, *display, physicalPoint);
    const bool visible = visibleForPoint(
        m_geometry.canvasPositionForPhysicalPoint(*display, physicalPoint), context);
    m_lastVisible = visible;
    if (!visible) {
        // Keep color-copy commands current without moving the hidden native popup.
        m_overlayCoordinator.sampleColorPicker(display->image, display->image.rect(), imagePoint,
                                               patch);
        m_overlay = overlay;
        return;
    }

    const QPointF overlayLocalPosition = QPointF(logicalPoint - overlay->geometry().topLeft());
    const auto conversion =
        screenshotSelectionDisplayConversion(m_geometry, m_displaySession, context.selectionPixels,
                                             context.selectionDisplayUnit, display);
    const ScreenshotCoordinateDisplayValues displayValues{
        screenshotMagnifierDisplayPosition(m_geometry, *display, physicalPoint, conversion),
        context.selectionDisplayUnit, conversion.canvasUsesPoints,
        screenshotMagnifierRelativeDisplayPosition(m_geometry, *display, physicalPoint,
                                                   context.selectionPixels, conversion)};
    m_overlayCoordinator.updateColorPicker(overlay, display->image, display->image.rect(),
                                           imagePoint, overlayLocalPosition, displayValues, patch);
    m_overlay = overlay;
}

void ScreenshotColorPickerController::updateAtCurrentCursor(
    const ScreenshotColorPickerContext& context) {
    if (!enabled(context)) {
        hide();
        return;
    }

    if (const auto* startup = m_displaySession.startup.get(); startup && startup->anchored()) {
        const CapturedDisplayModel* display = m_displaySession.startupDisplay();
        if (display)
            updateAtPhysicalPoint(startup->physicalPosition, context, display);
        else
            hide();
        return;
    }
#ifdef Q_OS_MACOS
    const auto logical = m_physicalCursor.logicalPosition();
    const QPointF point = logical ? *logical : QPointF(QCursor::pos());
    const auto* display = m_geometry.displayForLogicalPoint(m_displaySession, point);
    if (display)
        updateAtPhysicalPoint(m_geometry.physicalPositionForLogicalPoint(m_displaySession, point),
                              context, display);
    else
        hide();
#else
    std::optional<QPoint> currentPosition = m_physicalCursor.position();
    if (!currentPosition.has_value() && !m_physicalCursor.isSupported()) {
        currentPosition =
            m_geometry.physicalPositionForLogicalPoint(m_displaySession, QCursor::pos());
    }
    if (!currentPosition.has_value()) {
        hide();
        return;
    }
    updateAtPhysicalPoint(currentPosition.value(), context);
#endif
}

void ScreenshotColorPickerController::updateForSelectionDrag(
    const QPointF& virtualPosition, const ScreenshotColorPickerContext& context) {
    if (!isKeyboardNudgeWarpEcho(virtualPosition)) {
        clearKeyboardNudge();
    }
    updateForSelectionDragInternal(virtualPosition, context);
}

void ScreenshotColorPickerController::updateForSelectionDragInternal(
    const QPointF& virtualPosition, const ScreenshotColorPickerContext& context) {
    if (!enabled(context) || !context.dragging) {
        return;
    }

    const std::optional<QPointF> anchor =
        screenshotSelectionDragAnchor(context.selectionCanvas, context.dragMode, virtualPosition,
                                      snow_shot::presentation::kScreenshotSelectionMinimumSize);
    if (!anchor.has_value()) {
        updateAtCanvasPoint(virtualPosition, context);
        return;
    }

    std::optional<QPoint> cursorLogicalPosition;
    if (const auto* cursorDisplay =
            m_geometry.displayForCanvasPoint(m_displaySession, virtualPosition))
        cursorLogicalPosition =
            m_geometry.logicalPositionForCanvasPoint(*cursorDisplay, virtualPosition).toPoint();
    updateAtCanvasPoint(anchor.value(), context, cursorLogicalPosition);
}

void ScreenshotColorPickerController::updateAfterCursorMove(
    const QPoint& physicalPosition, const ScreenshotColorPickerContext& context) {
    if (!enabled(context)) {
        hide();
        return;
    }

    m_keyboardNudgeActive = true;
    m_keyboardNudgePhysicalPosition = physicalPosition;
    m_keyboardNudgeCanvasPosition = canvasPositionForPhysicalPoint(physicalPosition);
    if (m_displayMode == ScreenshotColorPickerDisplayMode::OnDemand &&
        m_sessionOverride.has_value() && !*m_sessionOverride) {
        m_sessionOverride.reset();
    }
    if (context.dragging) {
        updateForSelectionDragInternal(*m_keyboardNudgeCanvasPosition, context);
    } else {
        updateAtPhysicalPoint(physicalPosition, context);
    }
}

bool ScreenshotColorPickerController::copyColorToClipboard(
    const ScreenshotColorPickerContext& context) {
    ScreenshotColorPickerWindow* picker = m_overlayCoordinator.colorPicker();
    if (m_overlay == nullptr || picker == nullptr || !picker->hasCurrentColor() ||
        !enabled(context)) {
        return false;
    }

    QApplication::clipboard()->setText(picker->currentColorText());
    return true;
}

bool ScreenshotColorPickerController::toggleCoordinateMode(
    const ScreenshotColorPickerContext& context) {
    ScreenshotColorPickerWindow* picker = m_overlayCoordinator.colorPicker();
    if (!enabled(context) || picker == nullptr) {
        return false;
    }
    picker->toggleCoordinateMode();
    return true;
}

bool ScreenshotColorPickerController::toggleVisibility(
    const ScreenshotColorPickerContext& context) {
    if (!enabled(context)) {
        return false;
    }
    const bool currentlyVisible =
        m_sessionOverride.has_value()
            ? *m_sessionOverride
            : (m_displayMode == ScreenshotColorPickerDisplayMode::OnDemand ? m_keyboardNudgeActive
                                                                           : m_lastVisible);
    const bool nextVisible = !currentlyVisible;
    clearKeyboardNudge();
    if (m_displayMode == ScreenshotColorPickerDisplayMode::AlwaysHide && !nextVisible) {
        m_sessionOverride.reset();
    } else if (m_displayMode == ScreenshotColorPickerDisplayMode::OnDemand && !nextVisible) {
        m_sessionOverride.reset();
    } else {
        m_sessionOverride = nextVisible;
    }
    updateAtCurrentCursor(context);
    return true;
}

bool ScreenshotColorPickerController::cycleFormat(const ScreenshotColorPickerContext& context) {
    if (!enabled(context)) {
        return false;
    }

    ScreenshotColorPickerWindow* picker = m_overlayCoordinator.colorPicker();
    if (picker == nullptr) {
        return false;
    }
    picker->cycleColorFormat();
    return true;
}

void ScreenshotColorPickerController::clearKeyboardNudge() {
    m_keyboardNudgeActive = false;
    m_keyboardNudgePhysicalPosition.reset();
    m_keyboardNudgeCanvasPosition.reset();
}

bool ScreenshotColorPickerController::isKeyboardNudgeWarpEcho(const QPointF& canvasPoint) const {
    if (!m_keyboardNudgeActive || !m_keyboardNudgeCanvasPosition.has_value()) {
        return false;
    }
    if (m_keyboardNudgePhysicalPosition.has_value()) {
        if (const auto currentPhysical = m_physicalCursor.position();
            currentPhysical.has_value() && *currentPhysical != *m_keyboardNudgePhysicalPosition) {
            return false;
        }
    }
    const auto* display = m_geometry.displayForCanvasPoint(m_displaySession, canvasPoint);
    const qreal scale =
        display != nullptr
            ? std::max({qreal{1.0}, display->backingScale, display->logicalToPhysicalScale})
            : 1.0;
    const qreal tolerance = scale > 1.0 ? scale : 0.5;
    const QPointF delta = canvasPoint - *m_keyboardNudgeCanvasPosition;
    return std::abs(delta.x()) <= tolerance && std::abs(delta.y()) <= tolerance;
}

bool ScreenshotColorPickerController::enabled(const ScreenshotColorPickerContext& context) const {
    return !m_suppressed && context.active && context.moveToolActive &&
           (context.intelligentSelecting || context.manualSelecting || context.movingSelection);
}

const CapturedDisplayModel*
ScreenshotColorPickerController::displayForPhysicalPoint(const QPointF& point) const {
#ifdef Q_OS_MACOS
    const auto logical = m_physicalCursor.logicalPosition();
    if (const auto* owner = m_geometry.displayForLogicalPoint(
            m_displaySession, logical ? *logical : QPointF(QCursor::pos())))
        return owner;
#endif
    return m_geometry.displayForPhysicalPoint(m_displaySession, point);
}

QPoint ScreenshotColorPickerController::logicalPositionForPhysicalPoint(
    const QPointF& point, const CapturedDisplayModel& display) const {
    return m_geometry.logicalPositionForPhysicalPoint(display, point).toPoint();
}

QPointF
ScreenshotColorPickerController::canvasPositionForPhysicalPoint(const QPointF& point) const {
    if (const auto* owner = displayForPhysicalPoint(point))
        return m_geometry.canvasPositionForPhysicalPoint(*owner, point);
    return point;
}

bool ScreenshotColorPickerController::visibleForPoint(
    const QPointF& canvasPoint, const ScreenshotColorPickerContext& context) const {
    const bool hasSelection =
        context.selectionPixels.width() >= 1 && context.selectionPixels.height() >= 1;
    const QRect toleratedSelection = context.selectionPixels.adjusted(
        -kSelectionVisibilityTolerance, -kSelectionVisibilityTolerance,
        kSelectionVisibilityTolerance, kSelectionVisibilityTolerance);
    return screenshotColorPickerVisible(
        m_displayMode, ScreenshotColorPickerVisibilityState{
                           context.intelligentSelecting,
                           context.manualSelecting,
                           context.dragging,
                           hasSelection,
                           hasSelection && QRectF(toleratedSelection).contains(canvasPoint),
                           m_sessionOverride,
                           m_keyboardNudgeActive,
                       });
}
