#include "snow_shot/presentation/screenshotcanvastools.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"

#include "../tools/screenshottoolbarperfinstrumentation.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotstylebinding.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/platform/windowcaptureexclusion.h"

#include <QJsonValue>
#include <QPointer>
#include <QScreen>
#include <QSignalBlocker>
#include <utility>

namespace {
using snow_shot::presentation::toolbar_layout::ToolbarStackState;

ScreenshotToolPalette::Options screenshotToolbarOptions(std::shared_ptr<ToolbarStackState> stacks) {
    ScreenshotToolPalette::Options options;
    options.showDragHandle = true;
    options.showHistoryActions = true;
    // One capture session can have independent top-level overlays on several displays.
    options.dialogModality = Qt::ApplicationModal;
    options.hostConfirmsSelection = true;
    options.actionStackState = std::move(stacks);
    const snow_shot::storage::ScreenshotToolbarSettings settings;
    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    options.toolbarLayout = settings.layout(Kind::DrawingTools);
    options.actionToolsLayout = settings.layout(Kind::ActionTools);
    options.showMoveTool = true;
    options.enableMoveOptionsToolbar = true;
    options.showSelectTool = true;
    options.showShapeTool = true;
    options.showSpeechBubbleTool = true;
    options.showArrowTool = true;
    options.showLineTool = true;
    options.showDistanceTool = true;
    options.showAngleTool = true;
    options.showBrushTool = true;
    options.showHighlightTool = true;
    options.showSpotlightTool = true;
    options.showMagnifierTool = true;
    options.showEraserTool = true;
    options.showFilterTool = true;
    options.showWatermarkTool = true;
    options.showTextTool = true;
    options.showSequenceNumberTool = true;
    options.showOcrTool = true;
    options.showCopyAfterRecognition = true;
    options.showTextTranslationTool = true;
    options.showTableTool = true;
    options.showQrTool = true;
    options.showImageConversionTools = true;
    options.showScreenRecordButton = true;
    options.showScrollingScreenshotTool = true;
    options.showSaveButton = true;
    options.showImageEditingAction = true;
    options.showAirDropButton = true;
    options.showOpenInAnotherAppAction = true;
    options.actions = ScreenshotToolPalette::PinAction | ScreenshotToolPalette::CancelAction |
                      ScreenshotToolPalette::CopyAction;
    options.styleDefaults = snow_shot::presentation::screenshotCanvasStyleDefaults();
    return options;
}

Qt::CheckState copyAfterRecognitionState() {
    const auto action = snow_shot::storage::ScreenshotSettings().autoExecuteAfterTextRecognition();
    if (action == QStringLiteral("copy_text_and_end_screenshot"))
        return Qt::Checked;
    if (action == QStringLiteral("quick_copy_text_and_end_screenshot"))
        return Qt::PartiallyChecked;
    return Qt::Unchecked;
}
} // namespace
ScreenshotToolbarWindow::ScreenshotToolbarWindow(ScreenshotToolbarCommandSink& commands,
                                                 std::shared_ptr<ToolbarStackState> actionStacks,
                                                 QWidget* parent)
    : ScreenshotFloatingToolPaletteWindow(screenshotToolbarOptions(std::move(actionStacks)),
                                          parent),
      m_commands(commands) {
    snow_shot::platform::prepareWindowForCaptureExclusion(this);
    setToolbarSize(snow_shot::storage::ScreenshotUiSettings().toolbarSize());
    initializePalette();
    synchronizeJumpToTranslationPageSetting();
    setSelectionDisplayUnit(screenshotSelectionDisplayUnitFromId(
        snow_shot::storage::ScreenshotUiSettings().selectionDisplayUnit()));

    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    connect(&configuration, &snow_shot::storage::ConfigurationStore::valueChanged, this,
            [this](const QString& key, const QJsonValue& value) {
                if (key == QStringLiteral("screenshot_ui/toolbar_size")) {
                    setToolbarSize(snow_shot::storage::ScreenshotUiSettings().toolbarSize());
                } else if (key ==
                           QStringLiteral("screenshot/auto_execute_after_text_recognition")) {
                    if (auto* toolPalette = palette())
                        toolPalette->setCopyAfterRecognitionState(copyAfterRecognitionState());
                } else if (key == QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot")) {
                    if (auto* toolPalette = palette())
                        toolPalette->setScrollingCaptureInterface(value.toBool());
                } else if (key == QStringLiteral("screenshot_ui/selection_display_unit")) {
                    setSelectionDisplayUnit(screenshotSelectionDisplayUnitFromId(
                        snow_shot::storage::ScreenshotUiSettings().selectionDisplayUnit()));
                } else if (key == QStringLiteral("screenshot_ui/show_edit_selection_toolbar")) {
                    if (auto* toolPalette = palette()) {
                        toolPalette->setMoveOptionsToolbarVisible(
                            snow_shot::storage::ScreenshotUiSettings().showEditSelectionToolbar());
                    }
                } else if (key == QStringLiteral("screenshot_ui/selection_toolbar_hidden")) {
                    if (auto* toolPalette = palette()) {
                        toolPalette->setSelectionToolbarHidden(
                            snow_shot::storage::ScreenshotUiSettings().selectionToolbarHidden());
                    }
                } else if (key == QStringLiteral("screenshot_toolbar/layout")) {
                    setToolbarLayout(snow_shot::storage::ScreenshotToolbarSettings().layout(
                        snow_shot::storage::ScreenshotToolbarLayoutKind::DrawingTools));
                } else if (key == QStringLiteral("screenshot_toolbar/action_tools_layout")) {
                    setActionToolsLayout(snow_shot::storage::ScreenshotToolbarSettings().layout(
                        snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools));
                } else if (key == QStringLiteral("extended_features/translation_page_enabled") ||
                           key == QStringLiteral("extended_features/jump_to_translation_page")) {
                    synchronizeJumpToTranslationPageSetting();
                }
            });
}

void ScreenshotToolbarWindow::setActionToolsLayout(
    const snow_shot::storage::ScreenshotToolbarLayout& layout) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setActionToolsLayout(layout);
    }
}

void ScreenshotToolbarWindow::setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit) {
    if (auto* toolPalette = palette())
        toolPalette->setSelectionDisplayUnit(unit);
}

void ScreenshotToolbarWindow::setToolbarSize(const QString& size) {
    setPaletteScaleMultiplier(size == QStringLiteral("small") ? 0.8 : 1.0);
}

void ScreenshotToolbarWindow::setToolbarLayout(
    const snow_shot::storage::ScreenshotToolbarLayout& layout) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setToolbarLayout(layout);
    }
}

void ScreenshotToolbarWindow::enterEvent(QEnterEvent* event) {
    m_commands.hideColorPickersForScreenshotUi();
    ScreenshotFloatingToolPaletteWindow::enterEvent(event);
}

void ScreenshotToolbarWindow::initializePalette() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.initialize_palette");
    ScreenshotToolPalette* toolPalette = palette();
    ScreenshotToolPaletteHost* host = paletteHost();
    if (toolPalette == nullptr || host == nullptr) {
        return;
    }

    toolPalette->setDrawTemplateCallbacks(
        [this]() { return m_commands.selectedDrawTemplatePayload(); },
        [this](const QByteArray& payload) { m_commands.insertDrawTemplate(payload); });

    toolPalette->setMoveOptionsToolbarVisible(
        snow_shot::storage::ScreenshotUiSettings().showEditSelectionToolbar());
    toolPalette->setCopyAfterRecognitionState(copyAfterRecognitionState());
    resetForNewCapture();
    // Pooled toolbars receive current settings alongside the canvases at capture start.
    // A lazily constructed toolbar missed that refresh.
    host->setCreationStyleDefaults(snow_shot::presentation::screenshotCanvasToolStyleDefaults());
    synchronizeCursorState();

    connect(toolPalette, &ScreenshotToolPalette::undoRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::undoCanvasEdit); });
    connect(toolPalette, &ScreenshotToolPalette::redoRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::redoCanvasEdit); });
    connectToolCommands(*toolPalette);
    connectActionCommands(*toolPalette);
    connectStyleCommands(*toolPalette);
    connectSequenceNumberCommands(*toolPalette);
    connectScrollingScreenshotCommands(*toolPalette);
    connect(toolPalette, &ScreenshotToolPalette::cursorVisibilityToggled, this,
            [this](bool visible) {
                static_cast<void>(m_commands.setScreenshotCursorVisible(visible));
                synchronizeCursorState();
            });
    connect(toolPalette, &ScreenshotToolPalette::screenshotRegionTypeRequested, this,
            [this](int type) { m_commands.setScreenshotRegionType(type); });
    connect(
        toolPalette, &ScreenshotToolPalette::layoutCompactionChanged, this,
        [this](bool enabled, int spacing) { m_commands.setLayoutCompaction(enabled, spacing); });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundOpacityChanged, this,
            [this](int percent) { m_commands.setSelectionBackgroundOpacityPercent(percent); });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundOpacityPreviewChanged, this,
            [this](std::optional<int> percent) {
                m_commands.previewSelectionBackgroundOpacity(percent);
            });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundBlurChanged, this,
            [this](int percent) { m_commands.setSelectionBackgroundBlurPercent(percent); });
    connect(
        toolPalette, &ScreenshotToolPalette::selectionBackgroundBlurPreviewChanged, this,
        [this](std::optional<int> percent) { m_commands.previewSelectionBackgroundBlur(percent); });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundOpacityWheelAdjusted, this,
            [this](int steps) { m_commands.adjustSelectionBackgroundOpacityFromWheel(steps); });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundBlurWheelAdjusted, this,
            [this](int steps) { m_commands.adjustSelectionBackgroundBlurFromWheel(steps); });
    connect(toolPalette, &ScreenshotToolPalette::selectionBackgroundPreviewVisibleChanged, this,
            [this](bool visible) { m_commands.setSelectionBackgroundPreviewVisible(visible); });
    connect(toolPalette, &ScreenshotToolPalette::addScreenshotRegionRequested, this,
            [this]() { m_commands.addScreenshotRegion(); });
    connect(toolPalette, &ScreenshotToolPalette::subtractScreenshotRegionRequested, this,
            [this]() { m_commands.subtractScreenshotRegion(); });
    connect(toolPalette, &ScreenshotToolPalette::recaptureRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::requestRecapture); });
    connect(
        toolPalette, &ScreenshotToolPalette::selectionDisplayUnitChanged, this,
        [this](ScreenshotSelectionDisplayUnit unit) { m_commands.setSelectionDisplayUnit(unit); });
    connect(toolPalette, &ScreenshotToolPalette::selectionToolbarHiddenChanged, this,
            [this, toolPalette](bool hidden) {
                const snow_shot::storage::ScreenshotUiSettings settings;
                if (!settings.setSelectionToolbarHidden(hidden)) {
                    hidden = settings.selectionToolbarHidden();
                    toolPalette->setSelectionToolbarHidden(hidden);
                }
                m_commands.setSelectionToolbarHidden(hidden);
            });
    connect(host, &ScreenshotToolPaletteHost::dragStarted, this,
            [this](const QPoint&) { m_manuallyDragged = true; });
}

void ScreenshotToolbarWindow::connectToolCommands(ScreenshotToolPalette& toolPalette) {
    // Dispatch only. A command may be rejected, deferred or end capture synchronously.
    using Palette = ScreenshotToolPalette;
    using Sink = ScreenshotToolbarCommandSink;
    snow_shot::presentation::bindScreenshotCanvasToolRequests(
        toolPalette, *this, [this](SnowCanvasTool tool) { m_commands.setCanvasTool(tool); });
    connect(&toolPalette, &Palette::filterRequested, this,
            [this] { m_commands.setCanvasTool(SnowCanvasTool::RectangleFilter); });
    const auto bindTool = [this, &toolPalette](auto request, Sink::Action action) {
        connect(&toolPalette, request, this, [this, action] { m_commands.invoke(action); });
    };
    bindTool(&Palette::moveRequested, &Sink::setMoveTool);
    bindTool(&Palette::scrollingScreenshotRequested, &Sink::startScrollingScreenshot);
    bindTool(&Palette::ocrRequested, &Sink::setOcrTool);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    bindTool(&Palette::textTranslationRequested, &Sink::setTextTranslationTool);
#endif
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    bindTool(&Palette::documentRequested, &Sink::setDocumentTool);
    connect(&toolPalette, &ScreenshotToolPalette::openDocumentFileRequested, this,
            [this]() { m_commands.openDocumentFile(); });
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    bindTool(&Palette::tableRequested, &Sink::setTableTool);
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    bindTool(&Palette::latexRequested, &Sink::setLatexTool);
#endif
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    bindTool(&Palette::markdownRequested, &Sink::setMarkdownTool);
    bindTool(&Palette::htmlRequested, &Sink::setHtmlTool);
#endif
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    bindTool(&Palette::qrRequested, &Sink::setQrTool);
#endif
    connect(&toolPalette, &ScreenshotToolPalette::showOriginalImageRequested, this,
            [this](bool show) { m_commands.setShowOriginalImage(show); });
    connect(&toolPalette, &ScreenshotToolPalette::recognitionModelChanged, this,
            [this](const QString& selection) { m_commands.setRecognitionModel(selection); });
    connect(&toolPalette, &ScreenshotToolPalette::textEditRequested, this,
            [this]() { m_commands.toggleTextEditing(); });
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(&toolPalette, &ScreenshotToolPalette::textTranslateRequested, this,
            [this]() { m_commands.toggleTextTranslation(); });
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(&toolPalette, &ScreenshotToolPalette::jumpToTranslationPageRequested, this,
            [this]() { m_commands.jumpToTranslationPage(); });
#endif
    connect(&toolPalette, &Palette::copyAfterRecognitionClicked, this,
            [this, &toolPalette](bool checked) {
                if (checked) {
                    // Preserve the saved state, including shortcut-only, until confirmation.
                    toolPalette.setCopyAfterRecognitionState(copyAfterRecognitionState());
                    m_commands.enableCopyAfterRecognitionFromToolbar();
                    return;
                }
                const snow_shot::storage::ScreenshotSettings settings;
                if (!settings.setAutoExecuteAfterTextRecognition(QStringLiteral("no_action")))
                    toolPalette.setCopyAfterRecognitionState(copyAfterRecognitionState());
            });
    connect(&toolPalette, &ScreenshotToolPalette::textResetRequested, this,
            [this]() { m_commands.resetTextEditing(); });
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(&toolPalette, &ScreenshotToolPalette::textSettingsRequested, this,
            [this]() { m_commands.openTextTranslationSettings(); });
#endif
    connect(&toolPalette, &ScreenshotToolPalette::textCaseConversionRequested, this,
            [this](snow_shot::OcrCaseConversion conversion) {
                m_commands.convertTextCase(conversion);
            });
    connect(&toolPalette, &ScreenshotToolPalette::textFormattingRequested, this,
            [this](const QString& value) { m_commands.applyTextFormatting(value); });
    connect(&toolPalette, &ScreenshotToolPalette::textPunctuationRequested, this,
            [this](const QString& value) { m_commands.applyTextPunctuation(value); });
    connect(&toolPalette, &ScreenshotToolPalette::textRecognitionModelRequested, this,
            [this](const QString& value, bool translate) {
                m_commands.applyTextRecognitionModel(value, translate);
            });
    connect(&toolPalette, &ScreenshotToolPalette::textTargetLanguageRequested, this,
            [this](const QString& language) { m_commands.applyTextTargetLanguage(language); });
    connect(&toolPalette, &ScreenshotToolPalette::textTranslationServicesRequested, this,
            [this] { m_commands.requestTextTranslationServices(); });
    connect(&toolPalette, &ScreenshotToolPalette::textTranslationServiceRequested, this,
            [this](const QString& service) { m_commands.applyTextTranslationService(service); });
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    connect(&toolPalette, &ScreenshotToolPalette::tableMergeRequested, this,
            [this]() { m_commands.mergeTableSelection(); });
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    connect(&toolPalette, &ScreenshotToolPalette::tableSplitRequested, this,
            [this]() { m_commands.splitTableSelection(); });
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    connect(&toolPalette, &ScreenshotToolPalette::tableResetRequested, this,
            [this]() { m_commands.resetTable(); });
    connect(&toolPalette, &ScreenshotToolPalette::openSpreadsheetFileRequested, this,
            [this]() { m_commands.openSpreadsheetFile(); });
#endif
}

void ScreenshotToolbarWindow::synchronizeJumpToTranslationPageSetting() {
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    if (ScreenshotToolPalette* toolPalette = palette()) {
        const snow_shot::storage::ExtendedFeaturesSettings settings;
        toolPalette->setJumpToTranslationPageVisible(settings.translationPageEnabled() &&
                                                     settings.jumpToTranslationPage());
    }
#endif
}

void ScreenshotToolbarWindow::connectActionCommands(ScreenshotToolPalette& toolPalette) {
    connect(&toolPalette, &ScreenshotToolPalette::screenRecordRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::startScreenRecording); });
    connect(&toolPalette, &ScreenshotToolPalette::pinRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::pinSelectionToScreen); });
    connect(&toolPalette, &ScreenshotToolPalette::pinWindowRequested, this, [this]() {
        m_commands.invoke(&ScreenshotToolbarCommandSink::pinWindowSelectionToScreen);
    });
    connect(&toolPalette, &ScreenshotToolPalette::quickSaveRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::quickSaveSelection); });
    connect(&toolPalette, &ScreenshotToolPalette::openInAnotherAppRequested, this, [this] {
        m_commands.invoke(&ScreenshotToolbarCommandSink::openSelectionInAnotherApp);
    });
    connect(&toolPalette, &ScreenshotToolPalette::airDropRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::airDropSelection); });
    connect(&toolPalette, &ScreenshotToolPalette::printRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::printSelection); });
    connect(&toolPalette, &ScreenshotToolPalette::cloudUploadRequested, this,
            [this] { m_commands.invoke(&ScreenshotToolbarCommandSink::uploadSelectionToCloud); });
    connect(&toolPalette, &ScreenshotToolPalette::saveRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::saveSelectionToFile); });
    connect(&toolPalette, &ScreenshotToolPalette::imageEditingRequested, this, [this] {
        m_commands.invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor);
    });
    connect(&toolPalette, &ScreenshotToolPalette::cancelRequested, this,
            [this]() { m_commands.invoke(&ScreenshotToolbarCommandSink::cancelCapture); });
    connect(&toolPalette, &ScreenshotToolPalette::copyRequested, this, [this]() {
        m_commands.invoke(&ScreenshotToolbarCommandSink::copySelectionToClipboard);
    });
}

void ScreenshotToolbarWindow::connectStyleCommands(ScreenshotToolPalette& toolPalette) {
    connect(&toolPalette, &ScreenshotToolPalette::canvasColorSamplingRequested, this,
            [this](adqt::widgets::AdColorPicker* picker) {
                m_commands.beginCanvasColorSampling(picker);
            });
    connect(&toolPalette, &ScreenshotToolPalette::sendSelectionToBackRequested, this,
            [this]() { m_commands.reorderSelectedElements(SnowCanvasSelectionOrder::SendToBack); });
    connect(&toolPalette, &ScreenshotToolPalette::sendSelectionBackwardRequested, this, [this]() {
        m_commands.reorderSelectedElements(SnowCanvasSelectionOrder::SendBackward);
    });
    connect(&toolPalette, &ScreenshotToolPalette::bringSelectionForwardRequested, this, [this]() {
        m_commands.reorderSelectedElements(SnowCanvasSelectionOrder::BringForward);
    });
    connect(&toolPalette, &ScreenshotToolPalette::bringSelectionToFrontRequested, this, [this]() {
        m_commands.reorderSelectedElements(SnowCanvasSelectionOrder::BringToFront);
    });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionLeftRequested, this, [this]() {
        m_commands.alignSelectedElements(SnowCanvasSelectionAlignment::AlignLeft);
    });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionCenterHorizontallyRequested, this,
            [this]() {
                m_commands.alignSelectedElements(
                    SnowCanvasSelectionAlignment::AlignCenterHorizontally);
            });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionRightRequested, this, [this]() {
        m_commands.alignSelectedElements(SnowCanvasSelectionAlignment::AlignRight);
    });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionTopRequested, this,
            [this]() { m_commands.alignSelectedElements(SnowCanvasSelectionAlignment::AlignTop); });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionCenterVerticallyRequested, this,
            [this]() {
                m_commands.alignSelectedElements(
                    SnowCanvasSelectionAlignment::AlignCenterVertically);
            });
    connect(&toolPalette, &ScreenshotToolPalette::alignSelectionBottomRequested, this, [this]() {
        m_commands.alignSelectedElements(SnowCanvasSelectionAlignment::AlignBottom);
    });
    connect(&toolPalette, &ScreenshotToolPalette::distributeSelectionHorizontallyRequested, this,
            [this]() {
                m_commands.alignSelectedElements(
                    SnowCanvasSelectionAlignment::DistributeHorizontally);
            });
    connect(&toolPalette, &ScreenshotToolPalette::distributeSelectionVerticallyRequested, this,
            [this]() {
                m_commands.alignSelectedElements(
                    SnowCanvasSelectionAlignment::DistributeVertically);
            });
    connect(&toolPalette, &ScreenshotToolPalette::selectionOpacityChanged, this,
            [this](qreal opacity) { m_commands.setSelectedElementsOpacity(opacity); });
    connect(&toolPalette, &ScreenshotToolPalette::duplicateSelectionRequested, this,
            [this]() { m_commands.duplicateSelectedElements(); });
    connect(&toolPalette, &ScreenshotToolPalette::deleteSelectionRequested, this,
            [this]() { m_commands.deleteSelectedElements(); });
    // The reset button clears every element as a single undoable history entry
    // instead of wiping the document and its history.
    connect(&toolPalette, &ScreenshotToolPalette::resetCanvasRequested, this,
            [this]() { m_commands.deleteAllElements(); });

    connect(&toolPalette, &ScreenshotToolPalette::autoFilterCategoryRequested, this,
            [this](const QString& category) { m_commands.fillAutoFilterCategory(category); });

    connect(&toolPalette, &ScreenshotToolPalette::watermarkPreviewChanged, this,
            [this](const SnowCanvasWatermarkConfig& config) {
                m_commands.previewWatermarkFromToolbar(config);
            });

    connect(&toolPalette, &ScreenshotToolPalette::spotlightPreviewChanged, this,
            [this](const SnowCanvasSpotlightConfig& config) {
                m_commands.previewSpotlightFromToolbar(config);
            });
}

void ScreenshotToolbarWindow::connectSequenceNumberCommands(ScreenshotToolPalette& toolPalette) {
    connect(&toolPalette, &ScreenshotToolPalette::sequenceNumberDecrementRequested, this,
            [this]() { m_commands.decrementSelectedSequenceNumbers(); });
    connect(&toolPalette, &ScreenshotToolPalette::sequenceNumberIncrementRequested, this,
            [this]() { m_commands.incrementSelectedSequenceNumbers(); });
    connect(&toolPalette, &ScreenshotToolPalette::sequenceNumberCreateTextRequested, this,
            [this]() { m_commands.createTextForSelectedSequenceNumber(); });
}

void ScreenshotToolbarWindow::connectScrollingScreenshotCommands(
    ScreenshotToolPalette& toolPalette) {
    toolPalette.setScrollingAutoScrollIntervalMs(
        snow_shot::storage::ScreenshotSettings().scrollingAutoScrollIntervalMs());
    toolPalette.setScrollingCaptureInterface(
        snow_shot::storage::ScreenshotSettings().captureUiInScrollingScreenshot());
    connect(&toolPalette, &ScreenshotToolPalette::scrollingAutoScrollIntervalMsChanged, this,
            [this, &toolPalette](int milliseconds) {
                const snow_shot::storage::ScreenshotSettings settings;
                if (!settings.setScrollingAutoScrollIntervalMs(milliseconds)) {
                    milliseconds = settings.scrollingAutoScrollIntervalMs();
                    toolPalette.setScrollingAutoScrollIntervalMs(milliseconds);
                }
                m_commands.setScrollingScreenshotAutoScrollIntervalMs(milliseconds);
            });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingCaptureInterfaceChanged, this,
            [&toolPalette](bool enabled) {
                const snow_shot::storage::ScreenshotSettings settings;
                if (!settings.setCaptureUiInScrollingScreenshot(enabled))
                    toolPalette.setScrollingCaptureInterface(
                        settings.captureUiInScrollingScreenshot());
            });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingImageSplittingRequested, this,
            [this]() { m_commands.splitScrollingScreenshot(); });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingSelectionMoveStarted, this,
            [this](ScreenshotScrollingRecognitionMode axis, QPointF position) {
                m_commands.beginScrollingSelectionMove(axis, position);
            });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingSelectionMoveUpdated, this,
            [this](QPointF position) { m_commands.updateScrollingSelectionMove(position); });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingSelectionMoveFinished, this,
            [this]() { m_commands.endScrollingSelectionMove(); });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingAutoScrollChanged, this,
            [this](bool enabled) { m_commands.setScrollingScreenshotAutoScroll(enabled); });
    connect(
        &toolPalette, &ScreenshotToolPalette::scrollingAutoScrollReversedChanged, this,
        [this](bool reversed) { m_commands.setScrollingScreenshotAutoScrollReversed(reversed); });
    connect(&toolPalette, &ScreenshotToolPalette::scrollingRecognitionModeChanged, this,
            [this](ScreenshotScrollingRecognitionMode mode) {
                m_commands.setScrollingScreenshotRecognitionMode(mode);
            });
}

void ScreenshotToolbarWindow::resetForNewCapture() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("window.reset_for_new_capture");
    cancelDrag();
    m_manuallyDragged = false;
    resetPhysicalSizeInvariant();
    if (ScreenshotToolPaletteHost* host = paletteHost()) {
        const QSignalBlocker blocker(host);
        host->setScaleContext(adqt::widgets::AdControlScaleContext::fromDprsAndContentScale(
            1.0, 1.0, paletteScaleMultiplier()));
        host->setShadowMargins(ScreenshotToolPaletteHost::defaultShadowMargins());
        setStyleToolbarAboveMain(false);
        host->setStyleToolbarVisible(false);
        host->resetStyleState();
        host->setScrollingScreenshotMode(false);
        host->setActiveTool(ScreenshotToolPalette::Tool::Move);
    }
    setHistoryState(SnowCanvasHistoryState{});
    m_rememberedDrawingToolRestorePending = true;
    if (ScreenshotToolPalette* toolPalette = palette()) {
        // A detached copy or an inactive recognition view can finish without
        // publishing its final state to this reused toolbar.
        toolPalette->resetRecognitionState();
        toolPalette->setSelectionToolbarHidden(
            snow_shot::storage::ScreenshotUiSettings().selectionToolbarHidden());
        toolPalette->setQrCodeState(false, true);
    }
    prepareForDisplay();
}

void ScreenshotToolbarWindow::setScrollingScreenshotMode(bool enabled) {
    ScreenshotToolPaletteHost* host = paletteHost();
    if (host == nullptr || host->palette() == nullptr) {
        return;
    }

    const bool changed = host->palette()->scrollingScreenshotMode() != enabled;
    if (!changed) {
        prepareForDisplay();
        return;
    }

    host->setScrollingScreenshotMode(enabled);
    prepareForDisplay();
    if (!m_manuallyDragged) {
        m_commands.repositionToolbarForPresentationChange();
    }
}

void ScreenshotToolbarWindow::setScreenshotRegionType(ScreenshotRegionType type) {
    if (auto* toolPalette = palette()) {
        toolPalette->setScreenshotRegionType(type);
    }
}

void ScreenshotToolbarWindow::setSelectionBackgroundOpacityState(int percent, bool available) {
    if (auto* toolPalette = palette())
        toolPalette->setSelectionBackgroundOpacityState(percent, available);
}

void ScreenshotToolbarWindow::setSelectionBackgroundBlurPercent(int percent) {
    if (auto* toolPalette = palette())
        toolPalette->setSelectionBackgroundBlurPercent(percent);
}

void ScreenshotToolbarWindow::setLayoutCompactionState(ScreenshotLayoutCompaction options,
                                                       bool available, bool canvasUsesPoints) {
    if (auto* toolPalette = palette())
        toolPalette->setLayoutCompactionState(options, available, canvasUsesPoints);
}

void ScreenshotToolbarWindow::setActiveTool(ScreenshotToolPalette::Tool tool) {
    // An explicit tool set supersedes the remembered-tool restore for this capture.
    m_rememberedDrawingToolRestorePending = false;
    auto* toolPalette = palette();
    if (!toolPalette || toolPalette->activeTool() == tool)
        return;

    const QPointer<ScreenshotToolbarWindow> self(this);
    toolPalette->setActiveTool(tool);
    if (self && !m_manuallyDragged && palette() && palette()->activeTool() == tool)
        m_commands.repositionToolbarForContentChange();
}

void ScreenshotToolbarWindow::setRecaptureBusy(bool busy) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setRecaptureBusy(busy);
    }
}

void ScreenshotToolbarWindow::synchronizeCursorState() {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setCursorVisible(m_commands.screenshotCursorVisible());
        toolPalette->setCursorAvailable(m_commands.screenshotCursorAvailable());
    }
}

bool ScreenshotToolbarWindow::activateDrawingShortcut(const QString& toolId) {
    ScreenshotToolPalette* toolPalette = palette();
    return toolPalette != nullptr && toolPalette->activateDrawingShortcut(toolId);
}

void ScreenshotToolbarWindow::restoreRememberedDrawingTool() {
    if (!m_rememberedDrawingToolRestorePending) {
        return;
    }
    m_rememberedDrawingToolRestorePending = false;
    if (ScreenshotToolPalette* toolPalette = palette()) {
        static_cast<void>(toolPalette->activateRememberedDrawingTool());
    }
}

void ScreenshotToolbarWindow::suppressRememberedDrawingTool() {
    m_rememberedDrawingToolRestorePending = false;
}

void ScreenshotToolbarWindow::setHistoryState(const SnowCanvasHistoryState& state) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setHistoryState(state);
    }
}

void ScreenshotToolbarWindow::setStyleToolbarState(const SnowCanvasStyleToolbarState& state) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setStyleToolbarState(state);
    }
}

void ScreenshotToolbarWindow::setWatermarkConfig(const SnowCanvasWatermarkConfig& config) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setWatermarkConfig(config);
    }
}

void ScreenshotToolbarWindow::setSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    if (ScreenshotToolPalette* toolPalette = palette()) {
        toolPalette->setSpotlightConfig(config);
    }
}

void ScreenshotToolbarWindow::setRecognitionEnabled(bool enabled) {
    if (auto* tools = palette()) {
        tools->setOcrEnabled(enabled);
        tools->setTableEnabled(enabled);
        tools->setQrEnabled(enabled);
    }
}

void ScreenshotToolbarWindow::setPlacementContext(QScreen* screen, const QRect& logicalBounds,
                                                  const QRect& physicalBounds,
                                                  bool preserveSurface) {
    m_placementScreen = screen;
    m_movementLogicalBounds = logicalBounds;
    m_movementPhysicalBounds = physicalBounds;
    // The platform moves the window across screens during a grabbed gesture. An explicit
    // QWindow::setScreen can recreate its surface and interrupt that grab.
    ScreenshotFloatingToolPaletteWindow::setPlacementContext(
        preserveSurface ? nullptr : screen, logicalBounds, physicalBounds, preserveSurface);
}

void ScreenshotToolbarWindow::setMovementBounds(const QRect& logicalBounds,
                                                const QRect& physicalBounds) {
    setPlacementContext(m_placementScreen, logicalBounds, physicalBounds);
    if (isVisible()) {
        const QPoint constrainedPosition = constrainedContentPosition(contentPosition());
        moveContentTo(constrainedPosition);
    }
}

void ScreenshotToolbarWindow::resetPositionForSelection(const QPoint& position) {
    moveContentTo(position);
    m_manuallyDragged = false;
}
