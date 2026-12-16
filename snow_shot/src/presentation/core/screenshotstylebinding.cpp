#include "snow_shot/presentation/screenshotstylebinding.h"

#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotcanvastoolmapping.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QDebug>
#include <QPointer>
#include <numbers>
#include <utility>

namespace snow_shot::presentation {
ScreenshotStyleBinding::ScreenshotStyleBinding(ScreenshotToolPalette& palette,
                                               SnowCanvasWidget& canvas, QObject* parent,
                                               Replicate replicate, Save save)
    : QObject(parent), m_previewCanvas(&canvas) {
    auto& storage = storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        const auto refreshColor = [source = QPointer<ScreenshotToolPalette>(&palette),
                                   target = QPointer<SnowCanvasWidget>(&canvas)] {
            if (!source || !target)
                return;
            const storage::DrawingSettings settings;
            const auto color = settings.syncToolColors()
                                   ? std::optional<QColor>(settings.sharedToolColor())
                                   : std::nullopt;
            if (!target->setSharedCreationColor(color)) {
                qWarning("Unable to apply shared creation color");
                return;
            }
            source->setSharedCreationColor(color);
            if (color)
                source->setStyleToolbarState(target->canvasStyleToolbarState());
        };
        const auto refreshStyles = [source = QPointer<ScreenshotToolPalette>(&palette),
                                    target = QPointer<SnowCanvasWidget>(&canvas)] {
            if (!source || !target)
                return;
            const auto defaults = screenshotCanvasToolStyleDefaults();
            if (!target->setTextAndArrowCreationStyles(defaults)) {
                qWarning("Unable to apply text and arrow creation preferences");
                return;
            }
            if (source && target) {
                source->rememberTextAndArrowCreationStyles(defaults);
                source->setStyleToolbarState(target->canvasStyleToolbarState());
            }
        };
        refreshStyles();
        connect(&storage.configuration(), &storage::ConfigurationStore::valuesCommitted, this,
                [refreshStyles](storage::ConfigurationWriteOrigin,
                                const QMap<QString, QJsonValue>& previous,
                                const QMap<QString, QJsonValue>& values) {
                    for (auto it = values.cbegin(); it != values.cend(); ++it) {
                        if (isScreenshotTextOrArrowStyleKey(it.key()) &&
                            previous.value(it.key()) != it.value()) {
                            refreshStyles();
                            break;
                        }
                    }
                });
        refreshColor();
        connect(&storage.configuration(), &storage::ConfigurationStore::valueChanged, this,
                [refreshColor](const QString& key, const QJsonValue&) {
                    if (key == QStringLiteral("drawing/sync_tool_colors") ||
                        key == QStringLiteral("drawing/shared_tool_color"))
                        refreshColor();
                });
    }
    connect(&canvas, &SnowCanvasWidget::angleAdjustmentTargetChanged, this,
            [source = QPointer<ScreenshotToolPalette>(&palette)] {
                if (source != nullptr)
                    source->resetAngleWheelInput();
            });
    connect(&palette, &ScreenshotToolPalette::angleValueAdjustmentRequested, this,
            [target = QPointer<SnowCanvasWidget>(&canvas)](int steps, bool fine) {
                if (target != nullptr)
                    static_cast<void>(target->adjustAngleValue(steps * (fine ? 0.1 : 1.0) *
                                                               std::numbers::pi / 180.0));
            });
    palette.setStyleEditHandler(
        [guard = QPointer<QObject>(this), target = QPointer<SnowCanvasWidget>(&canvas),
         source = QPointer<ScreenshotToolPalette>(&palette)](const SnowCanvasStyleEdit& edit) {
            if (guard == nullptr || target == nullptr)
                return false;
            if (target->commitStyleEdit(edit))
                return true;
            if (source != nullptr) {
                source->setStyleToolbarState(target->canvasStyleToolbarState());
                source->setWatermarkConfig(target->canvasWatermarkConfig());
                source->setSpotlightConfig(target->canvasSpotlightConfig());
            }
            qWarning() << "Unable to apply canvas style edit";
            return false;
        });
    const auto clearPreview = [this, guard = QPointer<QObject>(this)] {
        if (!guard || !std::exchange(m_previewInProgress, false) || !m_previewCanvas)
            return false;
        return m_previewCanvas->clearStylePreview();
    };
    palette.setStylePreviewHandlers(
        [this, guard = QPointer<QObject>(this)](const SnowCanvasStyleEdit& edit) {
            if (!guard || !m_previewCanvas)
                return false;
            const bool previewed = m_previewCanvas->previewStyleEdit(edit);
            if (guard)
                m_previewInProgress = previewed;
            return previewed;
        },
        clearPreview, [clearPreview] { static_cast<void>(clearPreview()); });
    connect(&canvas, &SnowCanvasWidget::textStylePreviewFinishedForExport, &palette,
            &ScreenshotToolPalette::cancelNumericSliderEdits);
    connect(&canvas, &SnowCanvasWidget::styleToolbarStateChanged, this,
            [this, source = QPointer<ScreenshotToolPalette>(&palette)] {
                if (m_previewInProgress && source)
                    source->cancelNumericSliderEdits();
            });
    // Restore after tool handlers have synchronized the canvas and materialized its editors.
    connect(&palette, &ScreenshotToolPalette::watermarkActivated, this,
            [source = QPointer<ScreenshotToolPalette>(&palette),
             target = QPointer<SnowCanvasWidget>(&canvas)] {
                if (source != nullptr && target != nullptr)
                    source->restoreWatermarkContentForActivation(target->canvasWatermarkConfig());
            });
    connect(&canvas, &SnowCanvasWidget::styleEditCommitted, this,
            [this, source = QPointer<ScreenshotToolPalette>(&palette),
             target = QPointer<SnowCanvasWidget>(&canvas), replicate,
             save](const SnowCanvasStyleEdit& edit) {
                if (source == nullptr)
                    return;
                if (snowCanvasCreationStyleProperties(edit) == 0)
                    return;
                source->rememberStyleEdit(edit);
                if (target && storage::ApplicationStorage::instance().isInitialized() &&
                    storage::DrawingSettings().syncToolColors()) {
                    const auto color = snowCanvasCreationColorEdit(edit);
                    if (color && color->isValid()) {
                        if (!target->setSharedCreationColor(color))
                            qWarning("Unable to apply shared creation color");
                        source->setStyleToolbarState(target->canvasStyleToolbarState());
                    }
                }
                if (replicate)
                    replicate(edit);
                m_lastSaveSucceeded = save ? save(edit) : persistScreenshotCanvasStyleEdit(edit);
                if (!*m_lastSaveSucceeded) {
                    qWarning() << "Unable to persist canvas style edit";
                }
            });
}

ScreenshotStyleBinding::~ScreenshotStyleBinding() {
    if (std::exchange(m_previewInProgress, false) && m_previewCanvas)
        m_previewCanvas->clearStylePreview();
}

void replicateScreenshotStyleEdit(SnowCanvasWidget& peer, const SnowCanvasStyleEdit& edit) {
    // Document and creation styles are already shared by the screenshot runtime. Applying
    // a text patch again through an idle viewport would bypass an active draft's ownership.
    if (std::holds_alternative<SnowCanvasWatermarkEdit>(edit) ||
        std::holds_alternative<SnowCanvasSpotlightEdit>(edit)) {
        static_cast<void>(peer.applyStyleEdit(edit));
    }
}

bool stepScreenshotStyle(ScreenshotToolPalette& palette, SnowCanvasWidget& canvas, int direction,
                         bool fine) {
    if (direction == 0 || !canvas.interactionEnabled() || canvas.hasActiveTextEditing())
        return false;
    if (canvas.canvasTool() == SnowCanvasTool::Angle ||
        canvas.canvasStyleToolbarState().source == SnowCanvasStyleToolbarSource::SelectedAngle) {
        return canvas.adjustAngleValue(direction * (fine ? 0.1 : 1.0) * std::numbers::pi / 180.0);
    }
    if (canvas.canvasTool() == SnowCanvasTool::Bracket &&
        canvas.canvasStyleToolbarState().bracketStyle.symbolType != SnowCanvasSymbolType::Bracket)
        return canvas.stepSymbolWidth(direction);
    const auto activeTool = activeToolForCanvasTool(canvas.canvasTool());
    if (activeTool && strokeWidthWheelTarget(*activeTool))
        return palette.stepStrokeWidth(direction);
    switch (canvas.canvasTool()) {
    case SnowCanvasTool::Select:
        return palette.stepSelectionOpacity(direction);
    case SnowCanvasTool::Magnifier:
        return palette.stepMagnifierFactor(direction);
    case SnowCanvasTool::Spotlight:
        return palette.stepSpotlightOpacity(direction);
    case SnowCanvasTool::RectangleFilter:
    case SnowCanvasTool::AutoFilter:
        return palette.stepFilterIntensity(direction);
    case SnowCanvasTool::PenFilter:
        return palette.stepBrushFilterStrokeWidth(direction);
    case SnowCanvasTool::BrushEraser:
        return palette.stepBrushEraserStrokeWidth(direction);
    case SnowCanvasTool::Watermark:
        return palette.stepWatermarkFontSize(direction);
    default:
        return false;
    }
}

bool handleScreenshotStyleWheel(ScreenshotToolPalette& palette, SnowCanvasWidget& canvas,
                                const QWheelEvent& event, WheelStepAccumulator& accumulator) {
    if (angleWheelTarget(canvas)) {
        if ((event.modifiers() & ~Qt::ShiftModifier) != Qt::NoModifier) {
            accumulator.reset();
            return false;
        }
        const int steps = accumulator.consume(event);
        if (steps != 0)
            static_cast<void>(stepScreenshotStyle(palette, canvas, steps,
                                                  event.modifiers().testFlag(Qt::ShiftModifier)));
        return true;
    }
    accumulator.reset();
    if (canvas.hasMagnifierAdjustmentTarget())
        return canvas.adjustMagnifierFromWheel(event);
    if (event.modifiers() != Qt::NoModifier)
        return false;
    const int delta =
        usesPreciseWheelDelta(event) ? event.pixelDelta().y() : event.angleDelta().y();
    return delta != 0 && stepScreenshotStyle(palette, canvas, delta > 0 ? 1 : -1);
}
} // namespace snow_shot::presentation
