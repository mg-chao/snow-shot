#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTE_H

#include "snow_shot/presentation/screenshotocrtextedit.h"
#include "snow_shot/presentation/recordingkeyboardoptions.h"
#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/presentation/screenshotselectiondisplayunit.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include "snow_shot/imagecropeffect.h"
#include "snow_shot/presentation/screenshotrecognitionmodel.h"
#include "snow_shot/presentation/screenshotrecognitiontoolbarstate.h"
#include "icon_core.h"
#include "widgets/control_scale.h"
#include "snow_draw_qt/snow_canvas_style_edit.h"
#include "snow_shot/presentation/screenshotdefaultstyles.h"
#include "snow_shot/image/screenshotregiongeometry.h"
#include "snow_shot/image/screenshotlayoutcompaction.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotscrollingtypes.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QColor>
#include <QDateTime>
#include <QMargins>
#include <QHash>
#include <QJsonArray>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <array>
#include <memory>
#include <functional>
#include <initializer_list>
#include <optional>

class QAbstractButton;
class QFrame;
class QEvent;
class QHideEvent;
class QBoxLayout;
class QLabel;
class QPaintEvent;
class QSpacerItem;
class QWheelEvent;

namespace adqt::widgets {
class AdButton;
class AdCheckbox;
class AdColorPicker;
class AdPopover;
class AdModal;
class AdForm;
class AdFormItem;
class AdAlert;
class AdInputNumber;
class AdRadio;
class AdRadioButtonGroup;
class AdSelect;
class AdSlider;
} // namespace adqt::widgets

namespace snow_shot::presentation {
class ImageCropControls;
class PaletteWheelRouter;
class ScreenshotToolPaletteColorPresets;
class ScreenshotToolPaletteColorEditor;
} // namespace snow_shot::presentation

class RecordingAudioGainPopover;
class ScreenshotToolPaletteStyleControls;
struct ScreenshotToolPaletteStyleFamilyHost;
class ScreenshotToolbarMainPanel;
class IconNumericValuePreviewButton;
struct ScreenshotToolPaletteNumericSliderConfig;

class ScreenshotToolPalette final : public QWidget,
                                    public adqt::widgets::AdControlScaleParticipant {
    Q_OBJECT

  public:
    enum class Tool {
        Move,
        Select,
        Shape,
        Arrow,
        Line,
        Brush,
        RectangleHighlight,
        Highlight = RectangleHighlight,
        BrushHighlight,
        Eraser,
        RectangleFilter,
        Filter = RectangleFilter,
        Watermark,
        Text,
        SequenceNumber,
        Ocr,
        TextTranslation,
        Table,
        Qr,
        ScrollingScreenshot,
        BrushFilter,
        Spotlight,
        Markdown,
        Html,
        AutoFilter,
        Latex,
        RectangleEraser,
        BrushEraser,
        Distance,
        Angle,
        Magnifier,
        SpeechBubble,
        Bracket,
        Document,
        SmartEraser,
    };

    [[nodiscard]] static constexpr bool isEraserVariant(Tool tool) {
        return tool == Tool::Eraser || tool == Tool::RectangleEraser || tool == Tool::BrushEraser ||
               tool == Tool::SmartEraser;
    }

    enum class MoveToolPresentation {
        EditSelection,
        ResizeWindow,
        Pan,
    };

    enum class RecordingState {
        Idle,
        Recording,
        Paused,
    };

    enum class RecordingCommand { Start, Stop, Pause, Resume, Copy, Save, Trim, Close, OpenFolder };

    enum class RecordingBusyOperation {
        None,
        Starting,
        Stopping,
        Copying,
        CountingDown,
    };

    class RecordingSessionStatus {
      public:
        [[nodiscard]] bool allows(RecordingCommand command, bool trimming, bool trimBusy) const {
            if (command == RecordingCommand::Close || command == RecordingCommand::OpenFolder)
                return true;
            if (busy() || trimBusy)
                return false;
            switch (command) {
            case RecordingCommand::Start:
                return state() == RecordingState::Idle;
            case RecordingCommand::Pause:
                return !trimming && state() == RecordingState::Recording;
            case RecordingCommand::Resume:
                return !trimming && state() == RecordingState::Paused;
            case RecordingCommand::Stop:
                return !trimming && state() != RecordingState::Idle;
            case RecordingCommand::Copy:
            case RecordingCommand::Trim:
            case RecordingCommand::Save:
                return trimming || state() != RecordingState::Idle;
            default:
                return false;
            }
        }
        [[nodiscard]] static RecordingSessionStatus idle() {
            return RecordingSessionStatus(RecordingState::Idle, RecordingBusyOperation::None);
        }
        [[nodiscard]] static RecordingSessionStatus starting() {
            return RecordingSessionStatus(RecordingState::Idle, RecordingBusyOperation::Starting);
        }
        [[nodiscard]] static RecordingSessionStatus countingDown() {
            return RecordingSessionStatus(RecordingState::Idle,
                                          RecordingBusyOperation::CountingDown);
        }
        [[nodiscard]] static RecordingSessionStatus recording() {
            return RecordingSessionStatus(RecordingState::Recording, RecordingBusyOperation::None);
        }
        [[nodiscard]] static RecordingSessionStatus paused() {
            return RecordingSessionStatus(RecordingState::Paused, RecordingBusyOperation::None);
        }
        [[nodiscard]] static RecordingSessionStatus stopping() {
            return RecordingSessionStatus(RecordingState::Recording,
                                          RecordingBusyOperation::Stopping);
        }
        [[nodiscard]] static RecordingSessionStatus pausedStopping() {
            return RecordingSessionStatus(RecordingState::Paused, RecordingBusyOperation::Stopping);
        }
        [[nodiscard]] static RecordingSessionStatus copying() {
            return RecordingSessionStatus(RecordingState::Recording,
                                          RecordingBusyOperation::Copying);
        }
        [[nodiscard]] static RecordingSessionStatus pausedCopying() {
            return RecordingSessionStatus(RecordingState::Paused, RecordingBusyOperation::Copying);
        }
        [[nodiscard]] static RecordingSessionStatus fromState(RecordingState state) {
            switch (state) {
            case RecordingState::Recording:
                return recording();
            case RecordingState::Paused:
                return paused();
            case RecordingState::Idle:
                return idle();
            }
            return idle();
        }

        [[nodiscard]] RecordingSessionStatus finishing(bool copyToClipboard) const {
            if (m_state == RecordingState::Idle || busy()) {
                return *this;
            }
            if (copyToClipboard) {
                return m_state == RecordingState::Paused ? pausedCopying() : copying();
            }
            return m_state == RecordingState::Paused ? pausedStopping() : stopping();
        }

        [[nodiscard]] RecordingState state() const {
            return m_state;
        }
        [[nodiscard]] RecordingBusyOperation busyOperation() const {
            return m_busyOperation;
        }
        [[nodiscard]] bool busy() const {
            return m_busyOperation != RecordingBusyOperation::None;
        }
        [[nodiscard]] bool operator==(const RecordingSessionStatus& other) const {
            return m_state == other.m_state && m_busyOperation == other.m_busyOperation;
        }
        [[nodiscard]] bool operator!=(const RecordingSessionStatus& other) const {
            return !(*this == other);
        }

      private:
        explicit RecordingSessionStatus(RecordingState state, RecordingBusyOperation busyOperation)
            : m_state(state), m_busyOperation(busyOperation) {}

        RecordingState m_state;
        RecordingBusyOperation m_busyOperation;
    };

    enum class ActionFamily {
        Move,
        Selection,
        TextRecognition,
        TableRecognition,
        ScrollingRecognition,
        ImageConversion,
    };

    enum class MaterializationState {
        Uninitialized,
        Constructing,
        Ready,
    };

    enum Action {
        NoActions = 0,
        PinAction = 1 << 0,
        CancelAction = 1 << 1,
        CopyAction = 1 << 2,
        ConfirmAction = 1 << 3,
    };
    Q_DECLARE_FLAGS(Actions, Action)

    struct Options {
        // Keep the parent surface behind the margins when embedded in an opaque window.
        bool preserveParentBackground = false;
        bool showDragHandle = false;
        bool showHistoryActions = false;
        // The host confirms tool requests through setActiveTool() after dispatch.
        bool hostSelectsTool = false;
        bool showMoveTool = false;
        bool enableMoveOptionsToolbar = false;
        MoveToolPresentation moveToolPresentation = MoveToolPresentation::EditSelection;
        bool showSelectTool = true;
        bool showShapeTool = true;
        bool showSpeechBubbleTool = true;
        bool showArrowTool = true;
        bool showDistanceTool = true;
        bool showAngleTool = true;
        bool showBracketTool = true;
        bool showLineTool = false;
        bool showBrushTool = false;
        bool showHighlightTool = false;
        bool showRectangleHighlightTool = false;
        bool showBrushHighlightTool = false;
        bool showSpotlightTool = false;
        bool showMagnifierTool = false;
        bool showEraserTool = false;
        bool showFilterTool = false;
        bool showWatermarkTool = false;
        bool showTextTool = false;
        bool showSequenceNumberTool = false;
        bool showOcrTool = false;
        bool showCopyAfterRecognition = false;
        bool showTextTranslationTool = false;
        bool showTableTool = false;
        bool showQrTool = false;
        bool showImageConversionTools = false;
        bool showScrollingScreenshotTool = false;
        bool showGlobalCanvasActions = false;
        bool showSaveButton = false;
        bool showImageEditingAction = false;
        bool showOpenInAnotherAppAction = false;
        bool showAirDropButton = false;
        bool saveButtonWithResultActions = false;
        bool copyButtonWithNeutralIcon = false;
        bool showScreenRecordButton = false;
        bool showRecordingControls = false;
        bool recordingDrawingMode = false;
        Qt::WindowModality dialogModality = Qt::WindowModal;
        bool showTrailingDragHandle = false;
        bool enableStyleToolbar = true;
        bool separatorAfterSelect = false;
        bool separatorBeforeShape = false;
        bool separatorBeforeConfirm = false;
        bool showDrawingModeShortcutOnConfirm = false;
        Actions actions = NoActions;
        std::optional<snow_shot::storage::ScreenshotToolbarLayout> toolbarLayout;
        snow_shot::storage::ScreenshotToolbarLayoutKind actionToolsLayoutKind =
            snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
        std::optional<snow_shot::storage::ScreenshotToolbarLayout> actionToolsLayout;
        SnowCanvasStyleDefaults styleDefaults =
            snow_shot::presentation::screenshotCanvasStyleDefaults();
        std::function<QDateTime()> watermarkTemplateClock;
    };

    explicit ScreenshotToolPalette(const Options& options, QWidget* parent = nullptr);
    ~ScreenshotToolPalette() override;

    QWidget* mainPanel() const;
    QWidget* actionPanel() const;
    QWidget* stylePanel() const;
    QWidget* recordingExportSettingsPanel() const;
    QWidget* recordingTrimPanel() const;
    QWidget* dragHandle() const;
    QWidget* trailingDragHandle() const;
    QSize contentSizeHint() const;
    QRect occupiedContentRect() const;
    QRect visualContentRect() const;
    QRect fullContentRect() const;
    QRect bottomPlacementContentRect() const;
    QRect topPlacementContentRect() const;
    QRect topRightMainToolbarContentRect() const;
    QRect mainToolbarContentRect() const;
    ScreenshotToolbarPlacementSnapshot placementSnapshot() const;
    QPoint contentOffset() const;
    void prepareForDisplay();
    void resetStyleState();
    void setCreationStyleDefaults(const SnowCanvasStyleDefaults& defaults);
    void setSharedCreationColor(const std::optional<QColor>& color);
    [[nodiscard]] SnowCanvasStyleDefaults creationStyleDefaults() const;
    void rememberTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults);
    void rememberStyleEdit(const SnowCanvasStyleEdit& edit);
    void setStyleEditHandler(std::function<bool(const SnowCanvasStyleEdit&)> handler);
    void setStylePreviewHandlers(std::function<bool(const SnowCanvasStyleEdit&)> preview,
                                 std::function<bool()> finish, std::function<void()> cancel);
    void cancelStylePreviews();
    void releaseCapturePopups();
    bool setShadowMargins(const QMargins& margins);
    bool setPhysicalScale(qreal scale);
    bool setScaleContext(const adqt::widgets::AdControlScaleContext& context);
    void prepareControlScale(const adqt::widgets::AdControlScaleContext& context) override;
    void commitControlScale(const adqt::widgets::AdControlScaleContext& context) override;
    void finishControlScale(const adqt::widgets::AdControlScaleContext& context) override;
    qreal physicalScale() const;
    void setToolbarLayout(const snow_shot::storage::ScreenshotToolbarLayout& layout);
    void setActionToolsLayout(const snow_shot::storage::ScreenshotToolbarLayout& layout);
    bool stepStrokeWidth(int direction);
    bool stepSelectionOpacity(int direction);
    bool stepSpotlightOpacity(int direction);
    bool stepMagnifierFactor(int direction);
    bool stepFilterIntensity(int direction);
    void setAutoFilterAvailable(bool available);
    bool stepBrushFilterStrokeWidth(int direction);
    bool stepBrushEraserStrokeWidth(int direction);
    bool stepWatermarkFontSize(int direction);
    void setStyleToolbarAboveMain(bool above);
    void setStyleToolbarVisible(bool visible);
    bool styleToolbarVisible() const;
    bool actionToolbarVisible() const;
    void setMoveOptionsToolbarVisible(bool visible);
    bool recordingExportSettingsVisible() const;
    void setActiveTool(Tool tool);
    void refreshShortcutTooltips();
    void setScreenshotShortcutContext(snow_shot::shortcuts::LocalShortcutContext context);
    void setGlobalCanvasClickThrough(bool enabled);
    void setGlobalCanvasLaserPointer(bool enabled);
    [[nodiscard]] static std::optional<Tool> drawingShortcutTool(const QString& toolId);
    [[nodiscard]] bool toolOptionsShortcutContext() const;
    [[nodiscard]] snow_shot::shortcuts::LocalShortcutContext recordingShortcutContext() const;
    [[nodiscard]] bool canActivateDrawingShortcut(const QString& toolId) const;
    [[nodiscard]] bool canActivateScreenshotShortcut(const QString& actionId);
    [[nodiscard]] bool activateDrawingShortcut(const QString& toolId);
    [[nodiscard]] bool activateToolShortcut(Tool tool);
    [[nodiscard]] bool activateScreenshotShortcut(const QString& actionId);
    [[nodiscard]] bool activateRememberedDrawingTool();
    void setScrollingAutoScrollIntervalMs(int milliseconds);
    [[nodiscard]] int scrollingAutoScrollIntervalMs() const;
    void setScrollingCaptureInterface(bool enabled);
    void setCursorVisible(bool enabled);
    void setCursorAvailable(bool available);
    void setScreenshotRegionType(ScreenshotRegionType type);
    void setSelectionBackgroundOpacityState(int percent, bool available);
    void setSelectionBackgroundBlurPercent(int percent);
    void setLayoutCompactionState(ScreenshotLayoutCompaction options, bool available,
                                  bool canvasUsesPoints);
    [[nodiscard]] ScreenshotLayoutCompaction layoutCompaction() const {
        return m_layoutCompaction;
    }
    [[nodiscard]] bool cursorVisible() const;
    void setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit);
    void setSelectionToolbarHidden(bool hidden);
    [[nodiscard]] bool selectionToolbarHidden() const;
    void setRecaptureBusy(bool busy);
    void setCloudUploadBusy(bool busy);
    void setQrCodeState(bool available, bool visible, const QString& error = {});
    [[nodiscard]] bool recaptureBusy() const;
    void clearActiveTool();
    [[nodiscard]] std::optional<Tool> activeTool() const;
    void setHistoryState(const SnowCanvasHistoryState& state);
    void setImageEditingMode(snow_shot::presentation::ImageEditingMode mode,
                             const snow_shot::ImageCropEffect& cropEffect);
    void setScrollingScreenshotMode(bool enabled);
    [[nodiscard]] bool scrollingScreenshotMode() const;
    void setImageAvailability(ScreenshotImageAvailability availability);
    void setScrollingRecognitionMode(ScreenshotScrollingRecognitionMode mode);
    [[nodiscard]] ScreenshotScrollingRecognitionMode scrollingRecognitionMode() const;
    SnowCanvasShapeStyle rectangleStyle() const;
    void setRectangleStyle(const SnowCanvasShapeStyle& style);
    void setStyleToolbarState(const SnowCanvasStyleToolbarState& state);
    void setWatermarkConfig(const SnowCanvasWatermarkConfig& config);
    void restoreWatermarkContentForActivation(const SnowCanvasWatermarkConfig& current);
    void setWatermarkTemplateModalOwnerWindow(QWidget* owner);
    void setDrawTemplateCallbacks(std::function<QByteArray()> selectedPayload,
                                  std::function<void(const QByteArray&)> insertPayload);
    void setSpotlightConfig(const SnowCanvasSpotlightConfig& config);
    void setSelectionOpacity(qreal opacity, bool mixed = false);
    void installWheelFilters(QObject* receiver, QWidget* scope = nullptr);
    bool handleToolbarWheel(QWheelEvent* event, const QWidget* receiver = nullptr);
    void resetAngleWheelInput();
    [[nodiscard]] bool canActivateRecordingShortcut(const QString& actionId) const;
    bool activateRecordingShortcut(const QString& actionId);
    void setRecordingState(RecordingState state);
    void setRecordingSession(RecordingSessionStatus status);
    [[nodiscard]] RecordingSessionStatus recordingSession() const;
    [[nodiscard]] RecordingBusyOperation recordingBusyOperation() const;
    [[nodiscard]] bool recordingBusy() const;
    void setRecordingDuration(qint64 durationMilliseconds);
    void setRecordingTrimPanel(QWidget* panel, bool busy);
    void setRecordingMicrophoneEnabled(bool enabled);
    void setRecordingSystemAudioEnabled(bool enabled);
    void setRecordingMicrophoneGainDb(int gainDb);
    void setRecordingSystemAudioGainDb(int gainDb);
    RecordingAudioGainPopover* recordingAudioGainPopover(bool microphone) const;
    void closeRecordingAudioGainPopovers();
    void setRecordingOutputFormat(const QString& format);
    [[nodiscard]] QString recordingOutputFormat() const;
    void setRecordingPostProcessingEnabled(bool enabled);
    [[nodiscard]] bool recordingPostProcessingEnabled() const;
    void setRecordingPostProcessingEffect(const QString& effect);
    [[nodiscard]] QString recordingPostProcessingEffect() const;
    void setRecordingProgressBarSize(int size);
    [[nodiscard]] int recordingProgressBarSize() const;
    void setRecordingProgressBarColor(const QColor& color);
    [[nodiscard]] QColor recordingProgressBarColor() const;
    void setRecordingMouseTrailDurationMs(int value);
    [[nodiscard]] int recordingMouseTrailDurationMs() const;
    void setRecordingMouseEffectsFrameRate(int fps);
    [[nodiscard]] int recordingMouseEffectsFrameRate() const;
    void setRecordingStartDelaySeconds(int seconds);
    [[nodiscard]] int recordingStartDelaySeconds() const;
    void setRecordingSettingsOwnerWindow(QWidget* owner);
    void setRecordingFollowMouseEnabled(bool enabled);
    [[nodiscard]] bool recordingFollowMouseEnabled() const;
    void setRecordingFollowMouseOptions(bool smoothMovement, bool reduceJitter,
                                        bool optimizeFullScreen);
    [[nodiscard]] adqt::widgets::AdPopover* recordingFollowMousePopover() const;
    void setRecordingWebcamEnabled(bool enabled);
    [[nodiscard]] bool recordingWebcamEnabled() const;
    void setRecordingWebcamSize(int size);
    [[nodiscard]] int recordingWebcamSize() const;
    void setRecordingWebcamFrameRate(int fps);
    [[nodiscard]] int recordingWebcamFrameRate() const;
    void setRecordingWebcamShape(const QString& shape);
    [[nodiscard]] QString recordingWebcamShape() const;
    void setRecordingKeyboardOptions(snow_shot::presentation::RecordingKeyboardOptions options);
    [[nodiscard]] snow_shot::presentation::RecordingKeyboardOptions
    recordingKeyboardOptions() const;
    adqt::widgets::AdPopover* recordingKeyboardPopover() const;
    void setRecordingMouseTrailColor(const QColor& color);
    [[nodiscard]] QColor recordingMouseTrailColor() const;
    void setRecordingMouseClickColor(const QColor& color);
    [[nodiscard]] QColor recordingMouseClickColor() const;
    void setRecordingMouseHighlightEnabled(bool value);
    [[nodiscard]] bool recordingMouseHighlightEnabled() const;
    void setRecordingRecordMouseClicks(bool value);
    void setRecordingRecordMouseScrolling(bool value);
    [[nodiscard]] bool recordingRecordMouseClicks() const;
    [[nodiscard]] bool recordingRecordMouseScrolling() const;
    void setRecordingMouseHighlightColor(const QColor& value);
    [[nodiscard]] QColor recordingMouseHighlightColor() const;
    void setRecordingMouseHighlightRadius(int value);
    [[nodiscard]] int recordingMouseHighlightRadius() const;
    void setRecordingCursorVisible(bool visible);
    [[nodiscard]] bool recordingCursorVisible() const;
    void resetRecognitionState();
    void setOcrEnabled(bool enabled);
    void setTableEnabled(bool enabled);
    void setQrEnabled(bool enabled);
    void setImageConversionEnabled(bool enabled);
    void setLatexEnabled(bool enabled);
    void setRecognitionProgress(const ScreenshotRecognitionProgress& progress);
    void setRecognitionModelState(Tool tool, const ScreenshotRecognitionModelState& state);
    void setLatexEditingState(const ScreenshotRecognitionLatexState& state);
    void setTableEditingState(const ScreenshotRecognitionTableState& state);
    void setShowOriginalImage(bool show);
    void setOriginalImageToggleEnabled(bool enabled);
    [[nodiscard]] bool ownsTextFormattingPopup(QWidget* widget) const;
    void setRecognitionTextState(const ScreenshotRecognitionTextState& state);
    void setCopyAfterRecognitionState(Qt::CheckState state);
    void setJumpToTranslationPageVisible(bool visible);
    void setTextTargetLanguage(const QString& language);
    void setTextTranslationServices(const QVector<SnowShotChatModel>& models,
                                    const QString& selection, bool loading);
    [[nodiscard]] bool ensureActionFamily(ActionFamily family);
    [[nodiscard]] bool ensureStyleFamily(Tool tool);

#if defined(SNOW_SHOT_TEST_HOOKS)
    struct StyleReconcileStats {
        int retained = 0;
        int created = 0;
        int destroyed = 0;
    };

    [[nodiscard]] std::optional<Tool> activeToolForTests() const;
    [[nodiscard]] quint64 styleStateNoopCountForTests() const;
    [[nodiscard]] quint64 propertyGroupRefreshCountForTests() const;
    [[nodiscard]] quint64 layoutCommitCountForTests() const;
    [[nodiscard]] SnowCanvasStyleDefaults styleStateForTests() const;
    [[nodiscard]] MaterializationState actionFamilyStateForTests(ActionFamily family) const;
    [[nodiscard]] MaterializationState styleFamilyStateForTests(Tool tool) const;
    [[nodiscard]] StyleReconcileStats lastStyleReconcileStatsForTests() const;
    [[nodiscard]] qsizetype loadedDrawTemplateCountForTests() const;
    // Null until the recording effect settings dialog has been built, and null
    // again once it closes. Lets tests assert absence without waiting for the
    // deferred deletion to run.
    [[nodiscard]] adqt::widgets::AdModal* recordingEffectSettingsModalForTests() const;
#endif

  signals:
    void globalCanvasClickThroughRequested();
    void globalCanvasLaserPointerRequested();
    void globalCanvasExitRequested();
    void undoRequested();
    void redoRequested();
    void moveRequested();
    void imageEditingStripToolRequested(snow_shot::presentation::ImageEditingMode mode);
    void imageCropEffectChanged(const snow_shot::ImageCropEffect& effect);
    void cursorVisibilityToggled(bool enabled);
    void recaptureRequested();
    void qrCodeVisibilityRequested(bool visible);
    void screenshotRegionTypeRequested(int type);
    void layoutCompactionChanged(bool enabled, int spacing);
    void selectionBackgroundOpacityChanged(int percent);
    void selectionBackgroundOpacityPreviewChanged(std::optional<int> percent);
    void selectionBackgroundBlurChanged(int percent);
    void selectionBackgroundBlurPreviewChanged(std::optional<int> percent);
    void selectionBackgroundOpacityWheelAdjusted(int steps);
    void selectionBackgroundBlurWheelAdjusted(int steps);
    void selectionBackgroundPreviewVisibleChanged(bool visible);
    void addScreenshotRegionRequested();
    void subtractScreenshotRegionRequested();
    void selectionDisplayUnitChanged(ScreenshotSelectionDisplayUnit unit);
    void selectionToolbarHiddenChanged(bool hidden);
    void selectRequested();
    void recordingSessionChanged();
    void recordingExportSettingsVisibleChanged(bool visible);
    void shapeRequested();
    void speechBubbleRequested();
    void arrowRequested();
    void distanceToolRequested();
    void angleToolRequested();
    void bracketToolRequested();
    void angleValueAdjustmentRequested(int steps, bool fine);
    void lineRequested();
    void brushRequested();
    void highlightRequested();
    void brushHighlightRequested();
    void spotlightRequested();
    void magnifierRequested();
    void eraserRequested();
    void rectangleEraserRequested();
    void brushEraserRequested();
    void smartEraserRequested();
    void filterRequested();
    void rectangleFilterRequested();
    void autoFilterRequested();
    void autoFilterCategoryRequested(const QString& category);
    void brushFilterRequested();
    void watermarkRequested();
    void watermarkActivated();
    void textRequested();
    void sequenceNumberRequested();
    void ocrRequested();
    void textTranslationRequested();
    void tableRequested();
    void documentRequested();
    void qrRequested();
    void latexRequested();
    void recognitionModelChanged(const QString& selection);
    void markdownRequested();
    void htmlRequested();
    void tableMergeRequested();
    void tableSplitRequested();
    void tableResetRequested();
    void openSpreadsheetFileRequested();
    void openDocumentFileRequested();
    void showOriginalImageRequested(bool show);
    void textEditRequested();
    void textTranslateRequested();
    void jumpToTranslationPageRequested();
    void copyAfterRecognitionClicked(bool checked);
    void textResetRequested();
    void textSettingsRequested();
    void textCaseConversionRequested(snow_shot::OcrCaseConversion conversion);
    void textFormattingRequested(const QString& value);
    void textPunctuationRequested(const QString& value);
    void textRecognitionModelRequested(const QString& value, bool translate);
    void textTargetLanguageRequested(const QString& language);
    void textTranslationServicesRequested();
    void textTranslationServiceRequested(const QString& service);
    void scrollingScreenshotRequested();
    void scrollingImageSplittingRequested();
    void printRequested();
    void airDropRequested();
    void openInAnotherAppRequested();
    void saveRequested();
    void imageEditingRequested();
    void cloudUploadRequested();
    void quickSaveRequested();
    void scrollingRecognitionModeChanged(ScreenshotScrollingRecognitionMode mode);
    void scrollingSelectionMoveStarted(ScreenshotScrollingRecognitionMode axis,
                                       QPointF globalPosition);
    void scrollingSelectionMoveUpdated(QPointF globalPosition);
    void scrollingSelectionMoveFinished();
    void scrollingAutoScrollChanged(bool enabled);
    void scrollingAutoScrollReversedChanged(bool reversed);
    void scrollingAutoScrollIntervalMsChanged(int milliseconds);
    void scrollingCaptureInterfaceChanged(bool enabled);
    void screenRecordRequested();
    void sequenceNumberDecrementRequested();
    void sequenceNumberIncrementRequested();
    void sequenceNumberCreateTextRequested();
    void pinRequested();
    void pinWindowRequested();
    void cancelRequested();
    void copyRequested();
    void confirmRequested();
    void watermarkPreviewChanged(const SnowCanvasWatermarkConfig& config);
    void spotlightPreviewChanged(const SnowCanvasSpotlightConfig& config);
    void textStylePopupInteractionBegan();
    void textStylePopupInteractionEnded();
    void canvasColorSamplingRequested(adqt::widgets::AdColorPicker* picker);
    void sendSelectionToBackRequested();
    void sendSelectionBackwardRequested();
    void bringSelectionForwardRequested();
    void bringSelectionToFrontRequested();
    void alignSelectionLeftRequested();
    void alignSelectionCenterHorizontallyRequested();
    void alignSelectionRightRequested();
    void alignSelectionTopRequested();
    void alignSelectionCenterVerticallyRequested();
    void alignSelectionBottomRequested();
    void distributeSelectionHorizontallyRequested();
    void distributeSelectionVerticallyRequested();
    void selectionOpacityChanged(qreal opacity);
    void duplicateSelectionRequested();
    void deleteSelectionRequested();
    void resetCanvasRequested();
    void visibleContentChanged();
    void recordingStartRequested();
    void recordingSettingsRequested();
    void recordingStopRequested();
    void recordingPauseRequested();
    void recordingResumeRequested();
    void recordingMicrophoneToggled(bool enabled);
    void recordingSystemAudioToggled(bool enabled);
    void recordingMicrophoneGainChanged(int gainDb);
    void recordingSystemAudioGainChanged(int gainDb);
    void recordingOpenFolderRequested();
    void recordingCloseRequested();
    void recordingCopyRequested();
    void recordingTrimRequested();
    void recordingSaveRequested();
    void recordingOutputFormatChanged(const QString& format);
    void recordingPostProcessingEnabledChanged(bool enabled);
    void recordingPostProcessingEffectChanged(const QString& effect);
    void recordingProgressBarSizeChanged(int size);
    void recordingProgressBarColorChanged(const QColor& color);
    void recordingStartDelaySecondsChanged(int seconds);
    void recordingMouseTrailDurationMsChanged(int value);
    void recordingMouseEffectsFrameRateChanged(int fps);
    void recordingKeyboardSizeChanged(int value);
    void recordingFollowMouseEnabledChanged(bool enabled);
    void recordingFollowMouseSmoothMovementChanged(bool enabled);
    void recordingFollowMouseReduceJitterChanged(bool enabled);
    void recordingFollowMouseOptimizeFullScreenChanged(bool enabled);
    void recordingWebcamEnabledChanged(bool enabled);
    void recordingWebcamSizeChanged(int size);
    void recordingWebcamFrameRateChanged(int fps);
    void recordingWebcamShapeChanged(const QString& shape);
    void recordingKeyboardBackgroundColorChanged(const QColor& value);
    void recordingKeyboardForegroundColorChanged(const QColor& value);
    void recordingMouseTrailColorChanged(const QColor& color);
    void recordingMouseClickColorChanged(const QColor& color);
    void recordingKeyboardVisibleChanged(bool visible);
    void recordingRecordNumberKeysChanged(bool value);
    void recordingRecordLettersAndSymbolsChanged(bool value);
    void recordingRecordControlKeysChanged(bool value);
    void recordingPreserveKeyboardShortcutsChanged(bool value);
    void recordingMergeConsecutiveTextChanged(bool value);
    void recordingMouseHighlightEnabledChanged(bool value);
    void recordingRecordMouseClicksChanged(bool value);
    void recordingRecordMouseScrollingChanged(bool value);
    void recordingMouseHighlightColorChanged(const QColor& value);
    void recordingMouseHighlightRadiusChanged(int value);
    void recordingCursorVisibleChanged(bool visible);
    void materializedScope(QWidget* scope);

  private:
    std::function<bool(const SnowCanvasStyleEdit&)> m_styleEditHandler;
    std::function<bool(const SnowCanvasStyleEdit&)> m_stylePreviewHandler;
    std::function<bool()> m_finishStylePreview;
    std::function<void()> m_cancelStylePreview;
    QPointer<adqt::widgets::AdColorPicker> m_filterColorPreviewPicker;
    bool stepToolbarShortcut(const QWidget* target, int direction);
    bool adjustSelectionOpacity(int steps);
    void adjustFilterIntensity(Tool tool, int steps);
    static ScreenshotToolPaletteNumericSliderConfig
    numericSliderConfig(const char* label, int minimum, int maximum, int wheelInterval,
                        std::function<void(int)> commit);
    void setSelectionBackgroundOpacityPreview(std::optional<int> percent);
    [[nodiscard]] bool submitStyleEdit(const SnowCanvasStyleEdit& edit);
    [[nodiscard]] SnowCanvasFilterEdit filterStyleEdit(const SnowCanvasFilterStyle& style,
                                                       quint32 properties) const;
    void notifyFilterStyleChanged(const SnowCanvasFilterStyle& style, quint32 properties);
    void setFilterStrength(Tool tool, double strength);
    void setBrushFilterStrokeWidth(double width);
    void setBrushEraserStrokeWidth(double width);
    bool event(QEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

    adqt::widgets::AdButton* addToolButton(const char* tooltip,
                                           const adqt::icons::IconRef& iconRef);
    adqt::widgets::AdButton* addActionButton(const char* tooltip,
                                             const adqt::icons::IconRef& iconRef,
                                             bool danger = false, bool primary = false);
    void createMainToolbar(const Options& options);
    void createSecondaryToolbarShell();
    void createMoveActionFamily();
    void createSelectionActionFamily();
    void createDrawTemplateSelect();
    void refreshDrawTemplateOptions();
    void openCreateDrawTemplateModal();
    void openDeleteDrawTemplateModal(int index);
    void retranslateDrawTemplateUi();
    void createShowOriginalImageButton();
    void createTextRecognitionActionFamily();
    void syncTextRecognitionModelSelection();
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    void createTableRecognitionActionFamily();
#endif
    void createRecognitionModelSelect();
    [[nodiscard]] ScreenshotRecognitionModelState* recognitionModelStateForTool(Tool tool);
    void refreshRecognitionModelSelect();
    void refreshTextTranslationServiceSelect();
    void createScrollingRecognitionActionFamily();
    void updateActionCheckboxMetrics();
    void createStyleFamily(Tool tool);
    void showCropControls(const snow_shot::ImageCropEffect& effect);
    void registerStyleFamily(QWidget* controls, std::initializer_list<Tool> tools);
    void replayMaterializedState(Tool tool);
    void clearSecondaryResourceBindings();
    enum class SecondaryToolbarEviction { ToolChange, CaptureEnd };
    bool evictSecondaryToolbarContents(
        SecondaryToolbarEviction reason = SecondaryToolbarEviction::ToolChange);
    bool evictStyleToolbarContentsExcept(QWidget* retainedControls, Tool retainedTool,
                                         bool finishReconcile = true);
    bool prepareStyleControlsForActivation(Tool destinationTool);
    bool finishStyleControlsActivation(Tool destinationTool);
    bool addMainToolButtons(const Options& options, QBoxLayout* layout);
    bool addMainHistoryButtons(const Options& options, QBoxLayout* layout);
    bool addMainSecondaryButtons(const Options& options, QBoxLayout* layout);
    void addMainActionButtons(const Options& options, QBoxLayout* layout);
    void applyMainToolbarLayout(bool notify);
    adqt::widgets::AdButton* drawingToolButton(const QString& itemId) const;
    adqt::widgets::AdButton* drawingItemButton(const QString& itemId) const;
    adqt::widgets::AdButton* drawingToolEntryButton(Tool tool) const;
    Tool rememberedDrawingMode(Tool tool) const;
    void rememberDrawingMode(Tool tool);
    void rememberLastUsedDrawingTool(Tool tool);
    void recordUserDrawingToolIntent(Tool tool);
    [[nodiscard]] bool drawingToolCanBeActivated(Tool tool) const;
    [[nodiscard]] bool canActivateToolShortcut(Tool tool) const;
    [[nodiscard]] adqt::widgets::AdButton* toolEntryButton(Tool tool) const;
    void clearDrawingToolGroups();
    void releaseDrawingToolGroupPopover(adqt::widgets::AdButton* trigger);
    bool activateToolFromToolbar(Tool tool, bool toggleVisibleButton = true);
    void activateDefaultToolbarTool();
    void requestToolActivation(Tool tool);
    void selectDrawingToolGroupEntry(Tool tool);
    void selectDrawingItemGroupEntry(const QString& itemId);
    bool activateDrawingItem(const QString& itemId, bool toggleVisibleButton = true);
    [[nodiscard]] bool historyActionEnabled(const QString& itemId) const;
    [[nodiscard]] bool canActivateHistoryItem(const QString& itemId) const;
    void refreshDrawingToolGroup(int groupIndex);
    void addRecordingControls(QBoxLayout* layout);
    [[nodiscard]] adqt::widgets::AdButton* recordingActionSourceButton(const QString& itemId) const;
    enum class RecordingAudioControl { Microphone, SystemAudio };
    void activateRecordingAudio(RecordingAudioControl control);
    void refreshRecordingAudioGainTriggers();
    void createRecordingExportSettingsToolbar();
    // Builds the recording effect settings dialog on first use; it is destroyed
    // again when the dialog closes. Returns false when the export row is absent.
    [[nodiscard]] bool ensureRecordingEffectSettingsModal();
    void setRecordingExportSettingsVisible(bool visible);
    void updateRecordingExportSettingsControls();
    [[nodiscard]] bool recordingDrawingBlocked() const;
    void updateRecordingDrawingControls();
    void refreshRecordingExportSettingsText();
    void updateRecordingFormatMetrics();
    void refreshRecordingEffectSettingsModalText();
    void refreshRecordingMouseEffectIcons();
    void refreshRecordingMouseOptions();
    void refreshRecordingKeyboardOptions();
    void refreshRecordingFollowMouseOptions();
    void refreshRecordingWebcamOptions();
    void refreshRecordingPostProcessingOptions();
    void refreshRecordingOptionRadio(adqt::widgets::AdRadio* radio, const QString& label);
    void refreshRecordingHighlightSwatch();
    void setTableQrEntryTool(Tool tool);
    void refreshTableQrTrigger();
    void selectDynamicEntryTool(Tool tool);
    void refreshRecognitionProgress();
    void refreshTableEditingControls();
    void refreshTextEditingControls();
    void updateTableQrEnabled();
    void updateToolbarGeometry();
    void updateStyleToolbarGeometryOnly();
    void commitLayout();
    // Geometry queries are synchronous boundaries. A dirty profile is committed
    // once here; movement reads the immutable result without touching layouts.
    void ensureLayoutApplied() const;
    void markLayoutDirty(bool rowOrderChanged = false);
    void updateToolbarRowGeometry(bool styleToolbarVisible);
    [[nodiscard]] bool annotationOptionsActive() const;
    [[nodiscard]] QAbstractButton* nextAnnotationOptionButton() const;
    void setActiveToolButton(adqt::widgets::AdButton* activeButton);
    bool clearActiveToolState();
    bool setStyleControlsActive(Tool tool);
    QWidget* styleControlsForTool(Tool tool) const;
    [[nodiscard]] bool toolUsesStyleToolbar(Tool tool) const;
    [[nodiscard]] std::optional<Tool> styleFamilyForTool(Tool tool) const;
    bool applyActiveToolSecondaryToolbarVisibility();
    [[nodiscard]] bool activeToolUsesStyleToolbar() const;
    bool setSecondaryToolbarVisibility(bool actionToolbarVisible, bool styleToolbarVisible);
    void updateSelectionActionAvailability(bool hasSelection, quint32 selectedElementCount,
                                           bool opacityAvailable);
    void updateHistoryActionAvailability();
    void updateTextRecognitionBusy();
    void updateScrollingRecognitionButtons();
    void updateScrollingAutoScrollDirection();
    void updateSelectionOpacityIcon();
    void refreshThemeDependentIcons();
    void synchronizeFilterModeGroups(Tool tool);
    void updateBrushFilterStrokeWidthControls();
    [[nodiscard]] std::optional<RecordingCommand> recordingShortcutCommand(const QString& id) const;
    [[nodiscard]] std::optional<RecordingCommand> recordingItemCommand(const QString& id) const;
    bool invokeRecordingCommand(RecordingCommand command);
    void updateRecordingControls();
    void updateRecordingControlMetrics();
    QSize styleToolbarSizeHint();
    QSize maximumSecondaryToolbarSizeHint() const;
    QSize contentSizeForVisibleRows() const;
    QSize fullContentSize() const;
    QRect panelContentRect(const QWidget* panel) const;
    ScreenshotToolbarPlacementSnapshot buildPlacementSnapshot() const;
    int scaledMetric(int value) const;
    qreal scaledMetric(qreal value) const;
    QMargins scaledMargins(int left, int top, int right, int bottom) const;
    QMargins scaledPanelMargins(int horizontalMargin, int verticalMargin,
                                int baseContentHeight) const;
    void addMainToolbarSpacing(int baseSpacing);
    void addMainToolbarSeparator();
    QSpacerItem* addStyleToolbarSpacing(QBoxLayout* layout, int baseSpacing,
                                        QWidget* separator = nullptr);
    QFrame* addStyleToolbarGroupSeparator(QBoxLayout* layout);
    void setStyleToolbarSpacingVisible(QSpacerItem* spacer, bool visible);
    QFrame* createStyleToolbarSeparator(QWidget* parent);
    void applyScaledToolbarMetrics();
    void applyStyleMetricsForScope(QWidget* scope);
    void initializeStyleLayoutProfiles();
    void applyCumulativeStyleLayoutMetrics(QWidget* scope);
    void updatePanelMetrics(QFrame* panel);
    void retranslateUi();
    static void refreshPercentSliderDescription(adqt::widgets::AdSlider* slider, bool mixed);

    struct SpacingItem {
        QSpacerItem* item = nullptr;
        QWidget* owner = nullptr;
        int baseSpacing = 0;
        bool visible = true;
        QPointer<QWidget> separator{};

        bool isVisible() const {
            return visible && (!separator || !separator->isHidden());
        }
    };

    struct StyleLayoutSegment {
        QWidget* widget = nullptr;
        QSpacerItem* spacer = nullptr;
        int referenceWidth = 0;
    };

    struct StyleLayoutProfile {
        QBoxLayout* layout = nullptr;
        QWidget* owner = nullptr;
        QVector<StyleLayoutSegment> segments;
        QVector<QSpacerItem*> automaticGaps;
        int referenceAutomaticSpacing = 0;
    };

    struct FilterEditor {
        QWidget* controls = nullptr;
        adqt::widgets::AdSelect* typeSelect = nullptr;
        adqt::widgets::AdSelect* fillRegionsSelect = nullptr;
        QLabel* intensityIcon = nullptr;
        adqt::widgets::AdSlider* intensitySlider = nullptr;
        snow_shot::presentation::ScreenshotToolPaletteColorEditor* colorEditor = nullptr;
        Tool tool = Tool::RectangleFilter;
    };

    void updateFilterIntensityIcon(FilterEditor& editor);
    void updateFilterValueEditor(FilterEditor& editor);

    FilterEditor& filterEditorForTool(Tool tool);
    void createFilterEditor(Tool tool, const ScreenshotToolPaletteStyleFamilyHost& host);
    void refreshFilterEditorMetrics(FilterEditor& editor);
    void refreshFilterIntensityMetrics(FilterEditor& editor);
    void refreshFilterEditors();
    void refreshFilterEditorState(FilterEditor& editor);
    void refreshFilterStrength(FilterEditor& editor);
    SnowCanvasFilterStyle& filterStyleForEditor(const FilterEditor& editor);

    struct StyleModeOption {
        QString tooltip;
        adqt::icons::IconRef icon;
        Tool tool = Tool::Shape;
    };

    QWidget* createStyleModeSelector(QWidget* parent, const QString& objectName,
                                     const QVector<StyleModeOption>& options, Tool initialTool,
                                     QVector<adqt::widgets::AdRadioButtonGroup*>& groups);

    struct StyleEditorBinding {
        QWidget* controls = nullptr;
        QVector<Tool> tools;
    };

    struct DrawingToolGroup {
        QStringList itemIds;
        QString entryItemId;
        adqt::widgets::AdButton* trigger = nullptr;
        adqt::widgets::AdPopover* popover = nullptr;
        QVector<adqt::widgets::AdButton*> optionButtons;
        QVector<int> optionValues;
        QStringList popoverItemIds;
        bool ownsTrigger = false;
        bool popoverConstructing = false;
    };

    struct ActionToolGroup {
        QStringList itemIds;
        QString entryItemId;
        adqt::widgets::AdButton* trigger = nullptr;
        adqt::widgets::AdPopover* popover = nullptr;
        QVector<adqt::widgets::AdButton*> optionButtons;
        QVector<int> optionValues;
        QStringList popoverItemIds;
        bool ownsTrigger = false;
        bool popoverConstructing = false;
    };

    void ensureDrawingToolGroupPopover(adqt::widgets::AdButton* trigger);
    void ensureActionToolGroupPopover(adqt::widgets::AdButton* trigger);
    void releaseActionToolGroupPopover(adqt::widgets::AdButton* trigger);
    void clearActionToolGroups();
    [[nodiscard]] adqt::widgets::AdButton* actionToolSourceButton(const QString& itemId) const;
    [[nodiscard]] adqt::widgets::AdButton* actionToolEntryButton(const QString& itemId) const;
    [[nodiscard]] bool actionToolAvailable(const QString& itemId) const;
    struct ActionToolState {
        bool enabled = false;
        bool busy = false;
    };
    [[nodiscard]] ActionToolState actionToolState(const QString& itemId) const;
    [[nodiscard]] bool canActivateActionTool(const QString& itemId) const;
    bool activateActionTool(const QString& itemId, bool toggleVisibleButton = true);
    void bindActionToolButton(adqt::widgets::AdButton* button, const QString& itemId);
    void selectActionToolGroupEntry(const QString& itemId);
    adqt::widgets::AdButton* createActionToolGroup(const QStringList& itemIds);
    void refreshActionToolGroup(int groupIndex);
    class ShortcutTooltips;
    std::unique_ptr<ShortcutTooltips> m_shortcutTooltips;
    void bindDrawingShortcutTooltip(QWidget* button, const QString& itemId, const char* label);
    void bindActionShortcutTooltip(QWidget* widget, const QString& itemId);
    void refreshActionToolGroups();

    ScreenshotToolbarMainPanel* m_mainPanel = nullptr;
    QWidget* m_selectActionPanel = nullptr;
    QWidget* m_rectangleStylePanel = nullptr;
    QWidget* m_recordExportSettingsPanel = nullptr;
    QBoxLayout* m_rootLayout = nullptr;
    QBoxLayout* m_rectangleStyleLayout = nullptr;
    QBoxLayout* m_selectActionLayout = nullptr;
    QBoxLayout* m_recordExportSettingsLayout = nullptr;
    QVector<QBoxLayout*> m_styleControlLayouts;
    QWidget* m_rectangleStyleControlsWidget = nullptr;
    QWidget* m_speechBubbleStyleControlsWidget = nullptr;
    QWidget* m_moveActionControls = nullptr;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_selectionDisplayUnitGroup;
    QWidget* m_lineStyleControlsWidget = nullptr;
    QWidget* m_brushStyleControlsWidget = nullptr;
    QWidget* m_arrowStyleControlsWidget = nullptr;
    QWidget* m_distanceStyleControlsWidget = nullptr;
    QWidget* m_angleStyleControlsWidget = nullptr;
    QWidget* m_bracketStyleControlsWidget = nullptr;
    QWidget* m_magnifierStyleControlsWidget = nullptr;
    QWidget* m_highlightStyleControlsWidget = nullptr;
    QWidget* m_brushHighlightStyleControlsWidget = nullptr;
    QWidget* m_spotlightStyleControlsWidget = nullptr;
    QWidget* m_textStyleControlsWidget = nullptr;
    QWidget* m_sequenceNumberStyleControlsWidget = nullptr;
    QWidget* m_eraserStyleControlsWidget = nullptr;
    QWidget* m_brushEraserStyleControlsWidget = nullptr;
    QWidget* m_watermarkStyleControlsWidget = nullptr;
    QWidget* m_activeStyleControlsWidget = nullptr;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_activeAnnotationOptions;
    snow_shot::presentation::ImageCropControls* m_cropControls = nullptr;
    std::optional<Tool> m_activeStyleTool;
    QVector<StyleEditorBinding> m_styleEditorBindings;
    QFrame* m_shapeStyleGroupSeparator = nullptr;
    QSpacerItem* m_shapeStyleGroupSeparatorLeadingSpacing = nullptr;
    QSpacerItem* m_shapeStyleGroupSeparatorTrailingSpacing = nullptr;
    adqt::widgets::AdButton* m_moveButton = nullptr;
    std::array<adqt::widgets::AdButton*, 4> m_imageEditingStripButtons{};
    QString m_activeImageEditingStripId;
    adqt::widgets::AdButton* m_cursorButton = nullptr;
    adqt::widgets::AdButton* m_hideSelectionToolbarButton = nullptr;
    adqt::widgets::AdButton* m_recaptureButton = nullptr;
    adqt::widgets::AdButton* m_addRegionButton = nullptr;
    adqt::widgets::AdButton* m_subtractRegionButton = nullptr;
    adqt::widgets::AdButton* m_undoButton = nullptr;
    adqt::widgets::AdButton* m_redoButton = nullptr;
    adqt::widgets::AdButton* m_selectButton = nullptr;
    adqt::widgets::AdButton* m_shapeButton = nullptr;
    adqt::widgets::AdButton* m_speechBubbleButton = nullptr;
    adqt::widgets::AdButton* m_arrowButton = nullptr;
    adqt::widgets::AdButton* m_distanceButton = nullptr;
    adqt::widgets::AdButton* m_angleButton = nullptr;
    adqt::widgets::AdButton* m_bracketButton = nullptr;
    adqt::widgets::AdButton* m_lineButton = nullptr;
    adqt::widgets::AdButton* m_brushButton = nullptr;
    adqt::widgets::AdButton* m_highlighterButton = nullptr;
    adqt::widgets::AdButton* m_spotlightButton = nullptr;
    adqt::widgets::AdButton* m_magnifierButton = nullptr;
    QVector<adqt::widgets::AdRadioButtonGroup*> m_highlightModeGroups;
    QVector<adqt::widgets::AdRadioButtonGroup*> m_filterModeGroups;
    QVector<adqt::widgets::AdRadioButtonGroup*> m_eraserModeGroups;
    adqt::widgets::AdButton* m_eraserButton = nullptr;
    adqt::widgets::AdButton* m_filterButton = nullptr;
    adqt::widgets::AdButton* m_watermarkButton = nullptr;
    adqt::widgets::AdButton* m_textButton = nullptr;
    adqt::widgets::AdButton* m_sequenceNumberButton = nullptr;
    adqt::widgets::AdButton* m_ocrButton = nullptr;
    adqt::widgets::AdButton* m_textTranslationButton = nullptr;
    adqt::widgets::AdButton* m_documentButton = nullptr;
    adqt::widgets::AdButton* m_openDocumentFileButton = nullptr;
    QFrame* m_openDocumentFileSeparator = nullptr;
    QVector<QSpacerItem*> m_documentActionSpacers;
    ScreenshotRecognitionModelState m_documentRecognitionModelState;
    adqt::widgets::AdButton* m_tableButton = nullptr;
    adqt::widgets::AdButton* m_tableOptionButton = nullptr;
    adqt::widgets::AdButton* m_qrButton = nullptr;
    adqt::widgets::AdButton* m_latexButton = nullptr;
    adqt::widgets::AdButton* m_markdownButton = nullptr;
    adqt::widgets::AdButton* m_htmlButton = nullptr;
    adqt::widgets::AdPopover* m_tableQrPopover = nullptr;
    QVector<adqt::widgets::AdButton*> m_tableQrOptionButtons;
    QVector<int> m_tableQrOptionValues;
    Tool m_tableQrEntryTool = Tool::Table;
    bool m_originalImageToggleEnabled = true;
    adqt::widgets::AdButton* m_showOriginalImageButton = nullptr;
    QSpacerItem* m_showOriginalImageSpacing = nullptr;
    adqt::widgets::AdButton* m_textEditButton = nullptr;
    adqt::widgets::AdButton* m_textTranslateButton = nullptr;
    adqt::widgets::AdButton* m_jumpToTranslationPageButton = nullptr;
    QSpacerItem* m_jumpToTranslationPageLeadingSpacer = nullptr;
    adqt::widgets::AdCheckbox* m_copyAfterRecognitionCheckbox = nullptr;
    QSpacerItem* m_copyAfterRecognitionSpacer = nullptr;
    adqt::widgets::AdButton* m_textResetButton = nullptr;
    adqt::widgets::AdButton* m_textSettingsButton = nullptr;
    adqt::widgets::AdButton* m_tableMergeButton = nullptr;
    adqt::widgets::AdButton* m_tableSplitButton = nullptr;
    adqt::widgets::AdButton* m_tableResetButton = nullptr;
    adqt::widgets::AdButton* m_openSpreadsheetFileButton = nullptr;
    QFrame* m_openSpreadsheetFileSeparator = nullptr;
    adqt::widgets::AdSelect* m_recognitionModelSelect = nullptr;
    QSpacerItem* m_recognitionModelSpacer = nullptr;
    ScreenshotRecognitionModelState m_tableRecognitionModelState;
    ScreenshotRecognitionModelState m_latexRecognitionModelState;
    ScreenshotRecognitionModelState m_conversionModelState;
    adqt::widgets::AdSelect* m_textFormattingSelect = nullptr;
    adqt::widgets::AdSelect* m_textPunctuationSelect = nullptr;
    adqt::widgets::AdSelect* m_textRecognitionModelSelect = nullptr;
    adqt::widgets::AdSelect* m_textTargetLanguageSelect = nullptr;
    QSpacerItem* m_textTargetLanguageSpacer = nullptr;
    adqt::widgets::AdSelect* m_textTranslationServiceSelect = nullptr;
    QSpacerItem* m_textTranslationServiceSpacer = nullptr;
    adqt::widgets::AdButton* m_scrollingScreenshotButton = nullptr;
    adqt::widgets::AdButton* m_printButton = nullptr;
    adqt::widgets::AdButton* m_airDropButton = nullptr;
    adqt::widgets::AdButton* m_saveButton = nullptr;
    adqt::widgets::AdButton* m_imageEditingButton = nullptr;
    adqt::widgets::AdButton* m_openInAnotherAppButton = nullptr;
    adqt::widgets::AdButton* m_cloudUploadButton = nullptr;
    bool m_cloudUploadBusy = false;
    adqt::widgets::AdButton* m_quickSaveButton = nullptr;
    void finishScrollingSelectionMove();
    adqt::widgets::AdButton* m_scrollingMoveHorizontalButton = nullptr;
    adqt::widgets::AdButton* m_scrollingMoveVerticalButton = nullptr;
    QPointer<adqt::widgets::AdButton> m_scrollingMoveButton;
    QWidget* m_scrollingRecognitionControls = nullptr;
    adqt::widgets::AdCheckbox* m_scrollingCaptureInterfaceCheckbox = nullptr;
    adqt::widgets::AdButton* m_scrollingVerticalButton = nullptr;
    adqt::widgets::AdButton* m_scrollingHorizontalButton = nullptr;
    adqt::widgets::AdButton* m_scrollingSplitButton = nullptr;
    adqt::widgets::AdButton* m_scrollingEditButton = nullptr;
    adqt::widgets::AdButton* m_screenRecordButton = nullptr;
    adqt::widgets::AdButton* m_recordStartButton = nullptr;
    adqt::widgets::AdButton* m_recordExportSettingsButton = nullptr;
    adqt::widgets::AdButton* m_recordStopButton = nullptr;
    adqt::widgets::AdButton* m_recordPauseButton = nullptr;
    adqt::widgets::AdButton* m_recordResumeButton = nullptr;
    adqt::widgets::AdButton* m_recordMicrophoneButton = nullptr;
    adqt::widgets::AdButton* m_recordSystemAudioButton = nullptr;
    adqt::widgets::AdButton* m_recordOpenFolderButton = nullptr;
    adqt::widgets::AdButton* m_recordCloseButton = nullptr;
    adqt::widgets::AdButton* m_recordCopyButton = nullptr;
    adqt::widgets::AdButton* m_recordTrimButton = nullptr;
    adqt::widgets::AdButton* m_recordSaveButton = nullptr;
    QPointer<QWidget> m_recordTrimPanel;
    bool m_recordTrimBusy = false;
    adqt::widgets::AdSelect* m_recordOutputFormatSelect = nullptr;
    adqt::widgets::AdColorPicker* m_recordMouseTrailColorPicker = nullptr;
    adqt::widgets::AdColorPicker* m_recordMouseClickColorPicker = nullptr;
    std::unique_ptr<snow_shot::presentation::ScreenshotToolPaletteColorPresets>
        m_recordMouseTrailColorPresets;
    std::unique_ptr<snow_shot::presentation::ScreenshotToolPaletteColorPresets>
        m_recordMouseClickColorPresets;
    adqt::widgets::AdButton* m_recordKeyboardButton = nullptr;
    adqt::widgets::AdPopover* m_recordKeyboardPopover = nullptr;
    QPointer<adqt::widgets::AdCheckbox> m_recordNumberKeysCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordLettersAndSymbolsCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordControlKeysCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordPreserveKeyboardShortcutsCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordMergeConsecutiveTextCheckbox;
    snow_shot::presentation::RecordingKeyboardOptions m_recordingKeyboardOptions;
    adqt::widgets::AdButton* m_recordFollowMouseButton = nullptr;
    adqt::widgets::AdPopover* m_recordFollowMousePopover = nullptr;
    QPointer<adqt::widgets::AdCheckbox> m_recordFollowMouseSmoothMovementCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordFollowMouseReduceJitterCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordFollowMouseOptimizeFullScreenCheckbox;
    bool m_recordingFollowMouseEnabled = false;
    bool m_recordingFollowMouseSmoothMovement = true;
    bool m_recordingFollowMouseReduceJitter = true;
    bool m_recordingFollowMouseOptimizeFullScreen = true;
    adqt::widgets::AdButton* m_recordWebcamButton = nullptr;
    adqt::widgets::AdPopover* m_recordWebcamPopover = nullptr;
    QPointer<adqt::widgets::AdRadio> m_recordWebcamSquareRadio;
    QPointer<adqt::widgets::AdRadio> m_recordWebcamCircleRadio;
    adqt::widgets::AdInputNumber* m_recordWebcamSizeInput = nullptr;
    adqt::widgets::AdInputNumber* m_recordWebcamFrameRateInput = nullptr;
    bool m_recordingWebcamEnabled = false;
    int m_recordingWebcamSize = 150;
    int m_recordingWebcamFrameRate = 30;
    QString m_recordingWebcamShape = QStringLiteral("square");
    adqt::widgets::AdButton* m_recordPostProcessingButton = nullptr;
    adqt::widgets::AdPopover* m_recordPostProcessingPopover = nullptr;
    QPointer<adqt::widgets::AdRadio> m_recordProgressBarRadio;
    QPointer<adqt::widgets::AdRadio> m_recordPlaybackTimeRadio;
    adqt::widgets::AdInputNumber* m_recordProgressBarSizeInput = nullptr;
    adqt::widgets::AdColorPicker* m_recordProgressBarColorPicker = nullptr;
    // The controller reconciles palette state with recording preferences.
    bool m_recordPlaybackTimeSelected = false;
    bool m_recordPostProcessingEnabled = false;
    int m_recordProgressBarSize = 12;
    QColor m_recordProgressBarColor{22, 119, 255};
    adqt::widgets::AdButton* m_recordSettingsButton = nullptr;
    adqt::widgets::AdButton* m_recordPreferencesButton = nullptr;
    IconNumericValuePreviewButton* m_recordDelayButton = nullptr;
    adqt::widgets::AdModal* m_recordSettingsModal = nullptr;
    adqt::widgets::AdForm* m_recordSettingsForm = nullptr;
    adqt::widgets::AdInputNumber* m_recordTrailDurationInput = nullptr;
    adqt::widgets::AdInputNumber* m_recordMouseEffectsFrameRateInput = nullptr;
    QPointer<QWidget> m_recordSettingsOwnerWindow;
    adqt::widgets::AdInputNumber* m_recordKeyboardSizeInput = nullptr;
    adqt::widgets::AdColorPicker* m_recordKeyboardBackgroundPicker = nullptr;
    adqt::widgets::AdColorPicker* m_recordKeyboardForegroundPicker = nullptr;
    adqt::widgets::AdButton* m_recordCursorButton = nullptr;
    adqt::widgets::AdPopover* m_recordCursorPopover = nullptr;
    QPointer<adqt::widgets::AdCheckbox> m_recordHighlightCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordClicksCheckbox;
    QPointer<adqt::widgets::AdCheckbox> m_recordScrollingCheckbox;
    adqt::widgets::AdColorPicker* m_recordHighlightColorPicker = nullptr;
    QLabel* m_recordHighlightSwatch = nullptr;
    adqt::widgets::AdInputNumber* m_recordHighlightRadiusInput = nullptr;
    int m_recordingMouseHighlightRadius = 41;
    bool m_recordingMouseHighlightEnabled = false;
    bool m_recordingRecordMouseClicks = false;
    bool m_recordingRecordMouseScrolling = false;
    QColor m_recordingMouseHighlightColor{255, 255, 0, 128};
    QLabel* m_recordMouseTrailIcon = nullptr;
    QLabel* m_recordMouseClickIcon = nullptr;
    QLabel* m_recordDurationLabel = nullptr;
    adqt::widgets::AdButton* m_pinButton = nullptr;
    adqt::widgets::AdButton* m_pinWindowButton = nullptr;
    adqt::widgets::AdButton* m_cancelButton = nullptr;
    adqt::widgets::AdButton* m_copyButton = nullptr;
    adqt::widgets::AdButton* m_confirmButton = nullptr;
    adqt::widgets::AdButton* m_globalCanvasClickThroughButton = nullptr;
    adqt::widgets::AdButton* m_globalCanvasLaserPointerButton = nullptr;
    adqt::widgets::AdButton* m_globalCanvasExitButton = nullptr;
    QLabel* m_selectionOpacityIcon = nullptr;
    adqt::widgets::AdSlider* m_selectionOpacitySlider = nullptr;
    adqt::widgets::AdSelect* m_drawTemplateSelect = nullptr;
    QPointer<adqt::widgets::AdModal> m_createDrawTemplateModal;
    QPointer<adqt::widgets::AdModal> m_deleteDrawTemplateModal;
    QPointer<adqt::widgets::AdButton> m_drawTemplateAddButton;
    QPointer<QLabel> m_drawTemplateEmptyLabel;
    QPointer<adqt::widgets::AdFormItem> m_drawTemplateNameItem;
    QPointer<adqt::widgets::AdAlert> m_drawTemplateAlert;
    int m_drawTemplateAlertKind = 0;
    QJsonArray m_drawTemplateRecords;
    QByteArray m_pendingDrawTemplatePayload;
    QString m_deleteDrawTemplateName;
    std::function<QByteArray()> m_selectedDrawTemplatePayload;
    std::function<void(const QByteArray&)> m_insertDrawTemplatePayload;
    QVector<QWidget*> m_selectionActionControls;
    QVector<QWidget*> m_selectionAlignControls;
    QVector<QWidget*> m_selectionDistributeControls;
    QVector<QSpacerItem*> m_selectionActionSpacers;
    QVector<QSpacerItem*> m_textActionSpacers;
    QVector<QSpacerItem*> m_tableActionSpacers;
    std::optional<Tool> m_activeTool;
    Tool m_lastHighlightTool = Tool::BrushHighlight;
    Tool m_lastFilterTool = Tool::BrushFilter;
    Tool m_lastEraserTool = Tool::Eraser;
    adqt::widgets::AdButton* m_activeToolButton = nullptr;
    QVector<QFrame*> m_styleSeparatorFrames;
    QVector<QFrame*> m_recordExportSettingsSeparators;
    QVector<QFrame*> m_panelFrames;
    QVector<SpacingItem> m_styleSpacingItems;
    QVector<StyleLayoutProfile> m_styleLayoutProfiles;
    std::unique_ptr<ScreenshotToolPaletteStyleControls> m_styleControls;
    QPointer<QWidget> m_watermarkTemplateModalOwnerWindow;
    bool m_watermarkContentRestorePending = true;
    QMargins m_baseShadowMargins;
    QMargins m_shadowMargins;
    QHash<QWidget*, quint64> m_styleMetricRevisions;
    quint64 m_metricProfileRevision = 1;
    adqt::widgets::AdControlScaleScope* m_scaleScope = nullptr;
    bool m_scaleCommitActive = false;
    qreal m_physicalScale = 1.0;
    qreal m_toolGroupPopoverScale = 1.0;
    qreal m_selectionOpacity = 1.0;
    bool m_selectionOpacityMixed = false;
    bool m_selectionOpacityInitialized = false;
    bool m_styleToolbarAboveMain = false;
    bool m_styleToolbarTargetVisible = false;
    bool m_actionToolbarTargetVisible = false;
    bool m_hasSelectedElements = false;
    quint32 m_selectedElementCount = 0;
    bool m_selectionOpacityAvailable = false;
    bool m_selectionActionAvailabilityInitialized = false;
    bool m_scrollingScreenshotMode = false;
    ScreenshotImageAvailability m_imageAvailability = ScreenshotImageAvailability::Interactive;
    bool m_scrollingCaptureInterface = true;
    int m_scrollingAutoScrollIntervalMs = kScreenshotScrollingAutoScrollIntervalDefault;
    IconNumericValuePreviewButton* m_scrollingAutoScrollIntervalEditor = nullptr;
    QPointer<adqt::widgets::AdCheckbox> m_scrollingReverseDirectionCheckbox;
    bool m_scrollingAutoScrollReversed = false;
    bool m_scrollingAutoScroll = false;
    adqt::widgets::AdButton* m_scrollingAutoScrollButton = nullptr;
    ScreenshotScrollingRecognitionMode m_scrollingRecognitionMode =
        ScreenshotScrollingRecognitionMode::Vertical;
    RecordingSessionStatus m_recordingSession = RecordingSessionStatus::idle();
    bool m_recordingMicrophoneEnabled = false;
    bool m_recordingSystemAudioEnabled = true;
    int m_recordingMicrophoneGainDb = 0;
    int m_recordingSystemAudioGainDb = 0;
    RecordingAudioGainPopover* m_recordMicrophoneGainPopover = nullptr;
    RecordingAudioGainPopover* m_recordSystemAudioGainPopover = nullptr;
    bool m_recordExportSettingsVisible = false;
    QString m_recordingOutputFormat = QStringLiteral("mp4");
    int m_recordingStartDelaySeconds = 0;
    int m_recordingMouseTrailDurationMs = 500;
    int m_recordingMouseEffectsFrameRate = 60;
    QColor m_recordingMouseTrailColor = QColor(0, 0, 0, 0);
    QColor m_recordingMouseClickColor = QColor(0, 0, 0, 0);
    bool m_recordingCursorVisible = true;
    bool m_cursorVisible = false;
    bool m_cursorAvailable = true;
    int m_backgroundOpacityPercent = 0;
    int m_backgroundBlurPercent = 0;
    std::optional<int> m_backgroundOpacityPreviewPercent;
    bool m_backgroundOpacityAvailable = false;
    IconNumericValuePreviewButton* m_backgroundOpacityEditor = nullptr;
    ScreenshotLayoutCompaction m_layoutCompaction;
    bool m_layoutCompactionAvailable = false;
    bool m_layoutCompactionCanvasUsesPoints = false;
    adqt::widgets::AdButton* m_layoutCompactionButton = nullptr;
    IconNumericValuePreviewButton* m_layoutSpacingEditor = nullptr;
    ScreenshotRegionType m_screenshotRegionType = ScreenshotRegionType::Rectangle;
    ScreenshotSelectionDisplayUnit m_selectionDisplayUnit = kDefaultScreenshotSelectionDisplayUnit;
    bool m_selectionToolbarHidden = false;
    bool m_recaptureBusy = false;
    bool m_qrCodeAvailable = false;
    bool m_qrCodeVisible = true;
    QString m_qrCodeError;
    adqt::widgets::AdButton* m_showQrCodeButton = nullptr;
    bool m_ocrEnabled = true;
    bool m_tableEnabled = true;
    bool m_qrEnabled = true;
    bool m_jumpToTranslationPageVisible = false;
    Qt::CheckState m_copyAfterRecognitionState = Qt::Unchecked;

    // Only capture-scoped state belongs here. Provider capabilities and user choices
    // outlive a capture and are refreshed independently by the host.
    struct RecognitionState {
        ScreenshotRecognitionProgress progress;
        ScreenshotRecognitionTextState text;
        ScreenshotRecognitionTableState table;
        ScreenshotRecognitionLatexState latex;
        bool showOriginalImage = false;
        bool servicesLoading = false;

        [[nodiscard]] bool operator==(const RecognitionState&) const = default;
    };
    RecognitionState m_recognition;
    QString m_textTargetLanguageSelection = QStringLiteral("en");
    QVector<SnowShotChatModel> m_textTranslationServices;
    QString m_textTranslationServiceSelection;
    qint64 m_recordingDurationMilliseconds = 0;
    bool m_replayingMaterializedState = false;
    bool m_releasingSecondaryResources = false;
    bool m_releasingCapturePopups = false;
    bool m_destroying = false;
    bool m_styleReconcilePending = false;
    std::optional<Tool> m_styleReconcileSource;
    QHash<int, MaterializationState> m_actionFamilyStates;
    QHash<int, MaterializationState> m_styleFamilyStates;
    SnowCanvasHistoryState m_canvasHistoryState;
    snow_shot::presentation::WheelStepAccumulator m_angleWheelSteps;
    std::unique_ptr<snow_shot::presentation::PaletteWheelRouter> m_wheelRouter;
    const SnowCanvasStyleDefaults m_styleDefaults;
    const Options m_options;
    bool m_moveOptionsToolbarVisible = false;
    std::optional<snow_shot::storage::ScreenshotToolbarLayout> m_toolbarLayout;
    snow_shot::storage::ScreenshotToolbarLayout m_actionToolsLayout;
    bool m_actionToolsLayoutExplicit = false;
    QVector<DrawingToolGroup> m_drawingToolGroups;
    QVector<ActionToolGroup> m_actionToolGroups;
    FilterEditor m_filterEditor;
    FilterEditor m_brushFilterEditor;
    FilterEditor m_autoFilterEditor;
    bool m_autoFilterAvailable = false;
    QPointer<QLabel> m_spotlightOpacityIcon;
    QPointer<adqt::widgets::AdSlider> m_spotlightOpacitySlider;

    struct LayoutResult {
        QSize paletteSize;
        QSize contentSize;
        QPoint contentOffset;
        QRect occupiedContentRect;
        QRect fullContentRect;
        QRect mainToolbarContentRect;
    };

    mutable LayoutResult m_layoutResult;
    mutable bool m_layoutDirty = true;
    mutable bool m_rowOrderDirty = true;

#if defined(SNOW_SHOT_TEST_HOOKS)
    quint64 m_layoutCommitCount = 0;
    quint64 m_rootRowReorderCount = 0;
    quint64 m_styleStateNoopCount = 0;
    quint64 m_propertyGroupRefreshCount = 0;
#endif
};

Q_DECLARE_OPERATORS_FOR_FLAGS(ScreenshotToolPalette::Actions)

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTE_H
