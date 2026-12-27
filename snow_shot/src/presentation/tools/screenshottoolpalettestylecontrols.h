#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLECONTROLS_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLECONTROLS_H

#include "screenshottoolpalettestylecomponents.h"
#include "screenshottoolpalettestylemodel.h"

#include "snow_draw_qt/snow_canvas_style_edit.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/imagecropeffect.h"

#include <QColor>
#include <QByteArray>
#include <QDateTime>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QVariant>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QBoxLayout;
class QFrame;
class QLabel;
class QListView;
class QObject;
class QSpacerItem;
class QWidget;

namespace adqt::widgets {
class AdLineEdit;
class AdInputNumber;
class AdSelect;
class AdSlider;
class AdRadioButtonGroup;
class AdAlert;
class AdButton;
class AdFormItem;
class AdModal;
class AdPopover;
class AdTextEdit;
} // namespace adqt::widgets

// The shared editor components live in snow_shot::presentation; surface them
// unqualified for this palette-internal header.
using ScreenshotToolPaletteStyleEditorComponent =
    snow_shot::presentation::ScreenshotToolPaletteStyleEditorComponent;
using ScreenshotToolPaletteEditorServices =
    snow_shot::presentation::ScreenshotToolPaletteEditorServices;
using ScreenshotToolPaletteColorEditor = snow_shot::presentation::ScreenshotToolPaletteColorEditor;
using ScreenshotToolPaletteStrokeEditor =
    snow_shot::presentation::ScreenshotToolPaletteStrokeEditor;
using ScreenshotToolPaletteFillEditor = snow_shot::presentation::ScreenshotToolPaletteFillEditor;
using ScreenshotToolPaletteWidthColorEditor =
    snow_shot::presentation::ScreenshotToolPaletteWidthColorEditor;
using ScreenshotToolPaletteNumericPresetEditor =
    snow_shot::presentation::ScreenshotToolPaletteNumericPresetEditor;
using ScreenshotToolPaletteTextEmphasisEditor =
    snow_shot::presentation::ScreenshotToolPaletteTextEmphasisEditor;
using ScreenshotToolPaletteFontEditor = snow_shot::presentation::ScreenshotToolPaletteFontEditor;
using ScreenshotToolPaletteDistanceUnitEditor =
    snow_shot::presentation::ScreenshotToolPaletteDistanceUnitEditor;
using ScreenshotToolPaletteIconOptionEditor =
    snow_shot::presentation::ScreenshotToolPaletteIconOptionEditor;
using ScreenshotToolPaletteColorEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteColorEditorConfig;
using ScreenshotToolPaletteStrokeEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteStrokeEditorConfig;
using ScreenshotToolPaletteFillEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteFillEditorConfig;
using ScreenshotToolPaletteWidthColorEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteWidthColorEditorConfig;
using ScreenshotToolPaletteNumericPresetEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteNumericPresetEditorConfig;
using ScreenshotToolPaletteFontEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteFontEditorConfig;
using ScreenshotToolPaletteIconOptionEditorConfig =
    snow_shot::presentation::ScreenshotToolPaletteIconOptionEditorConfig;

struct ScreenshotToolPaletteWheelPosition {
    const QWidget& window;
    QPointF position;

    [[nodiscard]] bool isOver(const QWidget* widget) const;
};

struct ScreenshotToolPaletteStyleControlCallbacks {
    std::function<void(const SnowCanvasShapeStyle& style, quint32 properties,
                       SnowCanvasShapeKind kind)>
        shapeStyleChanged;
    std::function<void(const SnowCanvasDistanceStyle& style, quint32 properties)>
        distanceStyleChanged;
    std::function<void(const SnowCanvasAngleStyle& style, quint32 properties)> angleStyleChanged;
    std::function<bool(const SnowCanvasBracketStyle& style, quint32 properties)>
        bracketStyleChanged;
    std::function<void(const SnowCanvasTextStyle& style, quint32 properties)> textStyleChanged;
    std::function<void()> textStylePopupInteractionBegan;
    std::function<void()> textStylePopupInteractionEnded;
    std::function<void(const SnowCanvasSerialNumberStyle& style, quint32 properties)>
        sequenceNumberStyleChanged;
    std::function<void()> sequenceNumberDecrementRequested;
    std::function<void()> sequenceNumberIncrementRequested;
    std::function<void()> sequenceNumberCreateTextRequested;
    std::function<bool(const SnowCanvasWatermarkEdit& edit)> watermarkConfigChanged;
    std::function<void(const SnowCanvasWatermarkConfig& config)> watermarkPreviewChanged;
    std::function<void(adqt::widgets::AdColorPicker* picker)> canvasColorSamplingRequested;
    std::function<QWidget*()> watermarkTemplateModalOwnerWindow;
    std::function<void(const SnowCanvasMagnifierStyle& style, quint32 properties)>
        magnifierStyleChanged;
    Qt::WindowModality dialogModality = Qt::WindowModal;
    std::function<bool(const SnowCanvasStyleEdit&)> previewStyleEdit;
    std::function<bool()> finishStylePreview;
    std::function<void()> cancelStylePreview;
    std::function<bool(QWidget*, QWheelEvent*)> numericSliderWheel;
};

// Palette-owned row services used by the family builders. The palette supplies
// separator/spacing/mode-selector creation (it tracks those widgets for
// layout profiling and visibility toggling) so the style-control layer stays
// free of palette internals.
struct ScreenshotToolPaletteStyleModeSelectorOption {
    int id = 0;
    QString tooltip;
    adqt::icons::IconRef icon;
};

struct ScreenshotToolPaletteStyleFamilyHost {
    // Registers a family row layout for palette-wide spacing synchronization.
    std::function<void(QBoxLayout* layout)> registerRowLayout;
    // Group spacing + separator + group spacing.
    std::function<QFrame*(QBoxLayout* layout)> addGroupSeparator;
    // Single item spacing inside a row.
    std::function<void(QBoxLayout* layout)> addItemSpacing;
    // Single group-spacing spacer (flanks of the named shape separator).
    std::function<QSpacerItem*(QBoxLayout* layout)> addGroupSpacing;
    std::function<QFrame*(QWidget* parent, const QString& objectName)> createSeparator;
    std::function<QWidget*(QWidget* parent, const QString& objectName, int initialId,
                           const QVector<ScreenshotToolPaletteStyleModeSelectorOption>& options)>
        createModeSelector;
    // Scaled STYLE_ITEM_SPACING used as the initial row layout spacing.
    int rowItemSpacing = 0;
};

struct ScreenshotToolPaletteShapeFamilyResult {
    QWidget* controls = nullptr;
    QFrame* shapeGroupSeparator = nullptr;
    QSpacerItem* shapeGroupSeparatorLeadingSpacing = nullptr;
    QSpacerItem* shapeGroupSeparatorTrailingSpacing = nullptr;
};

// Behavior hooks for the spotlight row; the palette keeps spotlight config
// emission and replay suppression.
struct ScreenshotToolPaletteSpotlightCallbacks {
    std::function<void(const QColor& color)> commitColor;
    std::function<void(const QColor& color)> previewColor;
    std::function<void(double opacity)> setOpacity;
};

// The palette uses a string ID for solid color so it cannot alias a future effect.
inline const QString kSolidFillMosaicValue = QStringLiteral("solid_fill");

struct ScreenshotToolPaletteFilterFamilyResult {
    ScreenshotToolPaletteColorEditor* colorEditor = nullptr;
    QWidget* controls = nullptr;
    adqt::widgets::AdSelect* typeSelect = nullptr;
    adqt::widgets::AdSelect* fillRegionsSelect = nullptr;
    QLabel* intensityIcon = nullptr;
    adqt::widgets::AdSlider* intensitySlider = nullptr;
};

// Behavior hooks for a filter row; the palette owns filter state mutations,
// intensity availability and submission through the style-edit handler.
struct ScreenshotToolPaletteFilterCallbacks {
    std::function<void(std::optional<SnowCanvasFilterType>)> setType;
    std::function<void(const QColor&)> setColor;
    std::function<void(const QColor&)> previewColor;
    std::function<void(double strength)> setStrength;
    std::function<void()> cycleStrokeWidth;
    std::function<void(double strokeWidth)> setStrokeWidth;
};

struct ScreenshotToolPaletteStyleReconcileStats {
    int retained = 0;
    int created = 0;
    int destroyed = 0;
};

// Owns the drawing style state and builds every sub-toolbar style editor row
// from the shared editor components. The palette drives family materialization
// (buildXxxFamily) and tool activation (setXxxControlsActive); inbound canvas
// state flows in through setStyleToolbarState.
class ScreenshotToolPaletteStyleControls final {
  public:
    explicit ScreenshotToolPaletteStyleControls(
        ScreenshotToolPaletteStyleControlCallbacks callbacks,
        const SnowCanvasStyleDefaults& defaults, std::function<QDateTime()> watermarkTemplateClock);
    ~ScreenshotToolPaletteStyleControls();

    [[nodiscard]] ScreenshotToolPaletteStyleState& styleState();
    [[nodiscard]] const ScreenshotToolPaletteStyleState& styleState() const;

    // Stages reusable editor roots from the visible source composition so
    // the destination builder can adopt them without rebuilding their widget
    // and popup subtrees.
    void parkStyleEditors(int tool, QWidget* controls);
    void restoreStyleEditors(int tool, QWidget* controls);
    void prepareStyleReconcile(int sourceTool, int destinationTool, QWidget* sourceControls);
    void stageDestinationStyleEditors(int destinationTool, QWidget* destinationControls);
    // Stages a style editor widget built outside this module. The widget must
    // carry the role and signature tags assigned by its builder; staging keeps
    // that identity instead of re-specifying it, so a pooled editor can never
    // be published under a signature that does not match its variant.
    void stageExternalStyleEditorWidget(QWidget* widget);
    void finishStyleReconcile(int destinationTool);
    void discardBindingsExcept(int destinationTool, QWidget* destinationControls);
    [[nodiscard]] ScreenshotToolPaletteStyleReconcileStats lastReconcileStats() const;

    // Style family row builders. Each creates the family row widget (parented
    // to the palette style panel), wires the shared editor components to the
    // style state and registers them for state-driven refreshes.
    [[nodiscard]] ScreenshotToolPaletteShapeFamilyResult
    buildShapeFamily(int tool, QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
                     const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildArrowFamily(QWidget* panel,
                                            const ScreenshotToolPaletteStyleFamilyHost& host,
                                            const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildDistanceFamily(QWidget* panel,
                                               const ScreenshotToolPaletteStyleFamilyHost& host,
                                               const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildMagnifierFamily(QWidget* panel,
                                                const ScreenshotToolPaletteStyleFamilyHost& host,
                                                const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildAngleFamily(QWidget* panel,
                                            const ScreenshotToolPaletteStyleFamilyHost& host,
                                            const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildBracketFamily(QWidget* panel,
                                              const ScreenshotToolPaletteStyleFamilyHost& host,
                                              const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildHighlightFamily(int tool, QWidget* panel,
                                                const ScreenshotToolPaletteStyleFamilyHost& host,
                                                const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildCropFamily(
        QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
        const std::function<void(const snow_shot::presentation::ImageCropEffect&)>& changed,
        const ScreenshotToolPaletteButtonMetrics& metrics);
    void setCropEffect(const snow_shot::presentation::ImageCropEffect& effect);
    void retranslateCropUi();
    [[nodiscard]] QWidget*
    buildSpotlightFamily(QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
                         const ScreenshotToolPaletteSpotlightCallbacks& spotlightCallbacks,
                         const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildTextFamily(QWidget* panel,
                                           const ScreenshotToolPaletteStyleFamilyHost& host,
                                           const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget*
    buildSequenceNumberFamily(QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
                              const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildWatermarkFamily(QWidget* panel,
                                                const ScreenshotToolPaletteStyleFamilyHost& host,
                                                const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] QWidget* buildEraserFamily(int tool, QWidget* panel,
                                             const ScreenshotToolPaletteStyleFamilyHost& host,
                                             const std::function<void(double)>& setWidth,
                                             const std::function<void()>& cycleWidth,
                                             const ScreenshotToolPaletteButtonMetrics& metrics);
    [[nodiscard]] ScreenshotToolPaletteFilterFamilyResult
    buildFilterFamily(int tool, const ScreenshotToolPaletteFilterCallbacks& callbacks,
                      QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
                      const ScreenshotToolPaletteButtonMetrics& metrics);

    void reset();
    // Drop component/widget bindings while retaining the persistent style
    // model. The next materialization recreates controls from the retained
    // values.
    void releaseControlBindings();
    void cancelWatermarkEdits();
    void closeWatermarkTextEditor(bool commit = true);
    void refreshWatermarkTextPreview();
    [[nodiscard]] bool stepStrokeWidth(int direction);
    bool handleSymbolSizeWheel(const ScreenshotToolPaletteWheelPosition& position, int direction);
    bool handleAngleStrokeWidthWheel(const ScreenshotToolPaletteWheelPosition& position,
                                     int direction);
    void setLineControlsActive(bool active);
    void setSpeechBubbleControlsActive(bool active);
    void setBrushControlsActive(bool active);
    void setHighlightControlsActive(bool active);
    void setBrushHighlightControlsActive(bool active);
    void setArrowControlsActive(bool active);
    void setDistanceControlsActive(bool active);
    void setAngleControlsActive(bool active);
    void setBracketControlsActive(bool active);
    [[nodiscard]] bool canCycleDistanceUnit() const;
    bool cycleDistanceUnit();
    [[nodiscard]] bool handleDistanceWheel(const ScreenshotToolPaletteWheelPosition& position,
                                           int direction);
    [[nodiscard]] bool handleMagnifierWheel(const ScreenshotToolPaletteWheelPosition& position,
                                            int direction);
    [[nodiscard]] bool stepMagnifierFactor(int direction);
    void setTextControlsActive(bool active);
    void clearTextStylePopupInteractions();
    [[nodiscard]] bool stepTextFontSize(int direction);
    [[nodiscard]] bool handleArrowRatioWheel(const ScreenshotToolPaletteWheelPosition& position,
                                             int direction);
    [[nodiscard]] bool handleCornerRadiusWheel(const ScreenshotToolPaletteWheelPosition& position,
                                               int direction);
    [[nodiscard]] bool
    handleArrowOutlineWidthWheel(const ScreenshotToolPaletteWheelPosition& position, int direction);
    [[nodiscard]] bool
    handleTextStrokeWidthWheel(const ScreenshotToolPaletteWheelPosition& position, int direction);
    [[nodiscard]] bool
    handleTextCornerRadiusWheel(const ScreenshotToolPaletteWheelPosition& position, int direction);
    [[nodiscard]] bool handleSequenceNumberWheel(const ScreenshotToolPaletteWheelPosition& position,
                                                 int direction);
    [[nodiscard]] bool handleWatermarkWheel(const ScreenshotToolPaletteWheelPosition& position,
                                            int direction);
    [[nodiscard]] bool stepWatermarkFontSize(int direction);
    [[nodiscard]] SnowCanvasShapeStyle rectangleStyle() const;
    [[nodiscard]] SnowCanvasStyleDefaults creationStyleDefaults() const;
    void rememberTextAndArrowCreationStyles(const SnowCanvasStyleDefaults& defaults);
    void rememberStyleEdit(const SnowCanvasStyleEdit& edit);
    void setCreationStyleDefaults(const SnowCanvasStyleDefaults& defaults);
    void setSharedCreationColor(const std::optional<QColor>& color);
    void setRectangleStyle(const SnowCanvasShapeStyle& style);
    void setWatermarkConfig(const SnowCanvasWatermarkConfig& config, bool refreshEditors = false);
    [[nodiscard]] std::optional<SnowCanvasWatermarkTemplateApplicationTime>
    watermarkTemplateApplicationTime() const;
    void setStyleToolbarState(const SnowCanvasStyleToolbarState& state);
    void setSpotlightConfig(const SnowCanvasSpotlightConfig& config);
    void updateSpotlightColorControls(const QColor& color);
    [[nodiscard]] adqt::widgets::AdSlider* spotlightOpacitySlider() const;
    [[nodiscard]] QLabel* spotlightOpacityIcon() const;
    void updateBrushFilterStrokeWidthControls(double width, bool mixed);
    void updateBrushEraserStrokeWidthControls(double width);
    [[nodiscard]] int spacerReferenceWidth(const QSpacerItem* spacer) const;

    // Popup content owns its window DPR and is intentionally excluded.
    void refreshToolbarMetrics(const ScreenshotToolPaletteButtonMetrics& metrics);
    void refreshThemeIcons(const ScreenshotToolPaletteButtonMetrics& metrics);
    void retranslateWatermarkTemplateUi();
    void retranslateTextEmphasisUi();
    void retranslateMagnifierUi();

#if defined(SNOW_SHOT_TEST_HOOKS)
    [[nodiscard]] quint64 styleStateNoopCount() const;
    [[nodiscard]] quint64 propertyGroupRefreshCount() const;
#endif

  private:
    enum class NumericProperty {
        ShapeWidth,
        ShapeRadius,
        ArrowWidth,
        ArrowScale,
        MagnifierWidth,
        MagnifierRadius,
        MagnifierFactor,
        MagnifierArrowScale,
        BracketWidth,
        SymbolWidth,
        AngleWidth,
        DistanceWidth,
        DistanceScale,
        BrushHighlightWidth,
        TextFontSize,
        TextRadius,
        SequenceFontSize,
        BrushFilterWidth,
        BrushEraserWidth,
        WatermarkFontSize,
        WatermarkAngle,
        WatermarkSpacing
    };
    ScreenshotToolPaletteNumericSliderConfig numericSlider(NumericProperty property,
                                                           const char* label, double minimum,
                                                           double maximum, double step = 1,
                                                           std::function<void(double)> commit = {});
    SnowCanvasStyleEdit numericStyleEdit(NumericProperty property, double value);

    // Refresh-group bits mirror the SnowCanvasStyleToolbarState property
    // masks per style kind; every editor registers the bits that drive it.
    enum ShapeRefreshGroup : quint32 {
        ShapeModeRefresh = 1u << 0,
        ShapeStrokeWidthRefresh = 1u << 1,
        ShapeStrokeRefresh = 1u << 2,
        ShapeFillRefresh = 1u << 3,
        ShapeCornerRefresh = 1u << 4,
        ShapeArrowTypeRefresh = 1u << 5,
        ShapeArrowheadsRefresh = 1u << 6,
        ShapeBrushModeRefresh = 1u << 7,
        ShapeArrowOutlineRefresh = 1u << 8,
        AllShapeRefreshes = (1u << 9) - 1,
    };
    enum TextRefreshGroup : quint32 {
        TextColorRefresh = 1u << 0,
        TextFontSizeRefresh = 1u << 1,
        TextFontFamilyRefresh = 1u << 2,
        TextStrokeRefresh = 1u << 3,
        TextFillRefresh = 1u << 4,
        TextCornerRefresh = 1u << 5,
        TextAlignmentRefresh = 1u << 6,
        TextEmphasisRefresh = 1u << 7,
        AllTextRefreshes = (1u << 8) - 1,
    };
    enum SequenceNumberRefreshGroup : quint32 {
        SequenceNumberValueRefresh = 1u << 0,
        SequenceNumberColorRefresh = 1u << 1,
        SequenceNumberFillRefresh = 1u << 2,
        SequenceNumberFontSizeRefresh = 1u << 3,
        SequenceNumberFontFamilyRefresh = 1u << 4,
        SequenceNumberTypeRefresh = 1u << 5,
        SequenceNumberNumericTypeRefresh = 1u << 6,
        SequenceNumberStrokeRenderingRefresh = 1u << 7,
        AllSequenceNumberRefreshes = (1u << 8) - 1,
    };
    static constexpr quint32 kAllRefreshGroups = 0xffffffffu;

    // One refreshable editor: the refresh-group bits it reacts to and the
    // applyState closure that pushes model values and mixed flags into it.
    // Metrics/theme refresh is driven separately through the registered
    // component list.
    struct StyleEditorEntry {
        quint32 groupMask = 0;
        std::function<void()> applyState;
    };

    void refreshEditorEntries(QVector<StyleEditorEntry>& entries, quint32 groups,
                              quint32 allGroups);
    void applyEditorEntries(const QVector<StyleEditorEntry>& entries, quint32 groups);
    void registerEditor(ScreenshotToolPaletteStyleEditorComponent* component);
    [[nodiscard]] QWidget* createRowWidget(QWidget* panel, const QString& objectName,
                                           const ScreenshotToolPaletteStyleFamilyHost& host) const;
    [[nodiscard]] ScreenshotToolPaletteEditorServices editorServices();
    void registerShapeEntries();
    void registerHighlightEntries();
    void registerBrushHighlightEntries();
    void registerArrowEntries();
    void registerDistanceEntries();
    void updateDistanceStyleControls();
    template <typename Apply> void commitMagnifierProperty(quint32 property, Apply apply);
    void updateMagnifierStyleControls();
    void setMagnifierFactor(double factor);
    void setMagnifierArrowRatio(double ratio);
    void setMagnifierStrokeWidth(double width);
    void setMagnifierCornerRadius(int radius);
    void registerAngleEntries();
    void registerBracketEntries();
    void updateAngleStyleControls(quint32 properties = 0xffffffffu);
    void updateBracketStyleControls(quint32 properties = 0xffffffffu);
    void registerTextEntries();
    void registerSequenceNumberEntries();
    void registerWatermarkEntries();

    // Generic property commits: mutate the displayed model and publish the explicit
    // style, clear the mixed flag, refresh the family and notify.
    template <typename Apply> void commitShapeProperty(quint32 property, Apply apply);
    template <typename Apply> void commitArrowProperty(quint32 property, Apply apply);
    template <typename Apply> void commitDistanceProperty(quint32 property, Apply apply);
    template <typename Apply> void commitAngleProperty(quint32 property, Apply apply);
    template <typename Apply> void commitBracketProperty(quint32 property, Apply apply);
    void setAngleStrokeWidth(double width);
    void setSymbolWidth(double width);
    void setBracketStrokeWidth(double width);
    void setDistanceValue(double value);
    void setDistanceStrokeWidth(double width);
    void setDistanceEndpointScale(double scale);
    template <typename Apply> void commitBrushHighlightProperty(quint32 property, Apply apply);
    template <typename Apply> void commitTextProperty(quint32 mixedFlag, Apply apply);
    template <typename Apply> void commitSequenceNumberProperty(quint32 mixedFlag, Apply apply);
    template <typename Apply> void commitWatermarkField(quint32 properties, Apply apply);

    void setStrokeWidth(double strokeWidth);
    void cycleStrokeWidth();
    void setStrokeColor(const QColor& color);
    void setStrokeStyle(SnowCanvasStrokeStyle strokeStyle);
    void setStrokeRenderingStyle(SnowCanvasStrokeRenderingStyle style);
    void setBrushMode(SnowCanvasBrushMode brushMode);
    void setFillColor(const QColor& color);
    void setFillStyle(SnowCanvasFillStyle fillStyle);
    void setCornerRadius(int cornerRadius);
    void setShape(SnowCanvasRectangleShape shape);
    void setBrushHighlightColor(const QColor& color);
    void setBrushHighlightStrokeWidth(double strokeWidth);
    void setArrowStrokeWidth(double strokeWidth);
    void cycleArrowStrokeWidth();
    void setArrowStrokeColor(const QColor& color);
    void setArrowStrokeStyle(SnowCanvasStrokeStyle strokeStyle);
    void setArrowStrokeRenderingStyle(SnowCanvasStrokeRenderingStyle style);
    void setArrowType(SnowCanvasArrowType arrowType);
    void setLineType(SnowCanvasArrowType arrowType);
    void setArrowOutlineWidth(double width);
    void setArrowOutlineColor(const QColor& color);
    void setArrowRatio(double ratio);
    void setArrowShaftType(SnowCanvasArrowShaftType shaftType);
    void setArrowhead(bool start, SnowCanvasArrowhead arrowhead);
    void setTextColor(const QColor& color);
    void setTextFontSize(double fontSize);
    void cycleTextFontSize();
    void setTextFontFamily(const QString& fontFamily);
    void setTextEmphasis(quint32 property, bool enabled);
    void setTextStrokeColor(const QColor& color);
    void setTextStrokeWidth(double strokeWidth);
    void setTextFillColor(const QColor& color);
    void setTextFillStyle(SnowCanvasFillStyle fillStyle);
    void setTextCornerRadius(int cornerRadius);
    void setTextHorizontalAlign(SnowCanvasTextHorizontalAlign alignment);
    void setWatermarkColor(const QColor& color);
    void setWatermarkFontSize(double fontSize);
    void cycleWatermarkFontSize();
    void setWatermarkFontFamily(const QString& fontFamily);
    void buildWatermarkTextPopover(QWidget* controls);
    QWidget* createWatermarkTextPopoverContent(QObject* context);
    void finishWatermarkTextDraft(bool commit);
    void updateWatermarkTextSummary();
    void syncWatermarkTemplateEditorValue(const QString& templateValue);
    void setWatermarkTemplateValue(const QString& templateValue);
    void refreshWatermarkTemplateOptions();
    void openCreateWatermarkTemplateModal();
    void openDeleteWatermarkTemplateModal(const QString& templateKey);
    bool deleteWatermarkTemplate(int index, const snow_shot::storage::WatermarkTemplate& target);
    void setWatermarkAngle(double angle);
    void setWatermarkGap(double gap);
    void setWatermarkOpacity(double opacity);
    void setSequenceNumberColor(const QColor& color);
    void setSequenceNumberStrokeRenderingStyle(SnowCanvasStrokeRenderingStyle style);
    void setSequenceNumberType(SnowCanvasSerialNumberType type);
    void setSequenceNumberNumericType(SnowCanvasSerialNumberNumericType type);
    void setSequenceNumberFillColor(const QColor& color);
    void setSequenceNumberFillStyle(SnowCanvasFillStyle fillStyle);
    void setSequenceNumber(qint64 number);
    void setSequenceNumberFontSize(double fontSize);
    void cycleSequenceNumberFontSize();
    void setSequenceNumberFontFamily(const QString& fontFamily);

    [[nodiscard]] bool hasMixedProperty(quint32 property) const;
    void clearMixedProperties(quint32 properties);
    void notifyShapeStyleChanged(const SnowCanvasShapeStyle& style, quint32 properties,
                                 SnowCanvasShapeKind kind) const;
    void updateArrowStyleControls(quint32 groups = 0xffffffffu);
    void updateRectangleStyleControls(quint32 groups = 0xffffffffu);
    void updateTextStyleControls(quint32 groups = 0xffffffffu);
    void updateHighlightStyleControls(quint32 groups = 0xffffffffu);
    void updateBrushHighlightStyleControls(quint32 groups = 0xffffffffu);
    void updateRectangleOnlyControlsVisibility();
    [[nodiscard]] ScreenshotToolPaletteRectangleStyleModel& activeShapeStyle();
    [[nodiscard]] const ScreenshotToolPaletteRectangleStyleModel& activeShapeStyle() const;
    [[nodiscard]] ScreenshotToolPaletteRectangleStyleModel& activeCreationShapeStyle();
    [[nodiscard]] SnowCanvasShapeKind activeShapeKind() const;
    void notifyTextStyleChanged(quint32 properties) const;
    void updateWatermarkControls();
    ScreenshotToolPaletteShapeFamilyResult
    buildShapeSelector(QWidget* controls, const ScreenshotToolPaletteStyleFamilyHost& host,
                       const ScreenshotToolPaletteButtonMetrics& metrics, bool spotlight,
                       bool speechBubble = false);
    void updateSpotlightShapeControls();
    void setSpotlightShape(SnowCanvasRectangleShape shape);
    void buildBrushWidthEditor(std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor>& editor,
                               QWidget* controls,
                               const ScreenshotToolPaletteNumericPresetEditorConfig& config,
                               double width, bool enabled, const std::function<void()>& cycleWidth,
                               const std::function<void(double)>& setWidth,
                               const ScreenshotToolPaletteButtonMetrics& metrics);
    void buildCornerRadiusEditor(QWidget* controls, int radius,
                                 const ScreenshotToolPaletteStyleFamilyHost& host,
                                 const ScreenshotToolPaletteButtonMetrics& metrics);
    void refreshWatermarkOpacityMetrics(const ScreenshotToolPaletteButtonMetrics& metrics);
    void refreshSpotlightOpacityMetrics(const ScreenshotToolPaletteButtonMetrics& metrics);
    void notifyWatermarkConfigChanged(quint32 properties) const;
    void updateSequenceNumberStyleControls(quint32 groups = 0xffffffffu);
    void notifySequenceNumberStyleChanged(quint32 properties) const;
    void beginTextStylePopupInteraction(QObject* popup);
    void endTextStylePopupInteraction(QObject* popup);
    void addToolbarSpacing(QBoxLayout* layout, int baseSpacing,
                           const ScreenshotToolPaletteButtonMetrics& metrics);
    void tagEditor(ScreenshotToolPaletteStyleEditorComponent* component, const char* role,
                   const char* signature);
    [[nodiscard]] std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent>
    takeReusableEditor(const char* role, const char* signature, QBoxLayout* destinationLayout,
                       QWidget* destinationParent);
    [[nodiscard]] QWidget* takeReusableWidget(const char* role, const char* signature,
                                              QBoxLayout* destinationLayout,
                                              QWidget* destinationParent);
    void stageReusableEditor(const char* role, const char* signature,
                             std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> editor);
    void stageReusableWidget(const char* role, const char* signature, QWidget* widget);
    [[nodiscard]] bool reusableRoleStaged(const char* role) const;
    [[nodiscard]] QWidget* editorRootForRole(QWidget* controls, const char* role) const;
    void rebuildRegisteredComponents();
    void releaseWatermarkTemplateBindings();
    [[nodiscard]] QObject* controlCallbackContext(QWidget* owner);
    void releaseControlCallbacksExcept(QWidget* retainedControls);

    ScreenshotToolPaletteStyleState m_state;
    ScreenshotToolPaletteStyleControlCallbacks m_callbacks;
    const SnowCanvasStyleDefaults m_defaults;
    std::optional<QColor> m_sharedCreationColor;
    void rememberCreationStyleDefaults(const SnowCanvasStyleDefaults& defaults);
    std::function<QDateTime()> m_watermarkTemplateClock;
    QSet<QObject*> m_openTextStylePopups;
    QVector<QPointer<QObject>> m_controlCallbackContexts;

    struct ReusableEditor {
        QByteArray role;
        QByteArray signature;
        std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> component;
        QWidget* widget = nullptr;
    };
    std::vector<ReusableEditor> m_reusableEditors;
    struct ParkedEditor {
        int tool = -1;
        QByteArray role;
        QByteArray signature;
        std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> component;
        QWidget* widget = nullptr;
    };
    std::vector<ParkedEditor> m_parkedEditors;
    ScreenshotToolPaletteStyleReconcileStats m_lastReconcileStats;
    int m_reconcileSourceTool = -1;
    int m_reconcileDestinationTool = -1;

    // Shared editor components. Owned here, refreshed through the registry
    // entries below; widget lifetimes belong to the family row widgets.
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_shapeStrokeWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteStrokeEditor> m_shapeStrokeEditor;
    std::unique_ptr<ScreenshotToolPaletteFillEditor> m_shapeFillEditor;
    CornerRadiusEditorButton* m_cornerRadiusEditor = nullptr;
    QWidget* m_shapeControlsContainer = nullptr;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_highlightColorEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_spotlightColorEditor;
    snow_shot::presentation::ImageCropEffect m_cropEffect;
    ScreenshotToolPaletteSelectEditor m_cropStyle;
    ScreenshotToolPaletteSliderEditor m_cropSize;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_cropColor;
    adqt::widgets::AdRadioButtonGroup* m_shapeButtonGroup = nullptr;
    QWidget* m_spotlightShapeControlsContainer = nullptr;
    adqt::widgets::AdRadioButtonGroup* m_spotlightShapeButtonGroup = nullptr;
    adqt::widgets::AdRadioButtonGroup* m_lineTypeButtonGroup = nullptr;
    std::unique_ptr<ScreenshotToolPaletteWidthColorEditor> m_highlightStrokeEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_brushHighlightColorEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_brushHighlightStrokeWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_brushFilterStrokeWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_filterColorEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_brushEraserStrokeWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_distanceColorEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_magnifierColorEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_magnifierWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_magnifierLeaderEditor;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_symbolTypeGroup;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_magnifierShapeGroup;
    QPointer<IconNumericValuePreviewButton> m_magnifierFactorEditor;
    QPointer<IconNumericValuePreviewButton> m_magnifierArrowRatioEditor;
    QPointer<CornerRadiusEditorButton> m_magnifierCornerRadiusEditor;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_magnifierConnectionGroup;
    QPointer<adqt::widgets::AdButton> m_magnifierSharpToggle;
    QPointer<adqt::widgets::AdButton> m_magnifierSourceOutlineToggle;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_angleColorEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_bracketColorEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_angleWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_bracketWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_symbolSizeEditor;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_angleTypeGroup;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_angleUnitGroup;
    ScreenshotToolPaletteSelectEditor m_angleDecimalsEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_distanceWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_distanceEndpointEditor;
    QPointer<adqt::widgets::AdInputNumber> m_distanceValueInput;
    std::unique_ptr<ScreenshotToolPaletteDistanceUnitEditor> m_distanceUnitEditor;
    ScreenshotToolPaletteSelectEditor m_distanceDecimalsEditor;
    QPointer<IconNumericValuePreviewButton> m_distanceScaleEditor;
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor> m_arrowStrokeWidthEditor;
    std::unique_ptr<ScreenshotToolPaletteStrokeEditor> m_arrowStrokeEditor;
    adqt::widgets::AdRadioButtonGroup* m_arrowTypeButtonGroup = nullptr;
    QPointer<adqt::widgets::AdRadioButtonGroup> m_brushModeButtonGroup;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_arrowShaftEditor;
    std::unique_ptr<ScreenshotToolPaletteWidthColorEditor> m_arrowOutlineEditor;
    IconNumericValuePreviewButton* m_arrowRatioEditor = nullptr;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_startArrowheadEditor;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_endArrowheadEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_textColorEditor;
    std::unique_ptr<ScreenshotToolPaletteFontEditor> m_textFontEditor;
    std::unique_ptr<ScreenshotToolPaletteTextEmphasisEditor> m_textEmphasisEditor;
    std::unique_ptr<ScreenshotToolPaletteWidthColorEditor> m_textStrokeEditor;
    std::unique_ptr<ScreenshotToolPaletteFillEditor> m_textFillEditor;
    CornerRadiusEditorButton* m_textCornerRadiusEditor = nullptr;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_textAlignmentEditor;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_sequenceNumberColorEditor;
    QWidget* m_sequenceNumberTypeControlsContainer = nullptr;
    adqt::widgets::AdRadioButtonGroup* m_sequenceNumberTypeButtonGroup = nullptr;
    QWidget* m_sequenceNumberNumericTypeControlsContainer = nullptr;
    adqt::widgets::AdRadioButtonGroup* m_sequenceNumberNumericTypeButtonGroup = nullptr;
    std::unique_ptr<ScreenshotToolPaletteFillEditor> m_sequenceNumberFillEditor;
    adqt::widgets::AdLineEdit* m_sequenceNumberEditor = nullptr;
    std::unique_ptr<ScreenshotToolPaletteFontEditor> m_sequenceNumberFontEditor;
    bool m_watermarkColorPreviewPending = false;
    std::unique_ptr<ScreenshotToolPaletteColorEditor> m_watermarkColorEditor;
    adqt::widgets::AdLineEdit* m_watermarkTextEdit = nullptr;
    QPointer<adqt::widgets::AdPopover> m_watermarkTextPopover;
    QPointer<adqt::widgets::AdTextEdit> m_watermarkTextEditor;
    struct WatermarkTextDraft {
        QString openingText;
        QString text;
        bool previewed = false;
    };
    std::optional<WatermarkTextDraft> m_watermarkTextDraft;
    std::unique_ptr<ScreenshotToolPaletteFontEditor> m_watermarkFontEditor;
    std::unique_ptr<ScreenshotToolPaletteTextEmphasisEditor> m_watermarkEmphasisEditor;
    std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> m_watermarkAlignmentEditor;
    adqt::widgets::AdSelect* m_watermarkTemplateSelect = nullptr;
    std::optional<int> m_watermarkTemplateEditCursor;
    QPointer<QObject> m_watermarkTemplateCallbackContext;
    QPointer<QListView> m_watermarkTemplateView;
    QLabel* m_watermarkTemplateEmptyLabel = nullptr;
    adqt::widgets::AdButton* m_watermarkTemplateAddButton = nullptr;
    QPointer<adqt::widgets::AdModal> m_createWatermarkTemplateModal;
    QPointer<adqt::widgets::AdFormItem> m_createWatermarkTemplateNameItem;
    QPointer<adqt::widgets::AdFormItem> m_createWatermarkTemplateValueItem;
    QPointer<adqt::widgets::AdAlert> m_createWatermarkTemplateAlert;
    QPointer<adqt::widgets::AdModal> m_deleteWatermarkTemplateModal;
    QString m_deleteWatermarkTemplateName;
    QVector<snow_shot::storage::WatermarkTemplate> m_watermarkTemplates;
    IconNumericValuePreviewButton* m_watermarkAngleEditor = nullptr;
    IconNumericValuePreviewButton* m_watermarkGapEditor = nullptr;
    ScreenshotToolPaletteSliderEditor m_watermarkOpacityEditor;
    ScreenshotToolPaletteSliderEditor m_spotlightOpacityEditor;

    QVector<ScreenshotToolPaletteStyleEditorComponent*> m_registeredComponents;
    QVector<StyleEditorEntry> m_shapeEntries;
    QVector<StyleEditorEntry> m_highlightEntries;
    QVector<StyleEditorEntry> m_brushHighlightEntries;
    QVector<StyleEditorEntry> m_arrowEntries;
    QVector<StyleEditorEntry> m_distanceEntries;
    QVector<StyleEditorEntry> m_angleEntries;
    QVector<StyleEditorEntry> m_bracketEntries;
    QVector<StyleEditorEntry> m_textEntries;
    QVector<StyleEditorEntry> m_sequenceNumberEntries;
    QVector<StyleEditorEntry> m_watermarkEntries;

    struct ToolbarSpacingItem {
        QSpacerItem* item = nullptr;
        QWidget* owner = nullptr;
        int baseSpacing = 0;
    };
    QVector<ToolbarSpacingItem> m_toolbarSpacingItems;
#if defined(SNOW_SHOT_TEST_HOOKS)
    quint64 m_styleStateNoopCount = 0;
    quint64 m_propertyGroupRefreshCount = 0;
#endif
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLPALETTESTYLECONTROLS_H
