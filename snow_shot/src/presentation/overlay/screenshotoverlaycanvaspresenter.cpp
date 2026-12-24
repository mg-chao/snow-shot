#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotoverlaycanvaspresenter.h"

#include "snow_shot/platform/screenshotnative.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_draw_qt/snow_canvas_cursor.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "icon_renderer.h"

#include "snow_shot/presentation/screenshotimagesource.h"
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace {
void updateOverlayCursorsForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                           bool selecting, bool dragging);

} // namespace

ScreenshotOverlayCanvasPresenter::ScreenshotOverlayCanvasPresenter(OverlayFactory ensureOverlay)
    : m_ensureOverlay(std::move(ensureOverlay)) {}

void ScreenshotOverlayCanvasPresenter::clearOverlayCanvas(ScreenshotOverlayWindow* overlay) const {
    if (overlay == nullptr || overlay->canvas() == nullptr) {
        return;
    }

    overlay->resetScreenshotRendering();
    if (m_selectionGridGuideOwner == overlay) {
        m_selectionGridGuideOwner.clear();
    }
    overlay->canvas()->cancelActiveTextEditing();
    // Leaving scrolling mode can restore the previous interaction and background flags.
    overlay->canvas()->setInteractionEnabled(false);
    overlay->setCanvasClearBackgroundEnabled(false);
    overlay->canvas()->clearCursorForLayer(SnowCanvasCursorLayer::Host);
}

namespace {
enum class DisplayModelApplyMode : std::uint8_t {
    PrepareOnly,
    ApplyCapturedImage,
};

void configureCanvasBackground(ScreenshotOverlayWindow& overlay, bool clearCanvasBackground) {
    overlay.setCanvasClearBackgroundEnabled(clearCanvasBackground);
}

void applyDisplayModelsToDisplaySession(
    const ScreenshotOverlayCanvasPresenter::OverlayFactory& ensureOverlay,
    ScreenshotDisplaySession& displaySession, DisplayModelApplyMode mode) {
    const bool applyCapturedImage = mode == DisplayModelApplyMode::ApplyCapturedImage;
    const bool clearCanvasBackground = applyCapturedImage;

    if (!ensureOverlay) {
        return;
    }

    std::optional<ScreenshotImageSource> capturedSource;
    if (applyCapturedImage)
        capturedSource = screenshotDisplaySessionImageSource(displaySession);

    displaySession.forEachMutableActiveDisplay([&](qsizetype index, CapturedDisplayModel& display) {
        ScreenshotOverlayWindow* overlay = displaySession.overlayAt(index);
        if (overlay == nullptr) {
            overlay = displaySession.ensureOverlayAt(index, ensureOverlay);
        }
        if (overlay == nullptr) {
            return;
        }

        SnowCanvasWidget* canvas = overlay->canvas();
        if (canvas == nullptr) {
            return;
        }
        configureCanvasBackground(*overlay, clearCanvasBackground);

        const ScreenshotDisplayViewportGeometry viewport =
            ScreenshotGeometryMapper::displayViewportGeometry(display);
        if (!viewport.valid) {
            return;
        }

        if (applyCapturedImage) {
            if (displaySession.hasImageSources()) {
                overlay->setScreenshotImageSource(*capturedSource, {}, *capturedSource);
            } else {
                overlay->setScreenshotImageSource(
                    screenshotDisplayImageSource(display, displaySession.cursorVisible), {},
                    *capturedSource);
            }
        }
        canvas->setViewportCamera(viewport.canvasCenter.x(), viewport.canvasCenter.y(),
                                  viewport.canvasToLogicalScale);
        if (display.screen != nullptr && overlay->screen() != display.screen) {
            overlay->setScreen(display.screen);
        }
        overlay->setCaptureGeometry(viewport.logicalRect);
        if (applyCapturedImage) {
            overlay->update();
        }
    });
}
} // namespace

void ScreenshotOverlayCanvasPresenter::prepareDisplayModels(
    ScreenshotDisplaySession& displaySession) const {
    applyDisplayModelsToDisplaySession(m_ensureOverlay, displaySession,
                                       DisplayModelApplyMode::PrepareOnly);
}

void ScreenshotOverlayCanvasPresenter::applyDisplayModels(
    ScreenshotDisplaySession& displaySession) const {
    applyDisplayModelsToDisplaySession(m_ensureOverlay, displaySession,
                                       DisplayModelApplyMode::ApplyCapturedImage);
}

namespace {
void raiseOverlayWindow(ScreenshotOverlayWindow& overlay) {
    overlay.raise();
}

void activateAndFocusOverlayWindow(ScreenshotOverlayWindow& overlay, quint64 generation) {
    if (!overlay.isPresentationCurrent(generation) || !overlay.isVisible()) {
        return;
    }
    overlay.activateWindow();
    if (!overlay.isPresentationCurrent(generation) || !overlay.isVisible()) {
        return;
    }

    if (overlay.canvas() != nullptr) {
        overlay.canvas()->setFocus(Qt::OtherFocusReason);
    }
    if (overlay.isPresentationCurrent(generation) && overlay.isVisible()) {
        overlay.commitInitialSelectionCursor();
    }
}

void scheduleOverlayActivation(ScreenshotOverlayWindow* overlay, quint64 generation) {
    if (overlay == nullptr) {
        return;
    }

    QTimer::singleShot(0, overlay, [overlay, generation]() {
        if (!overlay->isPresentationCurrent(generation) || !overlay->isVisible()) {
            return;
        }

        activateAndFocusOverlayWindow(*overlay, generation);
        if (!overlay->isPresentationCurrent(generation) || !overlay->isVisible()) {
            return;
        }
        QTimer::singleShot(0, overlay, [overlay, generation]() {
            if (overlay->isPresentationCurrent(generation) && overlay->isVisible()) {
                overlay->commitInitialSelectionCursor();
            }
        });
    });
}

constexpr qreal kFramePacedFallbackRefreshRate = 60.0;

int framePacedActivationDelayMs(const QScreen* screen) {
    const qreal rate = screen != nullptr ? screen->refreshRate() : 0.0;
    return std::max(1, static_cast<int>(std::ceil(
                           1000.0 / (rate > 0.0 ? rate : kFramePacedFallbackRefreshRate))));
}

void commitInitialSelectionCursorOn(ScreenshotOverlayWindow* overlay, quint64 generation) {
    if (overlay != nullptr && overlay->isPresentationCurrent(generation)) {
        overlay->commitInitialSelectionCursor();
    }
}

void scheduleFramePacedOverlayActivation(ScreenshotOverlayWindow* overlay, quint64 generation) {
    if (overlay == nullptr) {
        return;
    }
    // Hook-driven pointer input does not need focus, but held keyboard shortcuts
    // still need one active canvas. Delay the group's only activation by one
    // frame so its first paced drag updates avoid Windows foreground negotiation.
    QTimer::singleShot(
        framePacedActivationDelayMs(overlay->screen()), overlay,
        [overlay, generation]() { activateAndFocusOverlayWindow(*overlay, generation); });
}

bool showOverlayWindow(ScreenshotOverlayWindow& overlay, bool deferFirstPaint, quint64 generation) {
    return overlay.showPreparedFrameForPresentation(generation, deferFirstPaint);
}

struct ActiveOverlayEntry {
    const CapturedDisplayModel* display = nullptr;
    QPointer<ScreenshotOverlayWindow> overlay;
    quint64 generation = 0;
};

QVector<ActiveOverlayEntry> activeOverlayEntries(const ScreenshotDisplaySession& displaySession) {
    QVector<ActiveOverlayEntry> entries;
    entries.reserve(static_cast<int>(displaySession.size()));
    displaySession.forEachActiveOverlay(
        [&](qsizetype, const CapturedDisplayModel& display, ScreenshotOverlayWindow* overlay) {
            entries.push_back(ActiveOverlayEntry{&display, overlay});
        });
    return entries;
}

qsizetype overlayEntryIndexAtPosition(const QVector<ActiveOverlayEntry>& entries,
                                      const QPoint& cursorPosition) {
    for (qsizetype index = 0; index < entries.size(); ++index) {
        const CapturedDisplayModel* display = entries.at(index).display;
        if (display != nullptr && display->logicalRect.contains(cursorPosition, false)) {
            return index;
        }
    }

    return -1;
}

qsizetype preferredOverlayEntryIndex(const QVector<ActiveOverlayEntry>& entries,
                                     const QPoint& cursorPosition) {
    const qsizetype cursorIndex = overlayEntryIndexAtPosition(entries, cursorPosition);
    return cursorIndex >= 0 || entries.isEmpty() ? cursorIndex : 0;
}

void showCapturedImageOverlayNow(ScreenshotOverlayWindow& overlay, bool framePaced,
                                 quint64 generation) {
#ifdef Q_OS_MACOS
    // Showing a hidden Cocoa tool already orders it to the front at its capture
    // level. A second order operation delays submission of the first transaction.
    const bool needsRaise = framePaced || overlay.isVisible();
#endif
    if (!showOverlayWindow(overlay, framePaced, generation)) {
        return;
    }
    const QPointer<ScreenshotOverlayWindow> currentOverlay(&overlay);
#ifdef Q_OS_MACOS
    if (needsRaise)
        raiseOverlayWindow(overlay);
    // Flush now so Cocoa can paint and publish the image and selection this turn.
    if (!framePaced && currentOverlay && currentOverlay->isPresentationCurrent(generation) &&
        currentOverlay->isVisible()) {
        snow_shot::platform::flushScreenshotPresentationTransactions(*currentOverlay);
    }
#else
    raiseOverlayWindow(overlay);
#endif
    // Cursor ownership follows the live pointer, independently of keyboard ownership.
    commitInitialSelectionCursorOn(currentOverlay.data(), generation);
}

void showCapturedImageOverlayDeferred(ScreenshotOverlayWindow* overlay, bool framePaced,
                                      quint64 generation) {
    if (overlay == nullptr || !overlay->isPresentationCurrent(generation)) {
        return;
    }

    QTimer::singleShot(0, overlay, [overlay, framePaced, generation]() {
        showCapturedImageOverlayNow(*overlay, framePaced, generation);
    });
}

void showCapturedImageOverlays(const QVector<ActiveOverlayEntry>& entries, qsizetype preferredIndex,
                               bool framePaced) {
    if (preferredIndex >= 0 && preferredIndex < entries.size()) {
        const auto& entry = entries.at(preferredIndex);
        if (entry.overlay != nullptr) {
            showCapturedImageOverlayNow(*entry.overlay, framePaced, entry.generation);
            // Secondary reveals must not take focus from this group's keyboard owner.
            if (entry.overlay != nullptr &&
                entry.overlay->isPresentationCurrent(entry.generation) &&
                entry.overlay->isVisible()) {
                if (framePaced) {
                    scheduleFramePacedOverlayActivation(entry.overlay, entry.generation);
                } else {
                    scheduleOverlayActivation(entry.overlay, entry.generation);
                }
            }
        }
    }

    for (qsizetype index = 0; index < entries.size(); ++index) {
        if (index == preferredIndex) {
            continue;
        }
        const auto& entry = entries.at(index);
        showCapturedImageOverlayDeferred(entry.overlay, framePaced, entry.generation);
    }
}

void showOverlayWindowsForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                         ScreenshotOverlayShowMode mode) {
    if (mode == ScreenshotOverlayShowMode::WarmSurface) {
        displaySession.forEachActiveOverlay(
            [](qsizetype, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
                overlay->warmPresentationSurface();
            });
        return;
    }

    QVector<ActiveOverlayEntry> entries = activeOverlayEntries(displaySession);
    const qsizetype preferredIndex =
        preferredOverlayEntryIndex(entries, displaySession.logicalCursorPosition());
    // Reserve the whole group before synchronous first-show callbacks can retire it.
    for (auto& entry : entries) {
        entry.generation = entry.overlay->beginPresentation();
    }

    if (mode == ScreenshotOverlayShowMode::CapturedImage ||
        mode == ScreenshotOverlayShowMode::CapturedImageFramePaced) {
        showCapturedImageOverlays(entries, preferredIndex,
                                  mode == ScreenshotOverlayShowMode::CapturedImageFramePaced);
        return;
    }

    for (const auto& entry : entries) {
        if (entry.overlay == nullptr || !entry.overlay->isPresentationCurrent(entry.generation)) {
            continue;
        }
        if (!entry.overlay->isVisible() &&
            !showOverlayWindow(*entry.overlay, false, entry.generation)) {
            continue;
        }
        if (entry.overlay != nullptr && entry.overlay->isPresentationCurrent(entry.generation) &&
            entry.overlay->isVisible()) {
            raiseOverlayWindow(*entry.overlay);
        }
    }

    if (mode == ScreenshotOverlayShowMode::PreparedPreview && preferredIndex >= 0 &&
        preferredIndex < entries.size()) {
        const auto& entry = entries.at(preferredIndex);
        if (entry.overlay != nullptr) {
            activateAndFocusOverlayWindow(*entry.overlay, entry.generation);
        }
    }
}
} // namespace

void ScreenshotOverlayCanvasPresenter::showOverlayWindows(
    const ScreenshotDisplaySession& displaySession, ScreenshotOverlayShowMode mode) const {
    showOverlayWindowsForDisplaySession(displaySession, mode);
}

namespace {
void updateOverlayStateForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                         const ScreenshotSelectionVisualState& selectionState,
                                         bool intelligentSelecting, bool manualSelecting,
                                         bool dragging, bool updateCursors) {
    const QRectF& selection = selectionState.bounds;
    const bool hasSelection = selection.isValid() && !selection.isEmpty();
    const ScreenshotHalfOpenRect selectionRect =
        hasSelection ? ScreenshotHalfOpenRect::fromRectF(selection) : ScreenshotHalfOpenRect();
    const auto visibleRect = selectionState.showsEffectsPreview()
                                 ? ScreenshotHalfOpenRect::fromRectF(selectionState.previewBounds())
                                 : selectionRect;
    const auto renderSpec =
        screenshotSelectionRenderSpec(displaySession, selectionRect.toAlignedQRect());
    const qreal pixelScale = renderSpec.isValid() ? renderSpec.scale : 1.0;
    displaySession.forEachActiveOverlay([&](qsizetype, const CapturedDisplayModel& display,
                                            ScreenshotOverlayWindow* overlay) {
        SnowCanvasWidget* canvas = overlay->canvas();
        if (canvas == nullptr) {
            return;
        }
        static_cast<void>(canvas->setDistanceCreationPixelScale(QSizeF(pixelScale, pixelScale)));
        const QRectF displayRect = ScreenshotGeometryMapper::displayCanvasRect(display);
        overlay->setScreenshotMaskVisible(!displaySession.minimalMode);
        if (hasSelection &&
            visibleRect.intersects(ScreenshotHalfOpenRect::fromRectF(displayRect))) {
            overlay->setScreenshotSelectionState(selectionState);
            return;
        }
        if (hasSelection && selectionState.isCaptureViewport() && selectionState.borderVisible) {
            // The outer border can reach another display without extending the center guides.
            const qreal margin = ScreenshotSelectionVisualState::captureBorderWidth /
                                 ScreenshotGeometryMapper::canvasToLogicalScale(display);
            if (displayRect.adjusted(-margin, -margin, margin, margin).intersects(selection)) {
                auto border = selectionState;
                border.presentation =
                    ScreenshotSelectionVisualState::Presentation::CaptureBorderOnly;
                overlay->setScreenshotSelectionState(border);
                return;
            }
        }
        ScreenshotSelectionVisualState draftOnly;
        draftOnly.draftPath = selectionState.draftPath;
        draftOnly.draftVertices = selectionState.draftVertices;
        draftOnly.subtracting = selectionState.subtracting;
        draftOnly.dangerColor = selectionState.dangerColor;
        overlay->setScreenshotSelectionState(draftOnly);
    });
    if (updateCursors) {
        updateOverlayCursorsForDisplaySession(
            displaySession, intelligentSelecting || manualSelecting,
            dragging ||
                selectionState.hoveredEffectHandle != ScreenshotSelectionEffectHandle::None);
    }
}
} // namespace

void ScreenshotOverlayCanvasPresenter::updateOverlayState(
    const ScreenshotDisplaySession& displaySession,
    const ScreenshotSelectionVisualState& selectionState, bool intelligentSelecting,
    bool manualSelecting, bool dragging, bool updateCursors) const {
    updateOverlayStateForDisplaySession(displaySession, selectionState, intelligentSelecting,
                                        manualSelecting, dragging, updateCursors);
}

namespace {
void updateOverlayCursorsForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                           bool selecting, bool dragging) {
    // Apply each overlay's final cursor directly. Clearing a canvas only to
    // reapply the crosshair on the next loop resolves the cursor to the arrow
    // in between, and Windows applies every cursor-shape change to the native
    // sprite, so the streamed selection updates made the cursor flicker.
    displaySession.forEachDisplayWithOverlay(
        [&](qsizetype, const CapturedDisplayModel& display, ScreenshotOverlayWindow* overlay) {
            SnowCanvasWidget* canvas = overlay == nullptr ? nullptr : overlay->canvas();
            if (canvas == nullptr) {
                return;
            }
            if (selecting && display.active) {
                canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
            } else if (!dragging) {
                canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
            }
        });
}
} // namespace

void ScreenshotOverlayCanvasPresenter::updateOverlayCursors(
    const ScreenshotDisplaySession& displaySession, bool selecting, bool dragging) const {
    updateOverlayCursorsForDisplaySession(displaySession, selecting, dragging);
}

void ScreenshotOverlayCanvasPresenter::updateGuideLines(
    const ScreenshotDisplaySession& displaySession, ScreenshotOverlayWindow* owner,
    const QPointF& localPosition, bool visible, const QColor& cursorColor,
    const QColor& monitorCenterColor, const QColor& selectionCenterColor) const {
    const bool guideLinesEnabled = (cursorColor.isValid() && cursorColor.alpha() > 0) ||
                                   (monitorCenterColor.isValid() && monitorCenterColor.alpha() > 0);
    ScreenshotOverlayWindow* nextOwner = visible && guideLinesEnabled ? owner : nullptr;
    if (nextOwner != nullptr && m_guideLineOwner != nextOwner) {
        bool activeOwner = false;
        displaySession.forEachActiveOverlay(
            [&](qsizetype, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
                activeOwner = activeOwner || overlay == nextOwner;
            });
        if (!activeOwner) {
            nextOwner = nullptr;
        }
    }

    if (m_guideLineOwner != nextOwner && m_guideLineOwner != nullptr) {
        m_guideLineOwner->clearScreenshotGuideLines();
    }
    m_guideLineOwner = nextOwner;
    if (nextOwner != nullptr) {
        nextOwner->setScreenshotGuideLines(localPosition, cursorColor, monitorCenterColor);
    }
    const bool selectionGuideVisible =
        visible && selectionCenterColor.isValid() && selectionCenterColor.alpha() > 0;
    const bool monitorGuideVisible =
        visible && monitorCenterColor.isValid() && monitorCenterColor.alpha() > 0;
    displaySession.forEachActiveOverlay([&](qsizetype, const CapturedDisplayModel&,
                                            ScreenshotOverlayWindow* overlay) {
        if (overlay == nullptr) {
            return;
        }
        overlay->setSelectionCenterGuideLineColor(selectionGuideVisible ? selectionCenterColor
                                                                        : QColor(Qt::transparent));
        SnowCanvasWidget* canvas = overlay->canvas();
        if (canvas == nullptr) {
            return;
        }
        SnowCanvasSnapGuideTargets targets;
        const auto guide = overlay->selectionGuideCenter();
        const bool ownsMonitorGuide = monitorGuideVisible && overlay == nextOwner;
        if (guide || ownsMonitorGuide) {
            const QTransform canvasToView = canvas->canvasToViewTransform();
            if (!canvasToView.isInvertible()) {
                canvas->setCanvasSnapGuideTargets({});
                return;
            }
            const QRectF viewport(canvas->rect());
            if (guide) {
                const QPointF center = canvasToView.map(*guide);
                if (center.x() >= viewport.left() && center.x() < viewport.right()) {
                    targets.verticalXs.append(guide->x());
                }
                if (center.y() >= viewport.top() && center.y() < viewport.bottom()) {
                    targets.horizontalYs.append(guide->y());
                }
            }
            if (ownsMonitorGuide) {
                const QPointF center = canvasToView.inverted().map(viewport.center());
                targets.verticalXs.append(center.x());
                targets.horizontalYs.append(center.y());
            }
        }
        canvas->setCanvasSnapGuideTargets(targets);
    });
}

void ScreenshotOverlayCanvasPresenter::updateGuideLinesAtGlobalPosition(
    const ScreenshotDisplaySession& displaySession, const QPoint& globalPosition, bool visible,
    const QColor& cursorColor, const QColor& monitorCenterColor,
    const QColor& selectionCenterColor) const {
    if (!visible) {
        clearGuideLines(displaySession);
        return;
    }

    ScreenshotOverlayWindow* owner = nullptr;
    displaySession.forEachActiveOverlay(
        [&](qsizetype, const CapturedDisplayModel& display, ScreenshotOverlayWindow* overlay) {
            if (owner == nullptr && display.logicalRect.contains(globalPosition, false)) {
                owner = overlay;
            }
        });
    const QPointF localPosition =
        owner != nullptr ? owner->canvasLocalPosition(globalPosition) : QPointF();
    updateGuideLines(displaySession, owner, localPosition, true, cursorColor, monitorCenterColor,
                     selectionCenterColor);
}

void ScreenshotOverlayCanvasPresenter::clearGuideLines(
    const ScreenshotDisplaySession& displaySession) const {
    updateSelectionGridGuide(nullptr, {}, Qt::transparent);
    const QPointer<ScreenshotOverlayWindow> previousOwner = m_guideLineOwner;
    m_guideLineOwner = nullptr;
    if (previousOwner != nullptr) {
        previousOwner->clearScreenshotGuideLines();
    }
    displaySession.forEachOverlay([previousOwner](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != previousOwner) {
            overlay->clearScreenshotGuideLines();
        }
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->setCanvasSnapGuideTargets({});
        }
    });
}

void ScreenshotOverlayCanvasPresenter::updateSelectionGridGuide(ScreenshotOverlayWindow* owner,
                                                                const QRectF& bounds,
                                                                const QColor& color) const {
    if (m_selectionGridGuideOwner && m_selectionGridGuideOwner != owner) {
        m_selectionGridGuideOwner->setSelectionGridGuide({}, Qt::transparent);
    }
    m_selectionGridGuideOwner = owner;
    if (owner != nullptr) {
        owner->setSelectionGridGuide(bounds, color);
    }
}

void ScreenshotOverlayCanvasPresenter::setOverlayCursor(
    ScreenshotOverlayWindow* overlay, ScreenshotSelectionDragMode dragMode) const {
    if (overlay == nullptr) {
        return;
    }

    SnowCanvasWidget* canvas = overlay->canvas();
    if (canvas == nullptr) {
        return;
    }

    switch (dragMode) {
    case ScreenshotSelectionDragMode::Marquee:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
        break;
    case ScreenshotSelectionDragMode::All:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::SizeAllCursor));
        break;
    case ScreenshotSelectionDragMode::TopLeft:
    case ScreenshotSelectionDragMode::BottomRight:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::SizeFDiagCursor));
        break;
    case ScreenshotSelectionDragMode::TopRight:
    case ScreenshotSelectionDragMode::BottomLeft:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::SizeBDiagCursor));
        break;
    case ScreenshotSelectionDragMode::Top:
    case ScreenshotSelectionDragMode::Bottom:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::SizeVerCursor));
        break;
    case ScreenshotSelectionDragMode::Right:
    case ScreenshotSelectionDragMode::Left:
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::SizeHorCursor));
        break;
    case ScreenshotSelectionDragMode::None:
    default:
        canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
        break;
    }
}

void ScreenshotOverlayCanvasPresenter::setOverlayEffectCursor(
    ScreenshotOverlayWindow* overlay, ScreenshotSelectionEffectHandle handle) {
    auto* canvas = overlay != nullptr ? overlay->canvas() : nullptr;
    if (canvas == nullptr)
        return;
    const qreal dpr = canvas->devicePixelRatioF();
    const QCursor cursor =
        handle == ScreenshotSelectionEffectHandle::Width
            ? adqt::icons::makeCursor(
                  snow_shot::presentation::icons::custom::cursor::SelectionShadowCursor(),
                  QSize(32, 32), QPoint(14, 10), dpr)
            : snowCanvasCornerRadiusCursor(dpr);
    canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, cursor);
}

namespace {
void setCanvasInteractionEnabledForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                                  bool enabled) {
    displaySession.forEachOverlay([enabled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay->canvas() != nullptr) {
            overlay->canvas()->setInteractionEnabled(enabled);
        }
    });
}

void setCanvasToolForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                    SnowCanvasTool tool) {
    displaySession.forEachOverlay([tool](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay->canvas() != nullptr) {
            overlay->canvas()->setCanvasTool(tool);
        }
    });
}
} // namespace

void ScreenshotOverlayCanvasPresenter::setCanvasInteractionEnabled(
    const ScreenshotDisplaySession& displaySession, bool enabled) const {
    setCanvasInteractionEnabledForDisplaySession(displaySession, enabled);
}

void ScreenshotOverlayCanvasPresenter::setCanvasTool(const ScreenshotDisplaySession& displaySession,
                                                     SnowCanvasTool tool) const {
    setCanvasToolForDisplaySession(displaySession, tool);
}

void ScreenshotOverlayCanvasPresenter::refreshCanvasCreationStyles(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasStyleDefaults& defaults) const {
    displaySession.forEachOverlay([&defaults](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            snow_shot::presentation::applyScreenshotCanvasToolStyles(*overlay->canvas(), defaults);
        }
    });
}

bool ScreenshotOverlayCanvasPresenter::resetEditingState(
    const ScreenshotDisplaySession& displaySession, bool preserveTool) const {
    bool reset = true;
    displaySession.forEachOverlay(
        [&reset, preserveTool](qsizetype, ScreenshotOverlayWindow* overlay) {
            SnowCanvasWidget* canvas = overlay->canvas();
            if (canvas != nullptr && !(preserveTool ? canvas->resetEditingStatePreservingTool()
                                                    : canvas->resetEditingState())) {
                reset = false;
            }
        });
    return reset;
}

namespace {
bool tryCurrentRectangleStyleForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                               SnowCanvasShapeStyle* outStyle) {
    if (outStyle == nullptr) {
        return false;
    }

    bool found = false;
    displaySession.forEachActiveOverlay(
        [&](qsizetype, const CapturedDisplayModel&, ScreenshotOverlayWindow* overlay) {
            if (found || overlay->canvas() == nullptr) {
                return;
            }
            *outStyle = overlay->canvas()->canvasStyleToolbarState().shapeStyle;
            found = true;
        });
    if (found) {
        return true;
    }

    displaySession.forEachOverlay([&](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (found || overlay->canvas() == nullptr) {
            return;
        }
        *outStyle = overlay->canvas()->canvasStyleToolbarState().shapeStyle;
        found = true;
    });
    return found;
}
} // namespace

bool ScreenshotOverlayCanvasPresenter::tryCurrentRectangleStyle(
    const ScreenshotDisplaySession& displaySession, SnowCanvasShapeStyle* outStyle) const {
    return tryCurrentRectangleStyleForDisplaySession(displaySession, outStyle);
}

namespace {
SnowCanvasShapeStyle
currentRectangleStyleForDisplaySession(const ScreenshotDisplaySession& displaySession) {
    SnowCanvasShapeStyle style{};
    if (tryCurrentRectangleStyleForDisplaySession(displaySession, &style)) {
        return style;
    }
    return {};
}
} // namespace

SnowCanvasShapeStyle ScreenshotOverlayCanvasPresenter::currentRectangleStyle(
    const ScreenshotDisplaySession& displaySession) const {
    return currentRectangleStyleForDisplaySession(displaySession);
}

void ScreenshotOverlayCanvasPresenter::setShapeStylePatch(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasShapeStyle& style,
    quint32 properties, SnowCanvasShapeKind kind) const {
    displaySession.forEachOverlay(
        [&style, properties, kind](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay != nullptr && overlay->canvas() != nullptr) {
                overlay->canvas()->setCanvasShapeStylePatch(style, properties, kind);
            }
        });
}

void ScreenshotOverlayCanvasPresenter::setFilterStyle(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasFilterStyle& style,
    quint32 properties) const {
    displaySession.forEachOverlay(
        [&style, properties](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay != nullptr && overlay->canvas() != nullptr) {
                overlay->canvas()->setCanvasFilterStyle(style, properties);
            }
        });
}

void ScreenshotOverlayCanvasPresenter::setWatermarkConfig(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasWatermarkConfig& config) const {
    displaySession.forEachOverlay([&config](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->setCanvasWatermarkConfig(config);
        }
    });
}

void ScreenshotOverlayCanvasPresenter::previewWatermarkConfig(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasWatermarkConfig& config) const {
    displaySession.forEachOverlay([&config](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->previewCanvasWatermarkConfig(config);
        }
    });
}

void ScreenshotOverlayCanvasPresenter::setSpotlightConfig(
    ScreenshotDisplaySession& displaySession, const SnowCanvasSpotlightConfig& config) const {
    displaySession.forEachOverlay([&config](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->setCanvasSpotlightConfig(config);
        }
    });
}

void ScreenshotOverlayCanvasPresenter::previewSpotlightConfig(
    ScreenshotDisplaySession& displaySession, const SnowCanvasSpotlightConfig& config) const {
    displaySession.forEachOverlay([&config](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay != nullptr && overlay->canvas() != nullptr) {
            overlay->canvas()->previewCanvasSpotlightConfig(config);
        }
    });
}

void ScreenshotOverlayCanvasPresenter::setTextStyle(const ScreenshotDisplaySession& displaySession,
                                                    const SnowCanvasTextStyle& style,
                                                    quint32 properties) const {
    displaySession.forEachOverlay(
        [&style, properties](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay != nullptr && overlay->canvas() != nullptr) {
                static_cast<void>(overlay->canvas()->setCanvasTextStyle(style, properties));
            }
        });
}

void ScreenshotOverlayCanvasPresenter::setSequenceNumberStyle(
    const ScreenshotDisplaySession& displaySession, const SnowCanvasSerialNumberStyle& style,
    std::optional<quint32> properties) const {
    displaySession.forEachOverlay(
        [&style, properties](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (overlay != nullptr && overlay->canvas() != nullptr) {
                if (properties) {
                    static_cast<void>(overlay->canvas()->applyStyleEdit(
                        SnowCanvasSerialNumberEdit{style, *properties}));
                } else {
                    static_cast<void>(overlay->canvas()->setCanvasSerialNumberStyle(style));
                }
            }
        });
}

namespace {
void adjustSelectedSequenceNumbersForDisplaySession(const ScreenshotDisplaySession& displaySession,
                                                    qint64 delta) {
    displaySession.forEachOverlay([delta](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay->canvas() != nullptr) {
            overlay->canvas()->adjustSelectedSerialNumbers(delta);
        }
    });
}
} // namespace

void ScreenshotOverlayCanvasPresenter::adjustSelectedSequenceNumbers(
    const ScreenshotDisplaySession& displaySession, qint64 delta) const {
    adjustSelectedSequenceNumbersForDisplaySession(displaySession, delta);
}

namespace {
void createTextForSelectedSequenceNumberForDisplaySession(
    const ScreenshotDisplaySession& displaySession) {
    displaySession.forEachOverlay([](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (overlay->canvas() != nullptr) {
            overlay->canvas()->createSerialNumberText();
        }
    });
}
} // namespace

void ScreenshotOverlayCanvasPresenter::createTextForSelectedSequenceNumber(
    const ScreenshotDisplaySession& displaySession) const {
    createTextForSelectedSequenceNumberForDisplaySession(displaySession);
}

void ScreenshotOverlayCanvasPresenter::reorderSelectedElements(
    const ScreenshotDisplaySession& displaySession, SnowCanvasSelectionOrder order) const {
    bool handled = false;
    displaySession.forEachOverlay([order, &handled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
            static_cast<void>(overlay->canvas()->reorderSelected(order));
            handled = true;
        }
    });
}

void ScreenshotOverlayCanvasPresenter::alignSelectedElements(
    const ScreenshotDisplaySession& displaySession, SnowCanvasSelectionAlignment alignment) const {
    bool handled = false;
    displaySession.forEachOverlay(
        [alignment, &handled](qsizetype, ScreenshotOverlayWindow* overlay) {
            if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
                static_cast<void>(overlay->canvas()->alignSelected(alignment));
                handled = true;
            }
        });
}

void ScreenshotOverlayCanvasPresenter::setSelectedElementsOpacity(
    const ScreenshotDisplaySession& displaySession, qreal opacity) const {
    bool handled = false;
    displaySession.forEachOverlay([opacity, &handled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
            static_cast<void>(overlay->canvas()->setSelectedOpacity(opacity));
            handled = true;
        }
    });
}

void ScreenshotOverlayCanvasPresenter::duplicateSelectedElements(
    const ScreenshotDisplaySession& displaySession) const {
    bool handled = false;
    displaySession.forEachOverlay([&handled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
            static_cast<void>(overlay->canvas()->duplicateSelected());
            handled = true;
        }
    });
}

void ScreenshotOverlayCanvasPresenter::deleteSelectedElements(
    const ScreenshotDisplaySession& displaySession) const {
    bool handled = false;
    displaySession.forEachOverlay([&handled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
            static_cast<void>(overlay->canvas()->deleteSelected());
            handled = true;
        }
    });
}

void ScreenshotOverlayCanvasPresenter::deleteAllElements(
    const ScreenshotDisplaySession& displaySession) const {
    bool handled = false;
    displaySession.forEachOverlay([&handled](qsizetype, ScreenshotOverlayWindow* overlay) {
        if (!handled && overlay != nullptr && overlay->canvas() != nullptr) {
            static_cast<void>(overlay->canvas()->deleteAllElements());
            handled = true;
        }
    });
}
