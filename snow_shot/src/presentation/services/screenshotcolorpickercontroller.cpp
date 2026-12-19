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
    m_sample = {};
}

void ScreenshotColorPickerController::hide() {
    reset();
    m_overlayCoordinator.hideColorPicker();
}

bool ScreenshotColorPickerContext::showsPreview(const QPointF& canvasPoint) const {
    if (policy != ScreenshotColorPickerPolicy::PreviewInsideSelection)
        return policy == ScreenshotColorPickerPolicy::Preview;
    const QRect tolerated =
        selectionPixels.adjusted(-kSelectionVisibilityTolerance, -kSelectionVisibilityTolerance,
                                 kSelectionVisibilityTolerance, kSelectionVisibilityTolerance);
    return QRectF(tolerated).contains(canvasPoint);
}

void ScreenshotColorPickerController::updateForOverlay(
    ScreenshotOverlayWindow* overlay, const QPointF& localPosition,
    const ScreenshotColorPickerContext& context) {
    if (overlay == nullptr || !context.enabled()) {
        hide();
        return;
    }

    const QPointF virtualPosition =
        m_geometry.canvasPositionForOverlayLocalPoint(m_displaySession, overlay, localPosition);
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
    if (!context.enabled()) {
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
    if (!context.showsPreview(m_geometry.canvasPositionForPhysicalPoint(*display, physicalPoint))) {
        // Keep color-copy commands current without moving the hidden native popup.
        m_overlayCoordinator.sampleColorPicker(display->image, display->image.rect(), imagePoint,
                                               patch);
    } else {
        const QPointF overlayLocalPosition = QPointF(logicalPoint - overlay->geometry().topLeft());
        m_overlayCoordinator.updateColorPicker(
            overlay, display->image, display->image.rect(), imagePoint, overlayLocalPosition,
            displayValues(*display, physicalPoint, context), patch);
    }
    m_sample = {overlay, physicalPoint};
}

ScreenshotCoordinateDisplayValues
ScreenshotColorPickerController::displayValues(const CapturedDisplayModel& display,
                                               const QPoint& physicalPoint,
                                               const ScreenshotColorPickerContext& context) const {
    const auto conversion =
        screenshotSelectionDisplayConversion(m_geometry, m_displaySession, context.selectionPixels,
                                             context.selectionDisplayUnit, &display);
    return {screenshotMagnifierDisplayPosition(m_geometry, display, physicalPoint, conversion),
            context.selectionDisplayUnit, conversion.canvasUsesPoints,
            screenshotMagnifierRelativeDisplayPosition(m_geometry, display, physicalPoint,
                                                       context.selectionPixels, conversion)};
}

void ScreenshotColorPickerController::refreshSelection(
    const ScreenshotColorPickerContext& context) {
    auto* picker = m_overlayCoordinator.colorPicker();
    if (!context.enabled() || !m_sample.owner || !picker || !picker->hasCurrentColor())
        return;
    const auto* display = m_geometry.displayForOverlay(m_displaySession, m_sample.owner);
    if (!display) {
        hide();
        return;
    }
    if (context.policy == ScreenshotColorPickerPolicy::PreviewInsideSelection) {
        const auto canvas = m_geometry.canvasPositionForPhysicalPoint(*display, m_sample.physical);
        if (!context.showsPreview(canvas)) {
            m_overlayCoordinator.hideColorPicker();
            return;
        }
        if (picker->isHidden()) {
            updateAtPhysicalPoint(m_sample.physical, context, display);
            return;
        }
    }
    if (picker->isVisible())
        picker->setDisplayValues(displayValues(*display, m_sample.physical, context));
}

ScreenshotColorPickerSamplePoint
ScreenshotColorPickerController::currentCursorSample(std::optional<QPoint> physicalPosition) const {
    if (const auto* startup = m_displaySession.startup.get();
        !physicalPosition && startup && startup->anchored())
        return {m_displaySession.startupDisplay(), startup->physicalPosition,
                startup->logicalPosition};

#ifdef Q_OS_MACOS
    const auto logical = m_physicalCursor.logicalPosition();
    const QPointF point = logical ? *logical : QPointF(QCursor::pos());
    const auto* display = m_geometry.displayForLogicalPoint(m_displaySession, point);
    if (display) {
        const auto pixel =
            physicalPosition ? *physicalPosition
                             : m_geometry.physicalPositionForLogicalPoint(m_displaySession, point);
        return {display, pixel, point};
    }
    if (!physicalPosition)
        return {};
    return {m_geometry.displayForPhysicalPoint(m_displaySession, *physicalPosition),
            *physicalPosition};
#else
    auto position = physicalPosition ? physicalPosition : m_physicalCursor.position();
    if (!position && !m_physicalCursor.isSupported())
        position = m_geometry.physicalPositionForLogicalPoint(m_displaySession, QCursor::pos());
    if (!position)
        return {};
    return {m_geometry.displayForPhysicalPoint(m_displaySession, *position), *position};
#endif
}

void ScreenshotColorPickerController::updateAtCurrentCursor(
    const ScreenshotColorPickerContext& context) {
    const auto sample =
        context.enabled() ? currentCursorSample() : ScreenshotColorPickerSamplePoint{};
    if (sample.display)
        updateAtPhysicalPoint(sample.physical, context, sample.display);
    else
        hide();
}

void ScreenshotColorPickerController::updateForSelectionDrag(
    const QPointF& virtualPosition, const ScreenshotColorPickerContext& context) {
    if (!context.enabled() || context.dragMode == ScreenshotSelectionDragMode::None) {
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

bool ScreenshotColorPickerController::copyColorToClipboard(
    const ScreenshotColorPickerContext& context) {
    if (!context.enabled())
        return false;
    // A disabled tool or popup invalidates the last sample. Hidden mode has no preview to
    // refresh on re-entry, so resolve the cursor lazily if Copy precedes the next input.
    if (!m_sample.owner && context.policy == ScreenshotColorPickerPolicy::SampleOnly &&
        context.dragMode == ScreenshotSelectionDragMode::None)
        updateAtCurrentCursor(context);
    const auto* picker = m_overlayCoordinator.colorPicker();
    if (!m_sample.owner || !picker || !picker->hasCurrentColor())
        return false;

    QApplication::clipboard()->setText(picker->currentColorText());
    return true;
}

bool ScreenshotColorPickerController::toggleCoordinateMode(
    const ScreenshotColorPickerContext& context) {
    if (!context.enabled())
        return false;
    // A command may precede the next smart-selection frame.
    if (context.policy != ScreenshotColorPickerPolicy::SampleOnly)
        refreshSelection(context);
    auto* picker = m_overlayCoordinator.colorPicker();
    if (!picker)
        return false;
    picker->toggleCoordinateMode();
    return true;
}

bool ScreenshotColorPickerController::cycleFormat(const ScreenshotColorPickerContext& context) {
    if (!context.enabled()) {
        return false;
    }

    ScreenshotColorPickerWindow* picker = m_overlayCoordinator.colorPicker();
    if (picker == nullptr) {
        return false;
    }
    picker->cycleColorFormat();
    return true;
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
