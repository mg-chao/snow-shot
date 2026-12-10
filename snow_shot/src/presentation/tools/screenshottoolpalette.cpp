#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/presentation/screenshotcapturecommands.h"
#include "snow_shot/presentation/screenshotcanvastools.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/ocrtextoptions.h"
#include "snow_shot/translation/translationlanguagecatalog.h"
#include "snow_shot/presentation/components/translationserviceoptions.h"
#include "../recording/recordingaudiogainpopover.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"

#include "snow_shot/app/editionfeatures.h"

#include "screenshottoolbarperfinstrumentation.h"
#include "../recording/screenrecordingperfinstrumentation.h"

#include "snow_shot/presentation/screenshottoolbarmainpanel.h"
#include "screenshottoolpalettebuttons.h"
#include "screenshottoolpalettestylecomponents.h"
#include "screenshottoolpalettestylecontrols.h"
#include "screenshottoolpalettestylepresets.h"
#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/formfields.h"
#include "snow_shot/presentation/components/screenrecordingsettingsdialog.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include "antd_icons.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/color_picker.h"
#include "widgets/control_scale.h"
#include "widgets/radio.h"
#include "widgets/radio_button_group.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "widgets/popover.h"
#include "widgets/form.h"
#include "widgets/scroll_area.h"
#include "widgets/modal.h"
#include "widgets/input_number.h"
#include "widgets/input_line_edit.h"
#include "widgets/alert.h"
#include "theme/theme_manager.h"

#include <QAbstractItemDelegate>
#include <QAbstractButton>
#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QFrame>
#include <QFontMetricsF>
#include <QBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QListView>
#include <QLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSizePolicy>
#include <QSignalBlocker>
#include <QSpacerItem>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QSet>
#include <QStringList>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace {
template <typename Group>
QString toolbarGroupEntryItemId(const Group& group, const QString& activeItemId) {
    if (!snow_shot::storage::DrawingSettings().alwaysShowFirstToolbarGroupButton()) {
        return group.entryItemId;
    }
    return group.itemIds.contains(activeItemId) ? activeItemId : group.popoverItemIds.value(0);
}

// Let the modal measure the form itself. QScrollArea normally caps its size hint
// even when the screen has room for all the fields.
class RecordingEffectSettingsScrollArea final : public QScrollArea {
  public:
    explicit RecordingEffectSettingsScrollArea(QWidget* form) {
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        adqt::widgets::AdScrollArea::applyThemedScrollBar(verticalScrollBar());
        setWidgetResizable(true);
        // Wrapped labels use the viewport width to determine the form's minimum height.
        form->setSizePolicy(form->sizePolicy().horizontalPolicy(), QSizePolicy::Ignored);
        setWidget(form);
        viewport()->setAutoFillBackground(false);
        form->setAutoFillBackground(false);
        // Focus transfers from the modal buttons bypass QScrollArea's Tab handling.
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* focused) {
            if (auto* content = widget(); focused && content && content->isAncestorOf(focused)) {
                ensureWidgetVisible(focused, 0, 0);
            }
        });
    }

    QSize sizeHint() const override {
        return viewportSizeHint();
    }

    bool hasHeightForWidth() const override {
        return widget() && widget()->hasHeightForWidth();
    }

    int heightForWidth(int width) const override {
        return widget() ? widget()->heightForWidth(width) : -1;
    }
};

// Match the color picker triggers in the selection-area editor.
constexpr int kRecordingSettingsColorPickerWidth = 154;
[[maybe_unused]] constexpr const char* kScreenshotToolPaletteTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Print"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pin window to screen"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Auto mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Fill regions"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Show cursor"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Cursor data is unavailable for this screenshot"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Recapture"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Hide selection toolbar"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gaussian blur"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Grayscale"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Inversion"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Emboss"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brightness"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Smart erase"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic intensity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Adjust mosaic intensity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Opacity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Adjust opacity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle highlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Vertical scrolling"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Horizontal scrolling"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Straight arrow"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Curved arrow"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Elbow arrow"),
};

namespace outlined_icons = adqt::icons::antd::outlined;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;

using snow_shot::presentation::ImageEditingMode;
struct ImageEditingStripButton {
    ImageEditingMode mode;
    const char* text;
    QString objectName;
    adqt::icons::IconRef (*icon)(const adqt::icons::IconColors&);
};
const ImageEditingStripButton kImageEditingStripButtons[]{
    {ImageEditingMode::CropRows, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Vertical crop"),
     QStringLiteral("imageEditingCropRows"), &custom_outlined_icons::CropVertical},
    {ImageEditingMode::CropColumns, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Horizontal crop"),
     QStringLiteral("imageEditingCropColumns"), &custom_outlined_icons::CropHorizontal},
    {ImageEditingMode::ExpandRows, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Vertical expansion"),
     QStringLiteral("imageEditingExpandRows"), &custom_outlined_icons::ExpandVertical},
    {ImageEditingMode::ExpandColumns,
     QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Horizontal expansion"),
     QStringLiteral("imageEditingExpandColumns"), &custom_outlined_icons::ExpandHorizontal},
};
namespace toolbar_layout = snow_shot::presentation::toolbar_layout;

constexpr int TOOLBAR_ITEM_SPACING = 8;
[[maybe_unused]] constexpr const char* TOOLTIP_TRANSLATIONS[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Edit selection"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pan"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Resize window"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Select elements"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Shape"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Speech bubble"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Spotlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Eraser"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Element eraser"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle eraser"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush eraser"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Undo"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Redo"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Record screen"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pin to screen"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text recognition"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Table recognition"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Barcode recognition"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Edit"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text translation"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Jump to translation page"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Translation settings"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Merge cells"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Split cells"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Reset"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Open spreadsheet file"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Formatting"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Punctuation"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Target language"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Scrolling screenshot"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Save as file"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Quick save"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Cancel screenshot"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Copy to clipboard"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Confirm edit"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Stop recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pause recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Resume recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Record microphone"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Record system audio"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Open recording folder"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Close recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Export settings"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse trail color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse click color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse trail color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse trail color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse click color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mouse click color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Show cursor in recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Show keystrokes in recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Follow mouse"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Record webcam"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Copy recording"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Trim video"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Save to file"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Animated recording formats do not contain audio"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Recording format"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Red"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Green"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Blue"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Yellow"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Drag toolbar"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align left"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Center horizontally"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align right"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distribute horizontally"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align top"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Center vertically"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align bottom"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distribute vertically"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Send to back"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Send backward"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Bring forward"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Bring to front"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Copy selected elements"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Delete selected elements"),
};
constexpr int TOOLBAR_SEPARATOR_HEIGHT = 16;
constexpr int TOOLBAR_SEPARATOR_WIDTH = 1;
constexpr int RECORDING_FORMAT_MIN_WIDTH = 76;
constexpr int RECORDING_DURATION_HORIZONTAL_PADDING = 2;
constexpr int RECORDING_DURATION_FONT_SIZE = 14;
constexpr int TOOLBAR_ROW_SPACING = screenshot_action_toolbar::RowSpacing;
constexpr int STYLE_BUTTON_SIZE = 28;
constexpr int STYLE_ICON_SIZE = 18;
constexpr int TOOLBAR_PANEL_HORIZONTAL_MARGIN = screenshot_action_toolbar::HorizontalMargin;
constexpr int TOOLBAR_PANEL_VERTICAL_MARGIN = screenshot_action_toolbar::VerticalMargin;
constexpr int STYLE_PANEL_HORIZONTAL_MARGIN = 10;
constexpr int STYLE_PANEL_VERTICAL_MARGIN = 4;
constexpr int STYLE_ITEM_SPACING = 4;
constexpr int STYLE_GROUP_SPACING = 8;
constexpr int COMPACT_SLIDER_ICON_SIZE = 16;
constexpr int COMPACT_SLIDER_WIDTH = 96;
constexpr int TEXT_TRANSFORM_SELECT_WIDTH = 132;
constexpr int RECOGNITION_MODEL_SELECT_WIDTH = 200;
adqt::icons::IconRef primaryIcon(const adqt::icons::IconRef& iconRef) {
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    return snow_shot::presentation::icons::withPrimaryColor(iconRef, scheme.map.colorPrimary);
}

QFrame* createPanel(QWidget* parent, const QString& objectName) {
    auto* panel = new ScreenshotToolbarPanel(parent);
    panel->setObjectName(objectName);
    panel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    return panel;
}

int wheelVerticalDelta(const QWheelEvent* event) {
    if (event == nullptr) {
        return 0;
    }

    const QPoint pixelDelta = event->pixelDelta();
    if (!pixelDelta.isNull()) {
        return pixelDelta.y();
    }
    return event->angleDelta().y();
}

ScreenshotToolPaletteButtonMetrics styleButtonMetrics(qreal physicalScale) {
    return ScreenshotToolPaletteButtonMetrics{
        STYLE_BUTTON_SIZE,
        STYLE_ICON_SIZE,
        physicalScale,
    };
}

ScreenshotToolPaletteButtonMetrics actionButtonMetrics(qreal physicalScale) {
    return ScreenshotToolPaletteButtonMetrics{screenshot_action_toolbar::ControlSize,
                                              screenshot_action_toolbar::IconSize, physicalScale};
}

bool hasSelectedCanvasElements(const SnowCanvasStyleToolbarState& state) {
    return state.source == SnowCanvasStyleToolbarSource::SelectedSpeechBubble ||
           state.source == SnowCanvasStyleToolbarSource::SelectedRectangle ||
           state.source == SnowCanvasStyleToolbarSource::SelectedArrow ||
           state.source == SnowCanvasStyleToolbarSource::SelectedDistance ||
           state.source == SnowCanvasStyleToolbarSource::SelectedAngle ||
           state.source == SnowCanvasStyleToolbarSource::SelectedBracket ||
           state.source == SnowCanvasStyleToolbarSource::SelectedLine ||
           state.source == SnowCanvasStyleToolbarSource::SelectedFreeDraw ||
           state.source == SnowCanvasStyleToolbarSource::SelectedRectangleHighlight ||
           state.source == SnowCanvasStyleToolbarSource::SelectedPenHighlight ||
           state.source == SnowCanvasStyleToolbarSource::SelectedSpotlight ||
           state.source == SnowCanvasStyleToolbarSource::SelectedMagnifier ||
           state.source == SnowCanvasStyleToolbarSource::SelectedRectangleFilter ||
           state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter ||
           state.source == SnowCanvasStyleToolbarSource::SelectedText ||
           state.source == SnowCanvasStyleToolbarSource::SelectedSerialNumber;
}

bool filterTypeSupportsIntensity(SnowCanvasFilterType type) {
    return type != SnowCanvasFilterType::Grayscale && type != SnowCanvasFilterType::Inversion &&
           type != SnowCanvasFilterType::SmartErase;
}

bool toolUsesActionToolbar(ScreenshotToolPalette::Tool tool, bool moveOptionsToolbarVisible) {
    return (tool == ScreenshotToolPalette::Tool::Move && moveOptionsToolbarVisible) ||
           tool == ScreenshotToolPalette::Tool::Select ||
           tool == ScreenshotToolPalette::Tool::Ocr ||
           tool == ScreenshotToolPalette::Tool::TextTranslation ||
           tool == ScreenshotToolPalette::Tool::Qr || tool == ScreenshotToolPalette::Tool::Table ||
           tool == ScreenshotToolPalette::Tool::Document ||
           tool == ScreenshotToolPalette::Tool::Latex ||
           tool == ScreenshotToolPalette::Tool::Markdown ||
           tool == ScreenshotToolPalette::Tool::Html ||
           tool == ScreenshotToolPalette::Tool::ScrollingScreenshot;
}

std::optional<ScreenshotToolPalette::ActionFamily>
actionFamilyForTool(ScreenshotToolPalette::Tool tool) {
    switch (tool) {
    case ScreenshotToolPalette::Tool::Move:
        return ScreenshotToolPalette::ActionFamily::Move;
    case ScreenshotToolPalette::Tool::Markdown:
    case ScreenshotToolPalette::Tool::Html:
        return ScreenshotToolPalette::ActionFamily::ImageConversion;
    case ScreenshotToolPalette::Tool::Select:
        return ScreenshotToolPalette::ActionFamily::Selection;
    case ScreenshotToolPalette::Tool::Ocr:
    case ScreenshotToolPalette::Tool::TextTranslation:
        return ScreenshotToolPalette::ActionFamily::TextRecognition;
    case ScreenshotToolPalette::Tool::Document:
    case ScreenshotToolPalette::Tool::Table:
    case ScreenshotToolPalette::Tool::Latex:
    case ScreenshotToolPalette::Tool::Qr:
        return ScreenshotToolPalette::ActionFamily::TableRecognition;
    case ScreenshotToolPalette::Tool::ScrollingScreenshot:
        return ScreenshotToolPalette::ActionFamily::ScrollingRecognition;
    default:
        return std::nullopt;
    }
}

bool toolUsesStandardStyleToolbar(ScreenshotToolPalette::Tool tool) {
    switch (tool) {
    case ScreenshotToolPalette::Tool::Shape:
    case ScreenshotToolPalette::Tool::SpeechBubble:
    case ScreenshotToolPalette::Tool::Arrow:
    case ScreenshotToolPalette::Tool::Distance:
    case ScreenshotToolPalette::Tool::Angle:
    case ScreenshotToolPalette::Tool::Bracket:
    case ScreenshotToolPalette::Tool::Line:
    case ScreenshotToolPalette::Tool::Brush:
    case ScreenshotToolPalette::Tool::RectangleHighlight:
    case ScreenshotToolPalette::Tool::BrushHighlight:
    case ScreenshotToolPalette::Tool::Spotlight:
    case ScreenshotToolPalette::Tool::Magnifier:
    case ScreenshotToolPalette::Tool::AutoFilter:
    case ScreenshotToolPalette::Tool::RectangleFilter:
    case ScreenshotToolPalette::Tool::BrushFilter:
    case ScreenshotToolPalette::Tool::Eraser:
    case ScreenshotToolPalette::Tool::RectangleEraser:
    case ScreenshotToolPalette::Tool::BrushEraser:
    case ScreenshotToolPalette::Tool::Watermark:
    case ScreenshotToolPalette::Tool::Text:
    case ScreenshotToolPalette::Tool::SequenceNumber:
        return true;
    case ScreenshotToolPalette::Tool::Move:
    case ScreenshotToolPalette::Tool::Select:
    case ScreenshotToolPalette::Tool::Ocr:
    case ScreenshotToolPalette::Tool::TextTranslation:
    case ScreenshotToolPalette::Tool::Document:
    case ScreenshotToolPalette::Tool::Table:
    case ScreenshotToolPalette::Tool::Latex:
    case ScreenshotToolPalette::Tool::Qr:
    case ScreenshotToolPalette::Tool::ScrollingScreenshot:
    case ScreenshotToolPalette::Tool::Markdown:
    case ScreenshotToolPalette::Tool::Html:
        return false;
    }
    return false;
}

namespace toolbar_settings = snow_shot::storage;

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
ScreenshotToolPalette::Tool tableQrToolFromSetting(const QString& value) {
    return value == QStringLiteral("qr") ? ScreenshotToolPalette::Tool::Qr
                                         : ScreenshotToolPalette::Tool::Table;
}

QString tableQrToolSetting(ScreenshotToolPalette::Tool tool) {
    return tool == ScreenshotToolPalette::Tool::Qr ? QStringLiteral("qr") : QStringLiteral("table");
}

#endif
ScreenshotToolPalette::Tool filterToolFromSetting(const QString& value) {
    if (value == QStringLiteral("rectangle-filter")) {
        return ScreenshotToolPalette::Tool::RectangleFilter;
    }
    if (value == QStringLiteral("auto-filter")) {
        return ScreenshotToolPalette::Tool::AutoFilter;
    }
    return ScreenshotToolPalette::Tool::BrushFilter;
}

QString filterToolSetting(ScreenshotToolPalette::Tool tool) {
    if (tool == ScreenshotToolPalette::Tool::RectangleFilter) {
        return QStringLiteral("rectangle-filter");
    }
    if (tool == ScreenshotToolPalette::Tool::AutoFilter) {
        return QStringLiteral("auto-filter");
    }
    return QStringLiteral("pen-filter");
}

ScreenshotToolPalette::Tool eraserToolFromSetting(const QString& value) {
    if (value == QStringLiteral("rectangle-eraser"))
        return ScreenshotToolPalette::Tool::RectangleEraser;
    if (value == QStringLiteral("brush-eraser"))
        return ScreenshotToolPalette::Tool::BrushEraser;
    return ScreenshotToolPalette::Tool::Eraser;
}

QString eraserToolSetting(ScreenshotToolPalette::Tool tool) {
    if (tool == ScreenshotToolPalette::Tool::RectangleEraser)
        return QStringLiteral("rectangle-eraser");
    if (tool == ScreenshotToolPalette::Tool::BrushEraser)
        return QStringLiteral("brush-eraser");
    return QStringLiteral("eraser");
}

ScreenshotToolPalette::Tool highlightToolFromSetting(const QString& value) {
    return value == QStringLiteral("rectangle-highlight")
               ? ScreenshotToolPalette::Tool::RectangleHighlight
               : ScreenshotToolPalette::Tool::BrushHighlight;
}

QString highlightToolSetting(ScreenshotToolPalette::Tool tool) {
    return tool == ScreenshotToolPalette::Tool::RectangleHighlight
               ? QStringLiteral("rectangle-highlight")
               : QStringLiteral("pen-highlight");
}

QString actionToolShortcutId(const QString& itemId) {
    if (itemId == QStringLiteral("barcode-recognition")) {
        return QStringLiteral("qr_code_recognition");
    }
    if (itemId == QStringLiteral("table-recognition")) {
        return QStringLiteral("table_recognition");
    }
    if (itemId == QStringLiteral("record-screen")) {
        return QStringLiteral("video_recording");
    }
    if (itemId == QStringLiteral("pin-to-screen")) {
        return QStringLiteral("pin_to_screen");
    }
    if (itemId == QStringLiteral("pin-window-to-screen")) {
        return QStringLiteral("pin_window_to_screen");
    }
    if (itemId == QStringLiteral("text-recognition")) {
        return QStringLiteral("text_recognition");
    }
    if (itemId == QStringLiteral("text-translation")) {
        return QStringLiteral("text_translation");
    }
    if (itemId == QStringLiteral("scrolling-screenshot")) {
        return QStringLiteral("scrolling_screenshot");
    }
    if (itemId == QStringLiteral("upload-to-cloud"))
        return QStringLiteral("upload_to_cloud");
    if (itemId == QStringLiteral("print")) {
        return QStringLiteral("print");
    }
    if (itemId == QStringLiteral("save-as-file")) {
        return QStringLiteral("save_as_file");
    }
    if (itemId == QStringLiteral("image-editing")) {
        return QStringLiteral("image_editing");
    }
    if (itemId == QStringLiteral("quick-save")) {
        return QStringLiteral("quick_save");
    }
    if (itemId == QStringLiteral("copy")) {
        return QStringLiteral("copy_to_clipboard");
    }
    if (itemId == QStringLiteral("cancel")) {
        return QStringLiteral("cancel_screenshot");
    }
    return {};
}

std::optional<ScreenshotToolPalette::Tool> actionTool(const QString& itemId) {
    if (itemId == QStringLiteral("latex-recognition"))
        return ScreenshotToolPalette::Tool::Latex;
    if (itemId == QStringLiteral("convert-to-markdown")) {
        return ScreenshotToolPalette::Tool::Markdown;
    }
    if (itemId == QStringLiteral("convert-to-html")) {
        return ScreenshotToolPalette::Tool::Html;
    }
    if (itemId == QStringLiteral("barcode-recognition")) {
        return ScreenshotToolPalette::Tool::Qr;
    }
    if (itemId == QStringLiteral("document-recognition"))
        return ScreenshotToolPalette::Tool::Document;
    if (itemId == QStringLiteral("table-recognition")) {
        return ScreenshotToolPalette::Tool::Table;
    }
    if (itemId == QStringLiteral("text-recognition")) {
        return ScreenshotToolPalette::Tool::Ocr;
    }
    if (itemId == QStringLiteral("text-translation")) {
        return ScreenshotToolPalette::Tool::TextTranslation;
    }
    if (itemId == QStringLiteral("scrolling-screenshot")) {
        return ScreenshotToolPalette::Tool::ScrollingScreenshot;
    }
    return std::nullopt;
}

QString actionToolItemId(ScreenshotToolPalette::Tool tool) {
    switch (tool) {
    case ScreenshotToolPalette::Tool::Latex:
        return QStringLiteral("latex-recognition");
    case ScreenshotToolPalette::Tool::Markdown:
        return QStringLiteral("convert-to-markdown");
    case ScreenshotToolPalette::Tool::Html:
        return QStringLiteral("convert-to-html");
    case ScreenshotToolPalette::Tool::Qr:
        return QStringLiteral("barcode-recognition");
    case ScreenshotToolPalette::Tool::Document:
        return QStringLiteral("document-recognition");
    case ScreenshotToolPalette::Tool::Table:
        return QStringLiteral("table-recognition");
    case ScreenshotToolPalette::Tool::Ocr:
        return QStringLiteral("text-recognition");
    case ScreenshotToolPalette::Tool::TextTranslation:
        return QStringLiteral("text-translation");
    case ScreenshotToolPalette::Tool::ScrollingScreenshot:
        return QStringLiteral("scrolling-screenshot");
    default:
        return {};
    }
}

int actionToolIndex(const QString& itemId, bool recording = false) {
    const auto& descriptors =
        recording ? toolbar_layout::recordingDescriptors() : toolbar_layout::actionDescriptors();
    for (int index = 0; index < descriptors.size(); ++index) {
        if (itemId == QLatin1String(descriptors.at(index).id)) {
            return index;
        }
    }
    return -1;
}

const toolbar_layout::EditorDescriptor* paletteActionDescriptor(const QString& itemId,
                                                                bool recording) {
    return recording ? toolbar_layout::recordingDescriptor(itemId)
                     : toolbar_layout::actionDescriptor(itemId);
}

ScreenshotToolPalette::Tool drawingToolFromItem(toolbar_layout::Item item) {
    switch (item) {
    case toolbar_layout::Item::Select:
        return ScreenshotToolPalette::Tool::Select;
    case toolbar_layout::Item::Shape:
        return ScreenshotToolPalette::Tool::Shape;
    case toolbar_layout::Item::SpeechBubble:
        return ScreenshotToolPalette::Tool::SpeechBubble;
    case toolbar_layout::Item::Arrow:
        return ScreenshotToolPalette::Tool::Arrow;
    case toolbar_layout::Item::Distance:
        return ScreenshotToolPalette::Tool::Distance;
    case toolbar_layout::Item::Angle:
        return ScreenshotToolPalette::Tool::Angle;
    case toolbar_layout::Item::Bracket:
        return ScreenshotToolPalette::Tool::Bracket;
    case toolbar_layout::Item::Line:
        return ScreenshotToolPalette::Tool::Line;
    case toolbar_layout::Item::Brush:
        return ScreenshotToolPalette::Tool::Brush;
    case toolbar_layout::Item::Highlighter:
        return ScreenshotToolPalette::Tool::BrushHighlight;
    case toolbar_layout::Item::Spotlight:
        return ScreenshotToolPalette::Tool::Spotlight;
    case toolbar_layout::Item::Magnifier:
        return ScreenshotToolPalette::Tool::Magnifier;
    case toolbar_layout::Item::Text:
        return ScreenshotToolPalette::Tool::Text;
    case toolbar_layout::Item::SequenceNumber:
        return ScreenshotToolPalette::Tool::SequenceNumber;
    case toolbar_layout::Item::Filter:
        return ScreenshotToolPalette::Tool::BrushFilter;
    case toolbar_layout::Item::Eraser:
        return ScreenshotToolPalette::Tool::Eraser;
    case toolbar_layout::Item::Watermark:
        return ScreenshotToolPalette::Tool::Watermark;
    }
    return ScreenshotToolPalette::Tool::Shape;
}

ScreenshotToolPalette::Tool toolbarFacingDrawingTool(ScreenshotToolPalette::Tool tool) {
    return tool == ScreenshotToolPalette::Tool::RectangleHighlight
               ? ScreenshotToolPalette::Tool::BrushHighlight
               : tool;
}

QString drawingToolItemId(ScreenshotToolPalette::Tool tool) {
    switch (toolbarFacingDrawingTool(tool)) {
    case ScreenshotToolPalette::Tool::Select:
        return QStringLiteral("select");
    case ScreenshotToolPalette::Tool::Shape:
        return QStringLiteral("shape");
    case ScreenshotToolPalette::Tool::SpeechBubble:
        return QStringLiteral("speech-bubble");
    case ScreenshotToolPalette::Tool::Arrow:
        return QStringLiteral("arrow");
    case ScreenshotToolPalette::Tool::Distance:
        return QStringLiteral("distance");
    case ScreenshotToolPalette::Tool::Angle:
        return QStringLiteral("angle");
    case ScreenshotToolPalette::Tool::Bracket:
        return QStringLiteral("bracket");
    case ScreenshotToolPalette::Tool::Line:
        return QStringLiteral("line");
    case ScreenshotToolPalette::Tool::Brush:
        return QStringLiteral("free-draw");
    case ScreenshotToolPalette::Tool::BrushHighlight:
        return QStringLiteral("highlighter");
    case ScreenshotToolPalette::Tool::Spotlight:
        return QStringLiteral("spotlight");
    case ScreenshotToolPalette::Tool::Magnifier:
        return QStringLiteral("magnifier");
    case ScreenshotToolPalette::Tool::Text:
        return QStringLiteral("text");
    case ScreenshotToolPalette::Tool::SequenceNumber:
        return QStringLiteral("serial-number");
    case ScreenshotToolPalette::Tool::AutoFilter:
    case ScreenshotToolPalette::Tool::RectangleFilter:
    case ScreenshotToolPalette::Tool::BrushFilter:
        return QStringLiteral("filter");
    case ScreenshotToolPalette::Tool::Eraser:
    case ScreenshotToolPalette::Tool::RectangleEraser:
    case ScreenshotToolPalette::Tool::BrushEraser:
        return QStringLiteral("eraser");
    case ScreenshotToolPalette::Tool::Watermark:
        return QStringLiteral("watermark");
    default:
        return {};
    }
}

QString drawingShortcutToolIdForItemId(const QString& itemId) {
    if (itemId == QStringLiteral("magnifier") || itemId == QStringLiteral("line") ||
        itemId == QStringLiteral("spotlight") || itemId == QStringLiteral("distance") ||
        itemId == QStringLiteral("angle") || itemId == QStringLiteral("bracket")) {
        return itemId;
    }
    if (itemId == QStringLiteral("select")) {
        return QStringLiteral("select");
    }
    if (itemId == QStringLiteral("shape")) {
        return QStringLiteral("shape");
    }
    if (itemId == QStringLiteral("speech-bubble")) {
        return QStringLiteral("speech_bubble");
    }
    if (itemId == QStringLiteral("arrow")) {
        return QStringLiteral("arrow");
    }
    if (itemId == QStringLiteral("free-draw")) {
        return QStringLiteral("brush");
    }
    if (itemId == QStringLiteral("highlighter")) {
        return QStringLiteral("highlight");
    }
    if (itemId == QStringLiteral("text")) {
        return QStringLiteral("text");
    }
    if (itemId == QStringLiteral("serial-number")) {
        return QStringLiteral("serial_number");
    }
    if (itemId == QStringLiteral("filter")) {
        return QStringLiteral("filter");
    }
    if (itemId == QStringLiteral("eraser")) {
        return QStringLiteral("eraser");
    }
    if (itemId == QStringLiteral("watermark")) {
        return QStringLiteral("watermark");
    }
    return {};
}

QString drawingShortcutToolIdForTooltipSource(const QString& source) {
    if (source == QStringLiteral("Symbol annotation")) {
        return QStringLiteral("bracket");
    }
    if (source == QStringLiteral("Angle annotation")) {
        return QStringLiteral("angle");
    }
    if (source == QStringLiteral("Distance annotation")) {
        return QStringLiteral("distance");
    }
    if (source == QStringLiteral("Line")) {
        return QStringLiteral("line");
    }
    if (source == QStringLiteral("Magnifier")) {
        return QStringLiteral("magnifier");
    }
    if (source == QStringLiteral("Spotlight")) {
        return QStringLiteral("spotlight");
    }
    if (source == QStringLiteral("Select elements")) {
        return QStringLiteral("select");
    }
    if (source == QStringLiteral("Speech bubble")) {
        return QStringLiteral("speech_bubble");
    }
    if (source == QStringLiteral("Shape")) {
        return QStringLiteral("shape");
    }
    if (source == QStringLiteral("Arrow")) {
        return QStringLiteral("arrow");
    }
    if (source == QStringLiteral("Brush")) {
        return QStringLiteral("brush");
    }
    if (source == QStringLiteral("Highlight") || source == QStringLiteral("Brush highlight")) {
        return QStringLiteral("highlight");
    }
    if (source == QStringLiteral("Text")) {
        return QStringLiteral("text");
    }
    if (source == QStringLiteral("Sequence number")) {
        return QStringLiteral("serial_number");
    }
    if (source == QStringLiteral("Mosaic")) {
        return QStringLiteral("filter");
    }
    if (source == QStringLiteral("Eraser")) {
        return QStringLiteral("eraser");
    }
    if (source == QStringLiteral("Reset")) {
        return QStringLiteral("reset_canvas");
    }
    if (source == QStringLiteral("Watermark")) {
        return QStringLiteral("watermark");
    }
    return {};
}

void applyScreenshotShortcutTooltip(QWidget* widget, const QString& source,
                                    const QString& actionId) {
    if (widget == nullptr || source.isEmpty() || actionId.isEmpty()) {
        return;
    }

    widget->setProperty("snowShotScreenshotShortcutTooltipSource", source);
    widget->setProperty("snowShotScreenshotShortcutTooltipActionId", actionId);
    const auto shortcuts = snow_shot::storage::ScreenshotShortcutSettings().shortcuts(actionId);
    const QString displayShortcuts =
        snow_shot::presentation::formatShortcutListDisplayText(shortcuts);
    const QString title = ScreenshotToolPaletteTranslationText(source).translated();
    if (displayShortcuts.isEmpty()) {
        configureScreenshotToolPaletteTooltip(widget, ScreenshotToolPaletteTranslationText(source));
        return;
    }

    configureScreenshotToolPaletteTooltip(
        widget, ScreenshotToolPaletteTranslationText(QStringLiteral("%1 (%2)"))
                    .arg(title)
                    .arg(displayShortcuts));
    const QByteArray sourceUtf8 = source.toUtf8();
    setScreenshotToolPaletteAccessibleNameSource(widget, sourceUtf8.constData());
    widget->setAccessibleName(title);
}

void applyPinToScreenShortcutTooltip(QWidget* widget, const QString& source,
                                     const QString& actionId) {
    if (widget == nullptr || source.isEmpty() || actionId.isEmpty()) {
        return;
    }

    widget->setProperty("snowShotPinToScreenShortcutTooltipSource", source);
    widget->setProperty("snowShotPinToScreenShortcutTooltipActionId", actionId);
    const auto shortcuts = snow_shot::storage::PinToScreenShortcutSettings().shortcuts(actionId);
    const QString displayShortcuts =
        snow_shot::presentation::formatShortcutListDisplayText(shortcuts);
    const QString title = ScreenshotToolPaletteTranslationText(source).translated();
    if (displayShortcuts.isEmpty()) {
        configureScreenshotToolPaletteTooltip(widget, ScreenshotToolPaletteTranslationText(source));
        return;
    }

    configureScreenshotToolPaletteTooltip(
        widget, ScreenshotToolPaletteTranslationText(QStringLiteral("%1 (%2)"))
                    .arg(title)
                    .arg(displayShortcuts));
    setScreenshotToolPaletteAccessibleNameSource(widget, source.toUtf8().constData());
    widget->setAccessibleName(title);
}

void applyScreenRecordingShortcutTooltip(QWidget* widget, const QString& source,
                                         const QString& actionId) {
    if (widget == nullptr || source.isEmpty() || actionId.isEmpty()) {
        return;
    }

    const auto shortcuts =
        snow_shot::storage::ScreenRecordingShortcutSettings().shortcuts(actionId);
    const QString displayShortcuts =
        snow_shot::presentation::formatShortcutListDisplayText(shortcuts);
    const QString title = ScreenshotToolPaletteTranslationText(source).translated();
    if (displayShortcuts.isEmpty()) {
        configureScreenshotToolPaletteTooltip(widget, ScreenshotToolPaletteTranslationText(source));
        return;
    }

    configureScreenshotToolPaletteTooltip(
        widget, ScreenshotToolPaletteTranslationText(QStringLiteral("%1 (%2)"))
                    .arg(title)
                    .arg(displayShortcuts));
    setScreenshotToolPaletteAccessibleNameSource(widget, source.toUtf8().constData());
    widget->setAccessibleName(title);
}

void applyDrawingShortcutTooltip(QWidget* widget, const QString& source,
                                 const QString& itemId = QString()) {
    if (widget == nullptr || source.isEmpty()) {
        return;
    }

    const QString toolId = itemId.isEmpty() ? drawingShortcutToolIdForTooltipSource(source)
                                            : drawingShortcutToolIdForItemId(itemId);
    if (toolId.isEmpty()) {
        return;
    }

    widget->setProperty("snowShotDrawingShortcutTooltipSource", source);
    const auto shortcuts = snow_shot::storage::DrawingShortcutSettings().shortcuts(toolId);
    const QString displayShortcuts =
        snow_shot::presentation::formatShortcutListDisplayText(shortcuts);

    const QString title = ScreenshotToolPaletteTranslationText(source).translated();
    widget->setToolTip(displayShortcuts.isEmpty()
                           ? title
                           : QStringLiteral("%1 (%2)").arg(title, displayShortcuts));
    widget->setAccessibleName(title);
}

std::optional<snow_shot::storage::ScreenshotToolbarLayout>
initialToolbarLayout(const ScreenshotToolPalette::Options& options) {
    if (options.toolbarLayout.has_value()) {
        return toolbar_layout::normalizedLayout(*options.toolbarLayout);
    }
    const bool hasDrawingTools =
        options.showShapeTool || options.showSpeechBubbleTool || options.showArrowTool ||
        options.showDistanceTool || options.showBracketTool || options.showAngleTool ||
        options.showLineTool || options.showBrushTool || options.showHighlightTool ||
        options.showRectangleHighlightTool || options.showBrushHighlightTool ||
        options.showSpotlightTool || options.showMagnifierTool || options.showTextTool ||
        options.showSequenceNumberTool || options.showFilterTool || options.showEraserTool ||
        options.showWatermarkTool;
    return hasDrawingTools ? std::optional(toolbar_layout::normalizedLayout(
                                 snow_shot::storage::ScreenshotToolbarLayout{}))
                           : std::nullopt;
}

snow_shot::storage::ScreenshotToolbarLayout
initialActionToolsLayout(const ScreenshotToolPalette::Options& options) {
    return toolbar_layout::normalizedLayout(
        options.actionToolsLayout.value_or(snow_shot::storage::ScreenshotToolbarLayout{}),
        options.showRecordingControls
            ? snow_shot::storage::ScreenshotToolbarLayoutKind::RecordingActionTools
            : options.actionToolsLayoutKind);
}

ScreenshotToolPalette::Options effectivePaletteOptions(ScreenshotToolPalette::Options options) {
    if (options.showRecordingControls) {
        options.actionToolsLayoutKind =
            snow_shot::storage::ScreenshotToolbarLayoutKind::RecordingActionTools;
    }
    return options;
}

int drawTemplateIndex(const QString& key) {
    const QString prefix = QStringLiteral("draw-template:");
    if (!key.startsWith(prefix)) {
        return -1;
    }
    bool ok = false;
    const int index = key.sliced(prefix.size()).toInt(&ok);
    return ok ? index : -1;
}

class DrawTemplateOptionActionDelegate final : public QAbstractItemDelegate {
  public:
    DrawTemplateOptionActionDelegate(adqt::widgets::AdSelect* select, QListView* view,
                                     QAbstractItemDelegate* baseDelegate,
                                     std::function<void(int)> deleteRequested)
        : QAbstractItemDelegate(select), m_view(view), m_baseDelegate(baseDelegate),
          m_deleteRequested(std::move(deleteRequested)) {
        if (m_view != nullptr && m_view->viewport() != nullptr) {
            m_view->viewport()->installEventFilter(this);
        }
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return m_baseDelegate != nullptr ? m_baseDelegate->sizeHint(option, index) : QSize();
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        if (m_baseDelegate != nullptr) {
            m_baseDelegate->paint(painter, option, index);
        }
        if (painter == nullptr || m_view == nullptr ||
            (option.state & QStyle::State_MouseOver) == 0 ||
            drawTemplateIndex(index.data(Qt::UserRole).toString()) < 0) {
            return;
        }
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(m_view);
        const QRect action(option.rect.right() - 31, option.rect.top(), 32, option.rect.height());
        const bool hovered = m_hovered == index.data(Qt::UserRole).toString();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->fillRect(action.adjusted(-4, 0, 0, 0), theme.colorBgElevated);
        painter->fillRect(action.adjusted(-4, 0, 0, 0), theme.colorFillTertiary);
        if (hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(theme.colorErrorBgHover);
            painter->drawRoundedRect(action.adjusted(-4, 2, -2, -2), 4, 4);
        }
        const auto colors =
            adqt::icons::IconColors::primary(hovered ? theme.colorErrorHover : theme.colorError);
        const QPixmap icon = adqt::icons::renderIconPixmap(
            outlined_icons::IconDelete(colors), {QSize(16, 16), m_view->devicePixelRatioF()});
        painter->drawPixmap(action.center() - QPoint(8, 8), icon);
        painter->restore();
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (m_view == nullptr || watched != m_view->viewport() || event == nullptr) {
            return QAbstractItemDelegate::eventFilter(watched, event);
        }
        if (event->type() == QEvent::Leave) {
            m_hovered.clear();
            m_pressed.clear();
            m_view->viewport()->update();
            return false;
        }
        if (event->type() != QEvent::MouseMove && event->type() != QEvent::MouseButtonPress &&
            event->type() != QEvent::MouseButtonRelease &&
            event->type() != QEvent::MouseButtonDblClick) {
            return false;
        }
        auto* mouse = static_cast<QMouseEvent*>(event);
        const QModelIndex index = m_view->indexAt(mouse->position().toPoint());
        const QString key = index.data(Qt::UserRole).toString();
        const QRect action(m_view->visualRect(index).right() - 31, m_view->visualRect(index).top(),
                           32, m_view->visualRect(index).height());
        const bool overAction = index.isValid() && drawTemplateIndex(key) >= 0 &&
                                action.contains(mouse->position().toPoint());
        const QString nextHovered = overAction ? key : QString();
        if (m_hovered != nextHovered) {
            m_hovered = nextHovered;
            m_view->viewport()->update();
        }
        if (event->type() == QEvent::MouseMove || mouse->button() != Qt::LeftButton) {
            return false;
        }
        if (event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseButtonDblClick) {
            m_pressed = overAction ? key : QString();
            return overAction;
        }
        if (event->type() == QEvent::MouseButtonRelease && !m_pressed.isEmpty()) {
            const QString pressed = std::exchange(m_pressed, {});
            if (overAction && key == pressed && m_deleteRequested) {
                m_deleteRequested(drawTemplateIndex(key));
            }
            return true;
        }
        return false;
    }

  private:
    QPointer<QListView> m_view;
    QPointer<QAbstractItemDelegate> m_baseDelegate;
    std::function<void(int)> m_deleteRequested;
    QString m_hovered;
    QString m_pressed;
};

} // namespace

ScreenshotToolPalette::ScreenshotToolPalette(const Options& options, QWidget* parent)
    : QWidget(parent), m_styleDefaults(options.styleDefaults),
      m_options(effectivePaletteOptions(options)),
      m_moveOptionsToolbarVisible(options.enableMoveOptionsToolbar),
      m_toolbarLayout(initialToolbarLayout(options)),
      m_actionToolsLayout(initialActionToolsLayout(options)),
      m_actionToolsLayoutExplicit(options.actionToolsLayout.has_value()) {
    m_documentRecognitionModelState.selection = screenshotDedicatedRecognitionModelId();
    m_tableRecognitionModelState.selection = screenshotDefaultVisionRecognitionModelId();
    m_latexRecognitionModelState.selection = screenshotDefaultVisionRecognitionModelId();
    const toolbar_settings::ScreenshotToolbarSettings settings;
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_tableQrEntryTool = tableQrToolFromSetting(settings.tableQrTool());
#endif
    m_lastFilterTool = filterToolFromSetting(settings.lastFilterTool());
    m_lastHighlightTool = highlightToolFromSetting(settings.lastHighlightTool());
    m_lastEraserTool = eraserToolFromSetting(settings.lastEraserTool());

    setAttribute(Qt::WA_TranslucentBackground, !options.preserveParentBackground);
    setAttribute(Qt::WA_NoSystemBackground, !options.preserveParentBackground);
    setAutoFillBackground(false);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto* layout = new QVBoxLayout(this);
    m_rootLayout = layout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.ctor.style_controls");
        m_styleControls = std::make_unique<ScreenshotToolPaletteStyleControls>(
            ScreenshotToolPaletteStyleControlCallbacks{
                [this](const SnowCanvasShapeStyle& style, quint32 properties,
                       SnowCanvasShapeKind kind) {
                    static_cast<void>(
                        submitStyleEdit(SnowCanvasShapeEdit{style, properties, kind}));
                },
                [this](const SnowCanvasDistanceStyle& style, quint32 properties) {
                    static_cast<void>(submitStyleEdit(SnowCanvasDistanceEdit{style, properties}));
                },
                [this](const SnowCanvasAngleStyle& style, quint32 properties) {
                    const auto target = m_styleControls->styleState().showingSelectedAngle
                                            ? SnowCanvasStyleEditTarget::Selection
                                            : SnowCanvasStyleEditTarget::Creation;
                    static_cast<void>(
                        submitStyleEdit(SnowCanvasAngleStyleEdit{style, properties, target}));
                },
                [this](const SnowCanvasBracketStyle& style, quint32 properties) {
                    const auto target = m_styleControls->styleState().showingSelectedBracket
                                            ? SnowCanvasStyleEditTarget::Selection
                                            : SnowCanvasStyleEditTarget::Creation;
                    return submitStyleEdit(SnowCanvasBracketStyleEdit{style, properties, target});
                },
                [this](const SnowCanvasTextStyle& style, quint32 properties) {
                    static_cast<void>(submitStyleEdit(SnowCanvasTextEdit{style, properties}));
                },
                [this]() { emit textStylePopupInteractionBegan(); },
                [this]() { emit textStylePopupInteractionEnded(); },
                [this](const SnowCanvasSerialNumberStyle& style, quint32 properties) {
                    static_cast<void>(
                        submitStyleEdit(SnowCanvasSerialNumberEdit{style, properties}));
                },
                [this]() { emit sequenceNumberDecrementRequested(); },
                [this]() { emit sequenceNumberIncrementRequested(); },
                [this]() { emit sequenceNumberCreateTextRequested(); },
                [this](const SnowCanvasWatermarkEdit& edit) {
                    const QPointer<ScreenshotToolPalette> lifetime(this);
                    const bool applied = submitStyleEdit(edit);
                    if (lifetime) {
                        m_styleControls->refreshWatermarkTextPreview();
                    }
                    return applied;
                },
                [this](const SnowCanvasWatermarkConfig& config) {
                    emit watermarkPreviewChanged(config);
                },
                [this]() {
                    applyCumulativeStyleLayoutMetrics(m_activeStyleControlsWidget);
                    updateToolbarGeometry();
                    emit visibleContentChanged();
                },
                [this](adqt::widgets::AdColorPicker* picker) {
                    emit canvasColorSamplingRequested(picker);
                },
                [this]() {
                    return m_watermarkTemplateModalOwnerWindow
                               ? m_watermarkTemplateModalOwnerWindow.data()
                               : window();
                },
                [this](const SnowCanvasMagnifierStyle& style, quint32 properties) {
                    static_cast<void>(submitStyleEdit(SnowCanvasMagnifierEdit{
                        style, properties,
                        m_styleControls->styleState().showingSelectedMagnifier
                            ? SnowCanvasStyleEditTarget::Selection
                            : SnowCanvasStyleEditTarget::Creation}));
                },
                options.dialogModality,
                [this](const SnowCanvasStyleEdit& edit) {
                    return !m_stylePreviewHandler || m_stylePreviewHandler(edit);
                },
                [this] { return !m_finishStylePreview || m_finishStylePreview(); },
                [this] {
                    if (m_cancelStylePreview)
                        m_cancelStylePreview();
                },
                [this](QWidget* trigger, QWheelEvent* event) {
                    return routeNumericSliderWheel(trigger, event);
                },
            },
            m_styleDefaults, options.watermarkTemplateClock);
    }

    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.ctor.main_toolbar");
        createMainToolbar(options);
    }
    if (options.enableStyleToolbar) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.ctor.secondary_shell");
        createSecondaryToolbarShell();
    }
    if (options.showRecordingControls) {
        createRecordingExportSettingsToolbar();
    }
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.ctor.initial_layout");
        updateToolbarGeometry();
        resetStyleState();
    }
    if (options.showRecordingControls && options.recordingDrawingMode) {
        setRecordingExportSettingsVisible(true);
    }
    installWheelFilters(this);

    const auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
    connect(&themeManager, &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
            [this](const snow_shot::presentation::styles::ThemeColorScheme&) {
                const QString separatorStyle = ScreenshotToolbarPanel::separatorStyleSheet();
                for (QFrame* separator : std::as_const(m_styleSeparatorFrames)) {
                    if (separator != nullptr) {
                        separator->setStyleSheet(separatorStyle);
                    }
                }
                refreshThemeDependentIcons();
                refreshFilterEditorMetrics(m_filterEditor);
                refreshFilterEditorMetrics(m_brushFilterEditor);
                ScreenshotToolPaletteSliderEditor spotlightEditor;
                spotlightEditor.icon = m_spotlightOpacityIcon;
                spotlightEditor.slider = m_spotlightOpacitySlider;
                spotlightEditor.iconRef = custom_outlined_icons::Opacity();
                spotlightEditor.baseIconSize = COMPACT_SLIDER_ICON_SIZE;
                spotlightEditor.baseSliderWidth = COMPACT_SLIDER_WIDTH;
                configureScreenshotToolPaletteSliderEditor(spotlightEditor,
                                                           styleButtonMetrics(m_physicalScale));
            });
    connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
            &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, this,
            &ScreenshotToolPalette::refreshShortcutTooltips);

    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        const auto refreshColor = [this] {
            const snow_shot::storage::DrawingSettings settings;
            setSharedCreationColor(settings.syncToolColors()
                                       ? std::optional<QColor>(settings.sharedToolColor())
                                       : std::nullopt);
        };
        refreshColor();
        connect(&storage.configuration(), &snow_shot::storage::ConfigurationStore::valueChanged,
                this, [this, refreshColor](const QString& key, const QJsonValue& value) {
                    if (key == QStringLiteral("drawing/sync_tool_colors") ||
                        key == QStringLiteral("drawing/shared_tool_color"))
                        refreshColor();
                    if (key == QStringLiteral("cloud_upload/configuration")) {
                        setCloudUploadBusy(m_cloudUploadBusy);
                    } else if (key ==
                               QStringLiteral("drawing/always_show_first_toolbar_group_button")) {
                        refreshShortcutTooltips();
                    } else if (key.startsWith(QStringLiteral("screenshot_shortcuts/")) ||
                               key.startsWith(QStringLiteral("drawing_shortcuts/")) ||
                               key.startsWith(QStringLiteral("pin_to_screen_shortcuts/")) ||
                               key.startsWith(QStringLiteral("screen_recording_shortcuts/")) ||
                               key == QStringLiteral("global_shortcuts/global_canvas")) {
                        refreshShortcutTooltips();
                    } else if (key == QStringLiteral("screenshot_toolbar/last_filter_tool")) {
                        m_lastFilterTool = filterToolFromSetting(value.toString());
                    } else if (key == QStringLiteral("screenshot_toolbar/last_eraser_tool")) {
                        m_lastEraserTool = eraserToolFromSetting(value.toString());
                    } else if (key == QStringLiteral("screenshot_toolbar/last_highlight_tool")) {
                        m_lastHighlightTool = highlightToolFromSetting(value.toString());
                    } else if (key == QStringLiteral("text_recognition/model_type")) {
                        syncTextRecognitionModelSelection();
                    }
                });
    }
    setCloudUploadBusy(m_cloudUploadBusy);
    m_scaleScope = new adqt::widgets::AdControlScaleScope(this, this);
    connect(this, &ScreenshotToolPalette::materializedScope, this, [this](QWidget* scope) {
        if (!m_scaleScope->applyCurrentScaleToSubtree(scope)) {
            // Detached popup contents intentionally retain monitor-scaled metrics.
            auto* popupScope = scope->findChild<adqt::widgets::AdControlScaleScope*>(
                QString(), Qt::FindDirectChildrenOnly);
            if (popupScope == nullptr)
                popupScope = new adqt::widgets::AdControlScaleScope(scope, scope);
            popupScope->applyCurrentScaleToSubtree(scope);
        }
    });
    m_scaleScope->applyCurrentScaleToSubtree(this);
}

ScreenshotToolPalette::~ScreenshotToolPalette() {
    cancelNumericSliderEdits();
    finishScrollingSelectionMove();
    m_destroying = true;
    m_styleControls->closeWatermarkTextEditor(false);
    m_styleControls->clearTextStylePopupInteractions();
    for (const DrawingToolGroup& group : std::as_const(m_drawingToolGroups)) {
        if (group.popover != nullptr) {
            group.popover->hide();
        }
    }
    for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
        if (group.popover != nullptr) {
            group.popover->hide();
        }
    }
    evictSecondaryToolbarContents();
    // Close the settings dialog while the palette is still alive so it restores
    // focus and tears down its own window instead of being destroyed as a child
    // while still mapped.
    if (m_recordSettingsModal != nullptr) {
        m_recordSettingsModal->close();
    }
}

void ScreenshotToolPalette::hideEvent(QHideEvent* event) {
    m_styleControls->clearTextStylePopupInteractions();
    QWidget::hideEvent(event);
}

QWidget* ScreenshotToolPalette::mainPanel() const {
    return m_mainPanel;
}

QWidget* ScreenshotToolPalette::actionPanel() const {
    return m_selectActionPanel;
}

QWidget* ScreenshotToolPalette::stylePanel() const {
    return m_rectangleStylePanel;
}

QWidget* ScreenshotToolPalette::recordingExportSettingsPanel() const {
    return m_recordExportSettingsPanel;
}

QWidget* ScreenshotToolPalette::recordingTrimPanel() const {
    return m_recordTrimPanel;
}

QWidget* ScreenshotToolPalette::dragHandle() const {
    return m_mainPanel != nullptr ? m_mainPanel->dragHandle() : nullptr;
}

QWidget* ScreenshotToolPalette::trailingDragHandle() const {
    return m_mainPanel != nullptr ? m_mainPanel->trailingDragHandle() : nullptr;
}

QSize ScreenshotToolPalette::contentSizeHint() const {
    ensureLayoutApplied();
    const QSize contentSize = m_layoutResult.contentSize;
    if (!contentSize.isEmpty()) {
        return contentSize;
    }

    return sizeHint();
}

QRect ScreenshotToolPalette::occupiedContentRect() const {
    ensureLayoutApplied();
    return m_layoutResult.occupiedContentRect;
}

QRect ScreenshotToolPalette::visualContentRect() const {
    ensureLayoutApplied();
    return m_layoutResult.occupiedContentRect;
}

QRect ScreenshotToolPalette::fullContentRect() const {
    ensureLayoutApplied();
    return m_layoutResult.fullContentRect;
}

QRect ScreenshotToolPalette::bottomPlacementContentRect() const {
    return placementSnapshot().bottom.occupiedContentRect;
}

QRect ScreenshotToolPalette::topPlacementContentRect() const {
    return placementSnapshot().top.occupiedContentRect;
}

QRect ScreenshotToolPalette::topRightMainToolbarContentRect() const {
    return placementSnapshot().top.mainToolbarContentRect;
}

QRect ScreenshotToolPalette::mainToolbarContentRect() const {
    ensureLayoutApplied();
    return m_layoutResult.mainToolbarContentRect;
}

ScreenshotToolbarPlacementSnapshot ScreenshotToolPalette::placementSnapshot() const {
    ensureLayoutApplied();
    return buildPlacementSnapshot();
}

void ScreenshotToolPalette::prepareForDisplay() {
    SNOW_SHOT_RECORDING_PERF_SCOPE("palette.prepare_for_display");
    SNOW_SHOT_RECORDING_PERF_COUNTER("palette.prepare_for_display_calls", 1);
    ensureLayoutApplied();
}

bool ScreenshotToolPalette::setShadowMargins(const QMargins& margins) {
    if (m_baseShadowMargins == margins) {
        return false;
    }

    m_baseShadowMargins = margins;
    m_shadowMargins = QMargins(scaledMetric(margins.left()), scaledMetric(margins.top()),
                               scaledMetric(margins.right()), scaledMetric(margins.bottom()));
    markLayoutDirty();
    ensureLayoutApplied();
    return true;
}

bool ScreenshotToolPalette::setPhysicalScale(qreal scale) {
    return setScaleContext(
        adqt::widgets::AdControlScaleContext::fromDprsAndContentScale(1.0, 1.0, scale));
}

bool ScreenshotToolPalette::setScaleContext(const adqt::widgets::AdControlScaleContext& context) {
    return m_scaleScope != nullptr && m_scaleScope->publishScale(context);
}

void ScreenshotToolPalette::prepareControlScale(const adqt::widgets::AdControlScaleContext&) {
    m_scaleCommitActive = true;
    for (const auto& binding : m_styleEditorBindings) {
        m_scaleScope->setSubtreeDeferred(binding.controls,
                                         binding.controls != m_activeStyleControlsWidget);
    }
    // Popup content is independent even when the offscreen/InWindow backend
    // represents it as a descendant rather than a native top-level surface.
    for (auto* popover : findChildren<adqt::widgets::AdPopover*>()) {
        QWidget* content = popover->contentWidget();
        if (content != nullptr && content->findChild<adqt::widgets::AdControlScaleScope*>(
                                      QString(), Qt::FindDirectChildrenOnly) == nullptr) {
            new adqt::widgets::AdControlScaleScope(content, content);
        }
    }
}

void ScreenshotToolPalette::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    if (!qFuzzyCompare(m_physicalScale, context.logicalScale)) {
        m_physicalScale = context.logicalScale;
        ++m_metricProfileRevision;
        applyScaledToolbarMetrics();
    }

    // Popovers use their own screen's DPI and share the toolbar's size setting.
    if (qFuzzyCompare(m_toolGroupPopoverScale, context.contentScale))
        return;
    m_toolGroupPopoverScale = context.contentScale;
    const auto metrics = actionButtonMetrics(m_toolGroupPopoverScale);
    const auto configurePopovers = [&metrics](const auto& groups) {
        for (const auto& group : groups) {
            configureScreenshotToolPaletteOptionPopoverEditor(group.popover, group.optionButtons,
                                                              TOOLBAR_ITEM_SPACING, metrics);
        }
    };
    configurePopovers(m_drawingToolGroups);
    configurePopovers(m_actionToolGroups);
}

void ScreenshotToolPalette::finishControlScale(const adqt::widgets::AdControlScaleContext&) {
    // The format selector has committed its scaled font and padding by this phase.
    updateRecordingFormatMetrics();
    m_scaleCommitActive = false;
    markLayoutDirty();
    ensureLayoutApplied();
}

qreal ScreenshotToolPalette::physicalScale() const {
    return m_physicalScale;
}

void ScreenshotToolPalette::setToolbarLayout(
    const snow_shot::storage::ScreenshotToolbarLayout& layout) {
    const snow_shot::storage::ScreenshotToolbarLayout normalized =
        toolbar_layout::normalizedLayout(layout);
    if (m_toolbarLayout.has_value() && *m_toolbarLayout == normalized) {
        return;
    }
    m_toolbarLayout = normalized;
    applyMainToolbarLayout(true);
}

void ScreenshotToolPalette::setActionToolsLayout(
    const snow_shot::storage::ScreenshotToolbarLayout& layout) {
    const snow_shot::storage::ScreenshotToolbarLayout normalized =
        toolbar_layout::normalizedLayout(layout, m_options.actionToolsLayoutKind);
    m_actionToolsLayoutExplicit = true;
    if (m_actionToolsLayout == normalized) {
        return;
    }
    m_actionToolsLayout = normalized;
    applyMainToolbarLayout(true);
}

void ScreenshotToolPalette::resetStyleState() {
    m_watermarkContentRestorePending = true;
    m_styleControls->reset();
    refreshFilterEditorState(m_filterEditor, false);
    refreshFilterEditorState(m_brushFilterEditor, true);
    setSpotlightConfig(m_styleDefaults.spotlight);
    updateSelectionActionAvailability(false, 0, false);
}

void ScreenshotToolPalette::setCreationStyleDefaults(const SnowCanvasStyleDefaults& defaults) {
    m_styleControls->setCreationStyleDefaults(defaults);
    refreshFilterEditorState(m_filterEditor, false);
    refreshFilterEditorState(m_brushFilterEditor, true);
}

void ScreenshotToolPalette::setSharedCreationColor(const std::optional<QColor>& color) {
    m_styleControls->setSharedCreationColor(color);
}

void ScreenshotToolPalette::setStyleEditHandler(
    std::function<bool(const SnowCanvasStyleEdit&)> handler) {
    m_styleEditHandler = std::move(handler);
}

void ScreenshotToolPalette::setStylePreviewHandlers(
    std::function<bool(const SnowCanvasStyleEdit&)> preview, std::function<bool()> finish,
    std::function<void()> cancel) {
    m_stylePreviewHandler = std::move(preview);
    m_finishStylePreview = std::move(finish);
    m_cancelStylePreview = std::move(cancel);
}

void ScreenshotToolPalette::cancelNumericSliderEdits() {
    cancelScreenshotToolPaletteNumericSliders(this);
}

void ScreenshotToolPalette::releaseCapturePopups() {
    if (m_releasingCapturePopups) {
        return;
    }
    m_releasingCapturePopups = true;
    const QPointer<ScreenshotToolPalette> lifetime(this);
    const auto resetRelease = qScopeGuard([lifetime]() {
        if (lifetime) {
            lifetime->m_releasingCapturePopups = false;
        }
    });
    evictSecondaryToolbarContents(SecondaryToolbarEviction::CaptureEnd);
    if (!lifetime) {
        return;
    }
    setSelectionBackgroundOpacityPreview(std::nullopt);
    if (lifetime) {
        emit selectionBackgroundBlurPreviewChanged(std::nullopt);
    }
    if (lifetime && m_cancelStylePreview) {
        const auto cancel = m_cancelStylePreview;
        cancel();
    }
    if (!lifetime) {
        return;
    }
    // Group triggers live in the reusable main toolbar.
    QList<QPointer<adqt::widgets::AdPopover>> groupPopovers;
    if (m_tableQrPopover != nullptr) {
        groupPopovers.append(m_tableQrPopover);
    }
    for (const auto& group : std::as_const(m_drawingToolGroups)) {
        if (group.popover != nullptr) {
            groupPopovers.append(group.popover);
        }
    }
    for (const auto& group : std::as_const(m_actionToolGroups)) {
        if (group.popover != nullptr && group.popover != m_tableQrPopover) {
            groupPopovers.append(group.popover);
        }
    }
    for (const auto& popover : std::as_const(groupPopovers)) {
        if (!lifetime) {
            return;
        }
        if (popover) {
            popover->releasePopupResources();
        }
    }
}

ScreenshotToolPaletteNumericSliderConfig
ScreenshotToolPalette::numericSliderConfig(const char* label, int minimum, int maximum,
                                           std::function<void(int)> commit) {
    ScreenshotToolPaletteNumericSliderConfig config;
    config.label = label;
    config.minimum = minimum;
    config.maximum = maximum;
    config.commit = [commit = std::move(commit)](double value) { commit(qRound(value)); };
    config.wheel = [this](QWidget* trigger, QWheelEvent* event) {
        return routeNumericSliderWheel(trigger, event);
    };
    return config;
}

bool ScreenshotToolPalette::routeNumericSliderWheel(QWidget* trigger, QWheelEvent* event) {
    const QPointF position = trigger->rect().center();
    QWheelEvent routed(position, trigger->mapToGlobal(position), event->pixelDelta(),
                       event->angleDelta(), event->buttons(), event->modifiers(), event->phase(),
                       event->inverted(), event->source(), event->pointingDevice());
    return handleToolbarWheel(&routed, trigger);
}

bool ScreenshotToolPalette::submitStyleEdit(const SnowCanvasStyleEdit& edit) {
    if (m_styleEditHandler)
        return m_styleEditHandler(edit);
    // Standalone palettes still maintain local creation preferences without storage access.
    rememberStyleEdit(edit);
    return true;
}

void ScreenshotToolPalette::rememberTextAndArrowCreationStyles(
    const SnowCanvasStyleDefaults& defaults) {
    m_styleControls->rememberTextAndArrowCreationStyles(defaults);
}

void ScreenshotToolPalette::rememberStyleEdit(const SnowCanvasStyleEdit& edit) {
    if (const auto* watermark = std::get_if<SnowCanvasWatermarkEdit>(&edit);
        watermark != nullptr &&
        (watermark->properties & (SnowCanvasWatermarkText | SnowCanvasWatermarkTemplate)) != 0) {
        m_watermarkContentRestorePending = false;
    }
    m_styleControls->rememberStyleEdit(edit);
}

void ScreenshotToolPalette::notifyFilterStyleChanged(const SnowCanvasFilterStyle& style,
                                                     quint32 properties) {
    const auto source = m_styleControls->styleState().filterStyleSource;
    const bool pen = source == SnowCanvasStyleToolbarSource::SelectedPenFilter ||
                     source == SnowCanvasStyleToolbarSource::DefaultPenFilter ||
                     (!source.has_value() && m_activeTool == Tool::BrushFilter);
    const bool bothFamilies = (m_styleControls->styleState().filterStyleMixed &
                               SnowCanvasFilterStyleMixedContainsBothFamilies) != 0;
    if (!submitStyleEdit(SnowCanvasFilterEdit{style, properties, pen, bothFamilies}))
        return;
}

SnowCanvasStyleDefaults ScreenshotToolPalette::creationStyleDefaults() const {
    return m_styleControls != nullptr ? m_styleControls->creationStyleDefaults()
                                      : snow_shot::presentation::screenshotCanvasStyleDefaults();
}

bool ScreenshotToolPalette::stepStrokeWidth(int direction) {
    return m_styleControls->stepStrokeWidth(direction);
}

bool ScreenshotToolPalette::stepSelectionOpacity(int direction) {
    if (direction == 0 || m_activeTool != Tool::Select || !m_selectionOpacityAvailable ||
        m_selectionOpacitySlider == nullptr) {
        return false;
    }

    const int current = qRound(m_selectionOpacitySlider->value());
    const int next = std::clamp<int>(current + (direction > 0 ? 5 : -5),
                                     qRound(m_selectionOpacitySlider->minimum()),
                                     qRound(m_selectionOpacitySlider->maximum()));
    const bool mixed = m_selectionOpacitySlider->property("mixed").toBool();
    if (next == current && !mixed) {
        return false;
    }

    setSelectionOpacity(next / 100.0);
    emit selectionOpacityChanged(m_selectionOpacity);
    return true;
}

bool ScreenshotToolPalette::stepMagnifierFactor(int direction) {
    return m_styleControls->stepMagnifierFactor(direction);
}

bool ScreenshotToolPalette::stepSpotlightOpacity(int direction) {
    if (direction == 0 || m_activeTool != Tool::Spotlight || m_spotlightOpacitySlider == nullptr ||
        !m_spotlightOpacitySlider->isEnabled()) {
        return false;
    }

    const int current = qRound(m_spotlightOpacitySlider->value());
    const int next =
        std::clamp(current + (direction > 0 ? 5 : -5), qRound(m_spotlightOpacitySlider->minimum()),
                   qRound(m_spotlightOpacitySlider->maximum()));
    if (next != current) {
        m_spotlightOpacitySlider->setValue(next);
    }
    return true;
}

bool ScreenshotToolPalette::stepFilterIntensity(int direction) {
    FilterEditor& editor = m_activeTool == Tool::AutoFilter ? m_autoFilterEditor : m_filterEditor;
    if (direction == 0 ||
        (m_activeTool != Tool::RectangleFilter && m_activeTool != Tool::AutoFilter) ||
        editor.intensitySlider == nullptr || !editor.intensitySlider->isEnabled()) {
        return false;
    }

    const int current = qRound(m_styleControls->styleState().rectangleFilterStyle.strength * 100.0);
    const int next = qBound(0, current + (direction > 0 ? 1 : -1), 100);
    setFilterStrength(next / 100.0);
    return true;
}

bool ScreenshotToolPalette::stepBrushFilterStrokeWidth(int direction) {
    if (direction == 0 || m_activeTool != Tool::BrushFilter) {
        return false;
    }

    setBrushFilterStrokeWidth(m_styleControls->styleState().brushFilterStyle.strokeWidth +
                              (direction > 0 ? 1.0 : -1.0));
    return true;
}

void ScreenshotToolPalette::setFilterStrength(double strength) {
    auto& state = m_styleControls->styleState();
    const double next = std::clamp(strength, 0.0, 1.0);
    if (next == state.rectangleFilterStyle.strength &&
        (state.filterStyleMixed & SnowCanvasFilterStylePropertyStrength) == 0)
        return;
    state.rectangleFilterStyle.strength = next;
    state.brushFilterStyle.strength = next;
    state.filterStyleMixed &= ~SnowCanvasFilterStylePropertyStrength;
    for (auto* editor : {&m_filterEditor, &m_autoFilterEditor, &m_brushFilterEditor}) {
        if (editor->intensitySlider != nullptr) {
            const QSignalBlocker blocker(editor->intensitySlider);
            editor->intensitySlider->setValue(qRound(next * 100.0));
        }
    }
    notifyFilterStyleChanged(m_activeTool == Tool::BrushFilter ? state.brushFilterStyle
                                                               : state.rectangleFilterStyle,
                             SnowCanvasFilterStylePropertyStrength);
}

void ScreenshotToolPalette::setBrushFilterStrokeWidth(double width) {
    auto& state = m_styleControls->styleState();
    const double next = std::clamp(width, 1.0, 72.0);
    if (next == state.brushFilterStyle.strokeWidth &&
        (state.filterStyleMixed & SnowCanvasFilterStylePropertyStrokeWidth) == 0)
        return;
    state.brushFilterStyle.strokeWidth = next;
    state.filterStyleMixed &= ~SnowCanvasFilterStylePropertyStrokeWidth;
    updateBrushFilterStrokeWidthControls();
    notifyFilterStyleChanged(state.brushFilterStyle, SnowCanvasFilterStylePropertyStrokeWidth);
}

bool ScreenshotToolPalette::stepBrushEraserStrokeWidth(int direction) {
    if (direction == 0 || m_activeTool != Tool::BrushEraser)
        return false;
    setBrushEraserStrokeWidth(m_styleControls->styleState().brushEraserStyle.strokeWidth +
                              (direction > 0 ? 1.0 : -1.0));
    return true;
}

void ScreenshotToolPalette::setBrushEraserStrokeWidth(double width) {
    if (!std::isfinite(width))
        return;
    auto& state = m_styleControls->styleState();
    const SnowCanvasBrushEraserStyle style{std::clamp(width, 1.0, 72.0)};
    if (style.strokeWidth == state.brushEraserStyle.strokeWidth)
        return;
    if (!submitStyleEdit(SnowCanvasBrushEraserEdit{style}))
        return;
    state.brushEraserStyle = style;
    state.creationBrushEraserStyle = style;
    m_styleControls->updateBrushEraserStrokeWidthControls(style.strokeWidth);
}

bool ScreenshotToolPalette::stepWatermarkFontSize(int direction) {
    return direction != 0 && m_activeTool == Tool::Watermark && m_styleControls != nullptr &&
           m_styleControls->stepWatermarkFontSize(direction);
}

void ScreenshotToolPalette::setStyleToolbarAboveMain(bool above) {
    if (m_styleToolbarAboveMain == above) {
        return;
    }

    m_styleToolbarAboveMain = above;
    markLayoutDirty(true);
    updateToolbarGeometry();
    emit visibleContentChanged();
}

void ScreenshotToolPalette::setStyleToolbarVisible(bool visible) {
    if (m_rectangleStylePanel == nullptr) {
        return;
    }

    // Visibility belongs to the active tool. Callers may suppress an active
    // style row, but they cannot make a style row appear for Select or another
    // tool whose secondary row has a different purpose.
    if (setSecondaryToolbarVisibility(m_actionToolbarTargetVisible,
                                      visible && activeToolUsesStyleToolbar())) {
        updateToolbarGeometry();
        update();
        emit visibleContentChanged();
    }
}

bool ScreenshotToolPalette::styleToolbarVisible() const {
    return m_styleToolbarTargetVisible;
}

bool ScreenshotToolPalette::actionToolbarVisible() const {
    return m_actionToolbarTargetVisible;
}

void ScreenshotToolPalette::setMoveOptionsToolbarVisible(bool visible) {
    visible = visible && m_options.enableMoveOptionsToolbar;
    if (m_moveOptionsToolbarVisible == visible) {
        return;
    }
    m_moveOptionsToolbarVisible = visible;
    if (m_activeTool == Tool::Move) {
        setActiveTool(Tool::Move);
    }
}

bool ScreenshotToolPalette::recordingExportSettingsVisible() const {
    return m_recordExportSettingsVisible;
}

bool ScreenshotToolPalette::setSecondaryToolbarVisibility(bool actionToolbarVisible,
                                                          bool styleToolbarVisible) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.set_secondary_visibility");
    if (m_selectActionPanel == nullptr || m_rectangleStylePanel == nullptr) {
        return false;
    }

    const bool ocrVisible = m_activeTool == Tool::Ocr || m_activeTool == Tool::TextTranslation;
    const bool targetLanguageVisible = m_activeTool == Tool::TextTranslation;
    const bool documentVisible = m_activeTool == Tool::Document;
    const bool tableVisible = m_activeTool == Tool::Table;
    const bool qrVisible = m_activeTool == Tool::Qr || m_activeTool == Tool::Latex;
    const bool conversionVisible = m_activeTool == Tool::Markdown || m_activeTool == Tool::Html;
    const bool modelVisible =
        documentVisible || tableVisible || m_activeTool == Tool::Latex || conversionVisible;
    const bool originalVisible =
        documentVisible || ocrVisible || tableVisible || qrVisible || conversionVisible;
    const bool scrollingVisible = m_activeTool == Tool::ScrollingScreenshot;
    const bool moveVisible = m_activeTool == Tool::Move && m_moveOptionsToolbarVisible;
    const bool recognitionActionVisible = documentVisible || ocrVisible || tableVisible ||
                                          qrVisible || scrollingVisible || conversionVisible ||
                                          moveVisible;
    const bool recognitionControlsMatch =
        (m_showOriginalImageButton == nullptr ||
         m_showOriginalImageButton->isHidden() == !originalVisible) &&
        (m_moveActionControls == nullptr || m_moveActionControls->isHidden() == !moveVisible) &&
        (m_textEditButton == nullptr || m_textEditButton->isHidden() == !ocrVisible) &&
        (m_textTargetLanguageSelect == nullptr ||
         m_textTargetLanguageSelect->isHidden() == !targetLanguageVisible) &&
        (m_textTranslationServiceSelect == nullptr ||
         m_textTranslationServiceSelect->isHidden() == !targetLanguageVisible) &&
        (m_jumpToTranslationPageButton == nullptr ||
         m_jumpToTranslationPageButton->isHidden() ==
             !(ocrVisible && m_jumpToTranslationPageVisible)) &&
        (m_openDocumentFileButton == nullptr ||
         m_openDocumentFileButton->isHidden() == !documentVisible) &&
        (m_tableMergeButton == nullptr || m_tableMergeButton->isHidden() == !tableVisible) &&
        (m_openSpreadsheetFileButton == nullptr ||
         m_openSpreadsheetFileButton->isHidden() == !tableVisible) &&
        (m_recognitionModelSelect == nullptr ||
         m_recognitionModelSelect->isHidden() == !modelVisible) &&
        (m_scrollingRecognitionControls == nullptr ||
         m_scrollingRecognitionControls->isHidden() == !scrollingVisible);
    if (m_actionToolbarTargetVisible == actionToolbarVisible &&
        m_styleToolbarTargetVisible == styleToolbarVisible && recognitionControlsMatch) {
        return false;
    }

    if (m_showOriginalImageButton != nullptr) {
        m_showOriginalImageButton->setVisible(originalVisible);
        setStyleToolbarSpacingVisible(m_showOriginalImageSpacing, originalVisible && !qrVisible);
    }
    m_actionToolbarTargetVisible = actionToolbarVisible;
    m_styleToolbarTargetVisible = styleToolbarVisible;
    if (m_moveActionControls != nullptr) {
        m_moveActionControls->setVisible(moveVisible);
    }
    for (QWidget* widget : std::as_const(m_selectionActionControls)) {
        if (widget != nullptr) {
            widget->setVisible(!recognitionActionVisible);
        }
    }
    if (m_textEditButton != nullptr) {
        m_textEditButton->setVisible(ocrVisible);
    }
    if (m_textTranslateButton != nullptr) {
        m_textTranslateButton->setVisible(ocrVisible);
    }
    if (m_jumpToTranslationPageButton != nullptr) {
        m_jumpToTranslationPageButton->setVisible(ocrVisible && m_jumpToTranslationPageVisible);
    }
    setStyleToolbarSpacingVisible(m_jumpToTranslationPageLeadingSpacer,
                                  ocrVisible && m_jumpToTranslationPageVisible);
    if (m_textResetButton != nullptr) {
        m_textResetButton->setVisible(ocrVisible);
    }
    if (m_textSettingsButton != nullptr) {
        m_textSettingsButton->setVisible(ocrVisible);
    }
    if (m_textFormattingSelect != nullptr) {
        m_textFormattingSelect->setVisible(ocrVisible);
    }
    if (m_textPunctuationSelect != nullptr) {
        m_textPunctuationSelect->setVisible(ocrVisible);
    }
    if (m_textRecognitionModelSelect != nullptr)
        m_textRecognitionModelSelect->setVisible(ocrVisible);
    if (m_textTargetLanguageSelect != nullptr)
        m_textTargetLanguageSelect->setVisible(targetLanguageVisible);
    setStyleToolbarSpacingVisible(m_textTargetLanguageSpacer, targetLanguageVisible);
    if (m_textTranslationServiceSelect != nullptr)
        m_textTranslationServiceSelect->setVisible(targetLanguageVisible);
    setStyleToolbarSpacingVisible(m_textTranslationServiceSpacer, targetLanguageVisible);
    if (m_tableMergeButton != nullptr) {
        m_tableMergeButton->setVisible(tableVisible);
    }
    if (m_tableSplitButton != nullptr) {
        m_tableSplitButton->setVisible(tableVisible);
    }
    if (m_tableResetButton != nullptr) {
        m_tableResetButton->setVisible(tableVisible);
    }
    if (m_openDocumentFileButton != nullptr)
        m_openDocumentFileButton->setVisible(documentVisible);
    if (m_openSpreadsheetFileButton != nullptr)
        m_openSpreadsheetFileButton->setVisible(tableVisible);
    if (m_recognitionModelSelect != nullptr) {
        m_recognitionModelSelect->setVisible(modelVisible);
    }
    setStyleToolbarSpacingVisible(m_recognitionModelSpacer, modelVisible);
    if (m_scrollingRecognitionControls != nullptr) {
        m_scrollingRecognitionControls->setVisible(scrollingVisible);
    }
    // The OCR mode shares the selection action panel so both modes keep a
    // single action row, but it must not retain selection-only separators
    // and spacers. Otherwise the OCR controls appear shifted right with the
    // selection toolbar contents still occupying the row.
    const auto setSpacersVisible = [this](const QVector<QSpacerItem*>& spacers, bool visible) {
        for (QSpacerItem* spacer : spacers) {
            setStyleToolbarSpacingVisible(spacer, visible);
        }
    };
    setSpacersVisible(m_selectionActionSpacers, !recognitionActionVisible);
    setSpacersVisible(m_textActionSpacers, ocrVisible);
    setSpacersVisible(m_tableActionSpacers, tableVisible);
    setSpacersVisible(m_documentActionSpacers, documentVisible);
    for (QFrame* separator : std::as_const(m_styleSeparatorFrames)) {
        if (separator != nullptr && separator->parentWidget() == m_selectActionPanel) {
            separator->setVisible(separator == m_openDocumentFileSeparator ? documentVisible
                                  : separator == m_openSpreadsheetFileSeparator
                                      ? tableVisible
                                      : !recognitionActionVisible);
        }
    }
    if (m_selectActionLayout != nullptr) {
        m_selectActionLayout->invalidate();
        m_selectActionPanel->updateGeometry();
        applyCumulativeStyleLayoutMetrics(m_scrollingRecognitionControls);
        applyCumulativeStyleLayoutMetrics(m_selectActionPanel);
    }
    // Visibility changes which secondary row participates in the root layout.
    // Keep the layout dirty so its measured extent and row geometry are rebuilt
    // synchronously by the next geometry query.
    markLayoutDirty(false);
    return true;
}

void ScreenshotToolPalette::updateSelectionActionAvailability(bool hasSelection,
                                                              quint32 selectedElementCount,
                                                              bool opacityAvailable) {
    if (m_selectionActionAvailabilityInitialized && m_hasSelectedElements == hasSelection &&
        m_selectedElementCount == selectedElementCount &&
        m_selectionOpacityAvailable == opacityAvailable) {
        return;
    }
    m_selectionActionAvailabilityInitialized = true;
    m_hasSelectedElements = hasSelection;
    m_selectedElementCount = selectedElementCount;
    m_selectionOpacityAvailable = opacityAvailable;
    for (QWidget* control : std::as_const(m_selectionActionControls)) {
        if (control != nullptr) {
            control->setEnabled(control == m_drawTemplateSelect || hasSelection);
        }
    }
    if (m_drawTemplateAddButton != nullptr) {
        m_drawTemplateAddButton->setEnabled(hasSelection);
    }
    const bool canAlign = hasSelection && selectedElementCount >= 2;
    for (QWidget* control : std::as_const(m_selectionAlignControls)) {
        if (control != nullptr) {
            control->setEnabled(canAlign);
        }
    }
    const bool canDistribute = hasSelection && selectedElementCount >= 3;
    for (QWidget* control : std::as_const(m_selectionDistributeControls)) {
        if (control != nullptr) {
            control->setEnabled(canDistribute);
        }
    }
    if (m_selectionOpacitySlider != nullptr) {
        m_selectionOpacitySlider->setEnabled(m_selectionOpacityAvailable);
    }
    updateSelectionOpacityIcon();
}

void ScreenshotToolPalette::updateSelectionOpacityIcon() {
    if (m_selectionOpacityIcon == nullptr) {
        return;
    }

    const int controlSize = scaledMetric(32);
    const int iconSize = scaledMetric(STYLE_ICON_SIZE);
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const QColor iconColor =
        m_selectionOpacitySlider != nullptr && !m_selectionOpacitySlider->isEnabled()
            ? scheme.map.colorTextQuaternary
            : scheme.map.colorText;
    m_selectionOpacityIcon->setFixedSize(controlSize, controlSize);
    m_selectionOpacityIcon->setPixmap(snow_shot::presentation::icons::renderTintedIconPixmap(
        custom_outlined_icons::Opacity(), QSize(iconSize, iconSize), devicePixelRatioF(),
        iconColor));
}

void ScreenshotToolPalette::updateFilterIntensityIcon(FilterEditor& editor) {
    if (editor.intensityIcon == nullptr) {
        return;
    }
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const QColor iconColor =
        editor.intensitySlider != nullptr && !editor.intensitySlider->isEnabled()
            ? scheme.map.colorTextQuaternary
            : scheme.map.colorText;
    const int iconSize = scaledMetric(COMPACT_SLIDER_ICON_SIZE);
    editor.intensityIcon->setPixmap(snow_shot::presentation::icons::renderTintedIconPixmap(
        custom_outlined_icons::Blur(), QSize(iconSize, iconSize), devicePixelRatioF(), iconColor));
}

void ScreenshotToolPalette::refreshRecordingMouseEffectIcons() {
    if (!m_recordMouseTrailIcon || !m_recordMouseClickIcon) {
        return;
    }
    const auto metrics = styleButtonMetrics(m_physicalScale);
    const int controlSize = scaledMetric(metrics.buttonSize);
    const int iconSize = scaledMetric(metrics.iconSize);
    const QColor color = snow_shot::presentation::styles::generateThemeColorScheme().map.colorText;
    const auto updateLabel = [&](QLabel* label, const adqt::icons::IconRef& icon) {
        label->setFixedSize(controlSize, controlSize);
        label->setPixmap(snow_shot::presentation::icons::renderTintedIconPixmap(
            icon, QSize(iconSize, iconSize), label->devicePixelRatioF(), color));
    };
    updateLabel(m_recordMouseTrailIcon, custom_outlined_icons::LaserPointer());
    updateLabel(m_recordMouseClickIcon, custom_outlined_icons::RecordingClick());
}

void ScreenshotToolPalette::refreshThemeDependentIcons() {
    updateSelectionOpacityIcon();
    updateFilterIntensityIcon(m_filterEditor);
    updateFilterIntensityIcon(m_brushFilterEditor);
    m_styleControls->refreshThemeIcons(styleButtonMetrics(m_physicalScale));

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    if (m_copyButton != nullptr && !m_options.copyButtonWithNeutralIcon) {
        m_copyButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            outlined_icons::Copy(), scheme.map.colorPrimary));
    }
    if (m_confirmButton != nullptr) {
        m_confirmButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            outlined_icons::Check(), scheme.map.colorPrimary));
    }
    refreshActionToolGroups();
    if (m_recordStartButton != nullptr) {
        m_recordStartButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            custom_outlined_icons::RecordingStart(), scheme.map.colorPrimary));
    }
    if (m_recordResumeButton != nullptr) {
        m_recordResumeButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            custom_outlined_icons::RecordingResume(), scheme.map.colorPrimary));
    }
    refreshRecordingMouseEffectIcons();

    updateRecordingControls();
    updateRecordingExportSettingsControls();
    refreshRecordingMouseOptions();
    refreshRecordingKeyboardOptions();
    refreshRecordingFollowMouseOptions();
    updateRecordingControlMetrics();
    refreshRecordingPostProcessingOptions();
}

void ScreenshotToolPalette::updateBrushFilterStrokeWidthControls() {
    const bool mixed = (m_styleControls->styleState().filterStyleMixed &
                        SnowCanvasFilterStylePropertyStrokeWidth) != 0;
    m_styleControls->updateBrushFilterStrokeWidthControls(
        m_styleControls->styleState().brushFilterStyle.strokeWidth, mixed);
}

bool ScreenshotToolPalette::toolUsesStyleToolbar(Tool tool) const {
    return toolUsesStandardStyleToolbar(tool);
}

std::optional<ScreenshotToolPalette::Tool>
ScreenshotToolPalette::styleFamilyForTool(Tool tool) const {
    return toolUsesStyleToolbar(tool) ? std::optional<Tool>(tool) : std::nullopt;
}

bool ScreenshotToolPalette::prepareStyleControlsForActivation(Tool destinationTool) {
    if (!m_activeStyleTool.has_value() || *m_activeStyleTool == destinationTool ||
        !toolUsesStyleToolbar(*m_activeStyleTool) || !toolUsesStyleToolbar(destinationTool)) {
        return false;
    }

    const Tool sourceTool = *m_activeStyleTool;
    QWidget* sourceControls = styleControlsForTool(sourceTool);
    QWidget* destinationControls = styleControlsForTool(destinationTool);
    m_styleControls->prepareStyleReconcile(static_cast<int>(sourceTool),
                                           static_cast<int>(destinationTool), sourceControls);

    const bool highlightPair =
        (sourceTool == Tool::RectangleHighlight || sourceTool == Tool::BrushHighlight) &&
        (destinationTool == Tool::RectangleHighlight || destinationTool == Tool::BrushHighlight);
    if (highlightPair && sourceControls != nullptr) {
        m_styleControls->stageExternalStyleEditorWidget(
            sourceControls->findChild<QWidget*>(QStringLiteral("screenshotHighlightModeSelector")));
    }

    const auto eraserVariant = [](Tool tool) {
        return tool == Tool::Eraser || tool == Tool::RectangleEraser || tool == Tool::BrushEraser;
    };
    if (eraserVariant(sourceTool) && eraserVariant(destinationTool) && sourceControls != nullptr) {
        m_styleControls->stageExternalStyleEditorWidget(
            sourceControls->findChild<QWidget*>(QStringLiteral("screenshotEraserModeSelector")));
    }

    const bool filterPair =
        (sourceTool == Tool::AutoFilter || sourceTool == Tool::RectangleFilter ||
         sourceTool == Tool::BrushFilter) &&
        (destinationTool == Tool::AutoFilter || destinationTool == Tool::RectangleFilter ||
         destinationTool == Tool::BrushFilter);
    if (filterPair && sourceControls != nullptr) {
        m_styleControls->stageExternalStyleEditorWidget(
            sourceControls->findChild<QWidget*>(QStringLiteral("screenshotFilterModeSelector")));
        FilterEditor& sourceEditor = sourceTool == Tool::BrushFilter  ? m_brushFilterEditor
                                     : sourceTool == Tool::AutoFilter ? m_autoFilterEditor
                                                                      : m_filterEditor;
        m_styleControls->stageExternalStyleEditorWidget(sourceEditor.typeSelect);
        m_styleControls->stageExternalStyleEditorWidget(
            sourceEditor.intensitySlider != nullptr ? sourceEditor.intensitySlider->parentWidget()
                                                    : nullptr);
    }

    m_styleReconcilePending = true;
    m_styleReconcileSource = sourceTool;
    m_styleControls->stageDestinationStyleEditors(static_cast<int>(destinationTool),
                                                  destinationControls);
    const bool contentsEvicted = evictStyleToolbarContentsExcept(nullptr, destinationTool, false);
    return contentsEvicted;
}

bool ScreenshotToolPalette::finishStyleControlsActivation(Tool destinationTool) {
    if (!m_styleReconcilePending) {
        return false;
    }
    const bool contentsEvicted =
        evictStyleToolbarContentsExcept(m_activeStyleControlsWidget, destinationTool);
    m_styleReconcilePending = false;
    m_styleReconcileSource.reset();
    return contentsEvicted;
}

void ScreenshotToolPalette::setActiveTool(Tool tool) {
    m_angleWheelSteps.reset();
    if (m_recordTrimPanel || (m_options.recordingDrawingMode &&
                              snow_shot::presentation::recordingMedia(m_recordingOutputFormat) ==
                                  snow_shot::presentation::RecordingMedia::AudioOnly))
        return;
    if (!snow_shot::app::editionActionToolAvailable(actionToolItemId(tool)))
        return;
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.set_active_tool");
    if (m_releasingSecondaryResources) {
        return;
    }
    const bool closeExportSettings =
        m_options.recordingDrawingMode && m_recordExportSettingsVisible;
    const bool activeToolNoop = m_activeTool.has_value() && *m_activeTool == tool &&
                                (!toolUsesStyleToolbar(tool) ||
                                 (m_activeStyleTool.has_value() && *m_activeStyleTool == tool));
    std::optional<snow_shot::presentation::toolbar_perf::Scope> styleReconcileScope;
    bool secondaryContentsEvicted = false;
    if (!activeToolNoop) {
        if (tool != Tool::Watermark) {
            const QPointer<ScreenshotToolPalette> lifetime(this);
            m_styleControls->closeWatermarkTextEditor();
            if (!lifetime) {
                return;
            }
        }
        if (m_recognitionModelSelect != nullptr) {
            m_recognitionModelSelect->setPopupVisible(false);
        }
        const std::optional<ActionFamily> previousActionFamily =
            m_activeTool.has_value() ? actionFamilyForTool(*m_activeTool) : std::nullopt;
        const std::optional<ActionFamily> nextActionFamily = actionFamilyForTool(tool);
        const std::optional<Tool> previousStyleFamily =
            m_activeStyleTool.has_value()
                ? styleFamilyForTool(*m_activeStyleTool)
                : (m_activeTool.has_value() ? styleFamilyForTool(*m_activeTool) : std::nullopt);
        const std::optional<Tool> nextStyleFamily = styleFamilyForTool(tool);
        const bool sameActionFamily =
            previousActionFamily.has_value() && nextActionFamily.has_value() &&
            previousActionFamily == nextActionFamily && !previousStyleFamily.has_value() &&
            !nextStyleFamily.has_value();
        const bool sameStyleFamily =
            previousStyleFamily.has_value() && nextStyleFamily.has_value() &&
            previousStyleFamily == nextStyleFamily && !previousActionFamily.has_value() &&
            !nextActionFamily.has_value();
        const bool targetActionFamilyReady =
            nextActionFamily.has_value() &&
            m_actionFamilyStates.value(static_cast<int>(*nextActionFamily),
                                       MaterializationState::Uninitialized) ==
                MaterializationState::Ready;
        const bool targetStyleFamilyReady =
            nextStyleFamily.has_value() &&
            m_styleFamilyStates.value(static_cast<int>(*nextStyleFamily),
                                      MaterializationState::Uninitialized) ==
                MaterializationState::Ready;
        const bool preserveExplicitlyMaterializedInitialTarget =
            !m_activeTool.has_value() && (targetActionFamilyReady || targetStyleFamilyReady);
        const bool reconcileStyleFamilies =
            previousStyleFamily.has_value() && nextStyleFamily.has_value() && !sameStyleFamily &&
            !previousActionFamily.has_value() && !nextActionFamily.has_value();
        if (reconcileStyleFamilies) {
            styleReconcileScope.emplace("style.reconcile");
            secondaryContentsEvicted =
                prepareStyleControlsForActivation(tool) || secondaryContentsEvicted;
        } else if (!sameActionFamily && !sameStyleFamily &&
                   !preserveExplicitlyMaterializedInitialTarget) {
            secondaryContentsEvicted = evictSecondaryToolbarContents();
        }
    }
    if (const std::optional<ActionFamily> family = actionFamilyForTool(tool);
        family.has_value() && toolUsesActionToolbar(tool, m_moveOptionsToolbarVisible)) {
        static_cast<void>(ensureActionFamily(*family));
    }
    if (toolUsesStyleToolbar(tool)) {
        static_cast<void>(ensureStyleFamily(tool));
        m_styleControls->restoreStyleEditors(static_cast<int>(tool), styleControlsForTool(tool));
    }
    selectDynamicEntryTool(tool);
    synchronizeFilterModeGroups(tool);
    if (activeToolNoop) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("palette.active_tool_noop");
        const bool styleControlsChanged = setStyleControlsActive(tool);
        if (closeExportSettings) {
            setRecordingExportSettingsVisible(false);
            return;
        }
        const bool visibilityChanged = applyActiveToolSecondaryToolbarVisibility();
        if (styleControlsChanged || visibilityChanged) {
            updateToolbarGeometry();
            update();
            emit visibleContentChanged();
        }
        return;
    }

    adqt::widgets::AdButton* activeButton = nullptr;
    switch (tool) {
    case Tool::Move:
        activeButton = m_moveButton;
        break;
    case Tool::Select:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Shape:
    case Tool::SpeechBubble:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Arrow:
    case Tool::Distance:
    case Tool::Angle:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Bracket:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Line:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Brush:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::RectangleHighlight:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::BrushHighlight:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Magnifier:
    case Tool::Spotlight:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Eraser:
    case Tool::RectangleEraser:
    case Tool::BrushEraser:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::AutoFilter:
    case Tool::RectangleFilter:
    case Tool::BrushFilter:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Watermark:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Text:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::SequenceNumber:
        activeButton = drawingToolEntryButton(tool);
        break;
    case Tool::Ocr:
        activeButton = actionToolEntryButton(QStringLiteral("text-recognition"));
        break;
    case Tool::TextTranslation:
        activeButton = actionToolEntryButton(QStringLiteral("text-translation"));
        break;
    case Tool::Document:
    case Tool::Latex:
    case Tool::Markdown:
    case Tool::Html:
        activeButton = actionToolEntryButton(actionToolItemId(tool));
        break;
    case Tool::Table:
        activeButton = actionToolEntryButton(QStringLiteral("table-recognition"));
        break;
    case Tool::Qr:
        activeButton = actionToolEntryButton(QStringLiteral("barcode-recognition"));
        break;
    case Tool::ScrollingScreenshot:
        activeButton = actionToolEntryButton(QStringLiteral("scrolling-screenshot"));
        break;
    default:
        clearActiveTool();
        return;
    }

    m_activeTool = tool;
    refreshRecognitionModelSelect();
    setActiveToolButton(activeButton);
    updateTextRecognitionBusy();
    updateHistoryActionAvailability();
    const bool styleControlsChanged = setStyleControlsActive(tool);
    secondaryContentsEvicted = finishStyleControlsActivation(tool) || secondaryContentsEvicted;
    if (closeExportSettings) {
        // Commit the destination row together with closing Export settings. A
        // separate collapsed-row commit would re-anchor the native window twice.
        setRecordingExportSettingsVisible(false);
        return;
    }
    const bool visibilityChanged = applyActiveToolSecondaryToolbarVisibility();
    if (visibilityChanged || secondaryContentsEvicted) {
        updateToolbarGeometry();
        update();
        emit visibleContentChanged();
    } else if (styleControlsChanged && activeToolUsesStyleToolbar()) {
        updateStyleToolbarGeometryOnly();
        update();
        emit visibleContentChanged();
    }
}

bool ScreenshotToolPalette::activateTableQrTool(Tool tool, bool toggleVisibleButton) {
    if ((tool == Tool::Table && m_tableEnabled) || (tool == Tool::Qr && m_qrEnabled)) {
        return activateToolFromToolbar(tool, toggleVisibleButton);
    }
    return false;
}

void ScreenshotToolPalette::setTableQrEntryTool(Tool tool) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (tool != Tool::Table && tool != Tool::Qr) {
        return;
    }
    if (m_options.actionToolsLayoutKind ==
        snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools) {
        selectActionToolGroupEntry(actionToolItemId(tool));
        return;
    }
    static_cast<void>(
        toolbar_settings::ScreenshotToolbarSettings().setTableQrTool(tableQrToolSetting(tool)));
    m_tableQrEntryTool = tool;
    refreshTableQrTrigger();
    selectActionToolGroupEntry(tool == Tool::Qr ? QStringLiteral("barcode-recognition")
                                                : QStringLiteral("table-recognition"));
#else
    Q_UNUSED(tool);
#endif
}

void ScreenshotToolPalette::refreshTableQrTrigger() {
    if (m_tableButton == nullptr) {
        return;
    }
    QString entryItemId = actionToolItemId(m_tableQrEntryTool);
    for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
        if (group.trigger == m_tableButton) {
            const QString activeItemId = m_activeTool ? actionToolItemId(*m_activeTool) : QString();
            entryItemId = toolbarGroupEntryItemId(group, activeItemId);
            break;
        }
    }
    const bool table = entryItemId == QStringLiteral("table-recognition");
    configureScreenshotToolPaletteTooltip(m_tableButton,
                                          table ? "Table recognition" : "Barcode recognition");
    applyScreenshotShortcutTooltip(
        m_tableButton,
        table ? QStringLiteral("Table recognition") : QStringLiteral("Barcode recognition"),
        table ? QStringLiteral("table_recognition") : QStringLiteral("qr_code_recognition"));
    setScreenshotToolPaletteToolButtonIcon(m_tableButton,
                                           table ? custom_outlined_icons::TableRecognition()
                                                 : outlined_icons::Qrcode());
    updateTableQrEnabled();
}

void ScreenshotToolPalette::selectDynamicEntryTool(Tool tool) {
    if (!drawingToolItemId(tool).isEmpty()) {
        selectDrawingToolGroupEntry(tool);
    } else if (tool == Tool::Table || tool == Tool::Qr) {
        setTableQrEntryTool(tool);
    } else if (tool == Tool::Latex || tool == Tool::Markdown || tool == Tool::Html) {
        selectActionToolGroupEntry(actionToolItemId(tool));
    } else if (tool == Tool::Ocr) {
        selectActionToolGroupEntry(QStringLiteral("text-recognition"));
    } else if (tool == Tool::TextTranslation) {
        selectActionToolGroupEntry(QStringLiteral("text-translation"));
    } else if (tool == Tool::ScrollingScreenshot) {
        selectActionToolGroupEntry(QStringLiteral("scrolling-screenshot"));
    }
}

void ScreenshotToolPalette::updateTableQrBusy() {
    if (m_tableOptionButton != nullptr) {
        m_tableOptionButton->setBusy(m_tableBusy);
    }
    if (m_qrButton != nullptr) {
        m_qrButton->setBusy(m_qrBusy);
    }
    if (m_tableButton != nullptr) {
        const bool currentBusy = m_tableQrEntryTool == Tool::Qr ? m_qrBusy : m_tableBusy;
        m_tableButton->setBusy(m_tableQrPopover != nullptr ? m_tableBusy || m_qrBusy : currentBusy);
    }
    refreshActionToolGroups();
}

void ScreenshotToolPalette::updateTableQrEnabled() {
    if (m_tableOptionButton != nullptr) {
        m_tableOptionButton->setEnabled(m_tableEnabled);
    }
    if (m_qrButton != nullptr) {
        m_qrButton->setEnabled(m_qrEnabled);
    }
    if (m_tableButton != nullptr) {
        const bool currentEnabled = m_tableQrEntryTool == Tool::Qr ? m_qrEnabled : m_tableEnabled;
        m_tableButton->setEnabled(m_tableQrPopover != nullptr ? m_tableEnabled || m_qrEnabled
                                                              : currentEnabled);
    }
    refreshActionToolGroups();
}

void ScreenshotToolPalette::setSelectionOpacity(qreal opacity, bool mixed) {
    opacity = std::clamp<qreal>(opacity, 0.0, 1.0);
    if (m_selectionOpacityInitialized && snowCanvasExactDoubleEqual(m_selectionOpacity, opacity) &&
        m_selectionOpacityMixed == mixed) {
        return;
    }
    m_selectionOpacityInitialized = true;
    m_selectionOpacity = opacity;
    m_selectionOpacityMixed = mixed;
    if (m_selectionOpacitySlider != nullptr) {
        const QSignalBlocker blocker(m_selectionOpacitySlider);
        m_selectionOpacitySlider->setValue(qRound(m_selectionOpacity * 100.0));
        m_selectionOpacitySlider->setProperty("mixed", mixed);
        m_selectionOpacitySlider->setAccessibleDescription(
            mixed ? tr("Mixed") : QStringLiteral("%1%").arg(m_selectionOpacitySlider->value()));
    }
}

void ScreenshotToolPalette::clearActiveTool() {
    if (clearActiveToolState()) {
        updateToolbarGeometry();
        update();
        emit visibleContentChanged();
    }
}

bool ScreenshotToolPalette::clearActiveToolState() {
    const bool secondaryContentsEvicted = evictSecondaryToolbarContents();
    if (!m_activeTool.has_value() && m_activeToolButton == nullptr && !secondaryContentsEvicted) {
        return false;
    }
    m_activeTool.reset();
    setActiveToolButton(nullptr);
    updateHistoryActionAvailability();
    m_activeStyleTool.reset();
    return secondaryContentsEvicted || applyActiveToolSecondaryToolbarVisibility();
}

std::optional<ScreenshotToolPalette::Tool> ScreenshotToolPalette::activeTool() const {
    return m_activeTool;
}

void ScreenshotToolPalette::setScrollingScreenshotMode(bool enabled) {
    if (!enabled) {
        finishScrollingSelectionMove();
        setScrollingFileOnly(false);
    }
    if (m_scrollingScreenshotMode == enabled) {
        return;
    }
    m_scrollingScreenshotMode = enabled;
    updateScrollingRecognitionButtons();
    if (m_scrollingAutoScroll) {
        m_scrollingAutoScroll = false;
        updateScrollingRecognitionButtons();
        emit scrollingAutoScrollChanged(false);
    }
    if (enabled) {
        setScrollingRecognitionMode(ScreenshotScrollingRecognitionMode::Vertical);
    }
    if (enabled) {
        setStyleToolbarVisible(false);
        setActiveTool(Tool::ScrollingScreenshot);
    } else if (m_activeTool == Tool::ScrollingScreenshot) {
        setActiveTool(Tool::Move);
    } else {
        setStyleToolbarVisible(activeToolUsesStyleToolbar());
    }
}

void ScreenshotToolPalette::setScrollingFileOnly(bool fileOnly) {
    if (m_scrollingFileOnly == fileOnly)
        return;
    m_scrollingFileOnly = fileOnly;
    for (const auto& command : snow_shot::presentation::screenshotCaptureCommands) {
        if (!command.requiresInteractiveImage)
            continue;
        if (auto* button = actionToolSourceButton(QString(command.item));
            button && button != m_cloudUploadButton)
            button->setEnabled(!fileOnly);
    }
    setCloudUploadBusy(m_cloudUploadBusy);
    updateScrollingRecognitionButtons();
    const bool saveInLayout =
        std::ranges::any_of(m_actionToolsLayout.positions, [](const auto& items) {
            return items.contains(QStringLiteral("save-as-file"));
        });
    if (m_saveButton && !saveInLayout)
        applyMainToolbarLayout(true);
    else
        refreshActionToolGroups();
}

void ScreenshotToolPalette::setRecordingState(RecordingState state) {
    setRecordingSession(RecordingSessionStatus::fromState(state));
}

void ScreenshotToolPalette::setRecordingSession(RecordingSessionStatus status) {
    if (m_recordingSession == status) {
        return;
    }
    m_recordingSession = status;
    updateRecordingControls();
    emit recordingSessionChanged();
}

ScreenshotToolPalette::RecordingSessionStatus ScreenshotToolPalette::recordingSession() const {
    return m_recordingSession;
}

ScreenshotToolPalette::RecordingBusyOperation
ScreenshotToolPalette::recordingBusyOperation() const {
    return m_recordingSession.busyOperation();
}

bool ScreenshotToolPalette::recordingBusy() const {
    return m_recordingSession.busy();
}

void ScreenshotToolPalette::setRecordingTrimPanel(QWidget* panel, bool busy) {
    const bool changed = m_recordTrimPanel != panel;
    if (changed && m_recordTrimPanel) {
        m_rootLayout->removeWidget(m_recordTrimPanel);
        m_recordTrimPanel->hide();
    }
    m_recordTrimPanel = panel;
    m_recordTrimBusy = busy;
    if (changed && !panel) {
        for (auto* button : m_mainPanel->findChildren<adqt::widgets::AdButton*>())
            button->setEnabled(true);
        updateHistoryActionAvailability();
        setRecordingExportSettingsVisible(true);
    }
    if (panel) {
        if (changed) {
            clearActiveTool();
            setRecordingExportSettingsVisible(false);
            panel->setParent(this);
        }
        panel->show();
    }
    updateRecordingControls();
    if (changed && !panel && recordingDrawingBlocked())
        updateRecordingDrawingControls();
    if (changed) {
        markLayoutDirty(true);
        updateToolbarGeometry();
        emit visibleContentChanged();
    }
}

void ScreenshotToolPalette::setRecordingDuration(qint64 durationMilliseconds) {
    m_recordingDurationMilliseconds = qMax<qint64>(0, durationMilliseconds);
    if (m_recordDurationLabel == nullptr) {
        return;
    }
    const qint64 totalSeconds = m_recordingDurationMilliseconds / 1000;
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds / 60) % 60;
    const qint64 seconds = totalSeconds % 60;
    const QString timestamp = QStringLiteral("%1:%2:%3")
                                  .arg(hours, 2, 10, QLatin1Char('0'))
                                  .arg(minutes, 2, 10, QLatin1Char('0'))
                                  .arg(seconds, 2, 10, QLatin1Char('0'));
    if (m_recordDurationLabel->text() != timestamp) {
        const bool lengthChanged = m_recordDurationLabel->text().size() != timestamp.size();
        m_recordDurationLabel->setText(timestamp);
        if (lengthChanged) {
            updateRecordingControlMetrics();
            updateToolbarGeometry();
            emit visibleContentChanged();
        }
    }
}

void ScreenshotToolPalette::setRecordingMicrophoneEnabled(bool enabled) {
    if (m_recordingMicrophoneEnabled == enabled) {
        return;
    }
    m_recordingMicrophoneEnabled = enabled;
    updateRecordingControls();
}

void ScreenshotToolPalette::setRecordingSystemAudioEnabled(bool enabled) {
    if (m_recordingSystemAudioEnabled == enabled) {
        return;
    }
    m_recordingSystemAudioEnabled = enabled;
    updateRecordingControls();
}

void ScreenshotToolPalette::setRecordingOutputFormat(const QString& format) {
    const QString normalized = format.trimmed().toLower();
    using namespace snow_shot::presentation;
    const bool known = normalized == chooseRecordingFormatAtExport ||
                       std::any_of(recordingExportFormats.begin(), recordingExportFormats.end(),
                                   [&](const auto& option) { return normalized == option.id; });
    const QString value = known ? normalized : QStringLiteral("mp4");
    if (m_recordingOutputFormat == value) {
        return;
    }
    m_recordingOutputFormat = value;
    if (recordingDrawingBlocked())
        setRecordingExportSettingsVisible(true);
    updateRecordingDrawingControls();
    if (m_recordOutputFormatSelect != nullptr) {
        const QSignalBlocker blocker(m_recordOutputFormatSelect);
        m_recordOutputFormatSelect->setCurrentValue(value);
    }
    updateRecordingControls();
    updateRecordingFormatMetrics();
}

QString ScreenshotToolPalette::recordingOutputFormat() const {
    return m_recordingOutputFormat;
}

void ScreenshotToolPalette::setRecordingMouseTrailDurationMs(int value) {
    value = std::clamp(value, 100, 2000);
    m_recordingMouseTrailDurationMs = value;
    if (m_recordTrailDurationInput != nullptr) {
        const QSignalBlocker blocker(m_recordTrailDurationInput);
        m_recordTrailDurationInput->setValue(value);
    }
}

int ScreenshotToolPalette::recordingMouseTrailDurationMs() const {
    return m_recordingMouseTrailDurationMs;
}

void ScreenshotToolPalette::setRecordingStartDelaySeconds(int seconds) {
    seconds = std::clamp(seconds, 0, 10);
    m_recordingStartDelaySeconds = seconds;
    if (m_recordDelayButton != nullptr) {
        m_recordDelayButton->setValue(seconds);
    }
}

int ScreenshotToolPalette::recordingStartDelaySeconds() const {
    return m_recordingStartDelaySeconds;
}

bool ScreenshotToolPalette::stepRecordingStartDelay(int direction) {
    const int next = std::clamp(m_recordingStartDelaySeconds + (direction > 0 ? 1 : -1), 0, 10);
    if (next == m_recordingStartDelaySeconds) {
        return false;
    }
    setRecordingStartDelaySeconds(next);
    emit recordingStartDelaySecondsChanged(next);
    return true;
}

void ScreenshotToolPalette::setRecordingSettingsOwnerWindow(QWidget* owner) {
    if (m_recordSettingsOwnerWindow != owner && m_recordSettingsModal)
        m_recordSettingsModal->close();
    m_recordSettingsOwnerWindow = owner;
}

void ScreenshotToolPalette::setRecordingFollowMouseEnabled(bool enabled) {
    if (m_recordingFollowMouseEnabled == enabled)
        return;
    m_recordingFollowMouseEnabled = enabled;
    if (enabled && m_options.recordingDrawingMode)
        setRecordingExportSettingsVisible(true);
    updateRecordingExportSettingsControls();
    updateRecordingDrawingControls();
}

bool ScreenshotToolPalette::recordingDrawingBlocked() const {
    return m_options.recordingDrawingMode &&
           (m_recordingFollowMouseEnabled ||
            snow_shot::presentation::recordingMedia(m_recordingOutputFormat) ==
                snow_shot::presentation::RecordingMedia::AudioOnly);
}

void ScreenshotToolPalette::updateRecordingDrawingControls() {
    const bool blocked = recordingDrawingBlocked();
    for (int index = 0; index < m_drawingToolGroups.size(); ++index) {
        auto& group = m_drawingToolGroups[index];
        if (blocked && group.popover)
            group.popover->hide();
        refreshDrawingToolGroup(index);
    }
    // The underlying buttons also own shortcut availability for stacked groups.
    for (auto* button :
         {m_selectButton, m_shapeButton, m_speechBubbleButton, m_arrowButton, m_lineButton,
          m_brushButton, m_highlighterButton, m_distanceButton, m_angleButton, m_bracketButton,
          m_magnifierButton, m_spotlightButton, m_textButton, m_sequenceNumberButton,
          m_filterButton, m_eraserButton, m_watermarkButton}) {
        if (button)
            button->setEnabled(!blocked);
    }
    updateHistoryActionAvailability();
}

bool ScreenshotToolPalette::recordingFollowMouseEnabled() const {
    return m_recordingFollowMouseEnabled;
}

void ScreenshotToolPalette::setRecordingFollowMouseOptions(bool smoothMovement, bool reduceJitter,
                                                           bool optimizeFullScreen) {
    if (m_recordingFollowMouseSmoothMovement == smoothMovement &&
        m_recordingFollowMouseReduceJitter == reduceJitter &&
        m_recordingFollowMouseOptimizeFullScreen == optimizeFullScreen) {
        return;
    }
    m_recordingFollowMouseSmoothMovement = smoothMovement;
    m_recordingFollowMouseReduceJitter = reduceJitter;
    m_recordingFollowMouseOptimizeFullScreen = optimizeFullScreen;
    refreshRecordingFollowMouseOptions();
}

adqt::widgets::AdPopover* ScreenshotToolPalette::recordingFollowMousePopover() const {
    return m_recordFollowMousePopover;
}

void ScreenshotToolPalette::setRecordingWebcamEnabled(bool enabled) {
    m_recordingWebcamEnabled = enabled;
    updateRecordingExportSettingsControls();
}
bool ScreenshotToolPalette::recordingWebcamEnabled() const {
    return m_recordingWebcamEnabled;
}
void ScreenshotToolPalette::setRecordingWebcamSize(int size) {
    m_recordingWebcamSize = std::clamp(size, 50, 500);
    if (m_recordWebcamSizeInput) {
        const QSignalBlocker blocker(m_recordWebcamSizeInput);
        m_recordWebcamSizeInput->setValue(m_recordingWebcamSize);
    }
}
int ScreenshotToolPalette::recordingWebcamSize() const {
    return m_recordingWebcamSize;
}
void ScreenshotToolPalette::setRecordingWebcamShape(const QString& shape) {
    m_recordingWebcamShape = shape == QStringLiteral("circle") ? shape : QStringLiteral("square");
    if (m_recordWebcamSquareRadio && m_recordWebcamCircleRadio) {
        const QSignalBlocker squareBlocker(m_recordWebcamSquareRadio);
        const QSignalBlocker circleBlocker(m_recordWebcamCircleRadio);
        auto* selected = m_recordingWebcamShape == QStringLiteral("circle")
                             ? m_recordWebcamCircleRadio.data()
                             : m_recordWebcamSquareRadio.data();
        selected->setChecked(true);
    }
}
QString ScreenshotToolPalette::recordingWebcamShape() const {
    return m_recordingWebcamShape;
}

void ScreenshotToolPalette::setRecordingKeyboardSize(int value) {
    m_recordingKeyboardSize = std::clamp(value, 32, 128);
    if (m_recordKeyboardSizeInput != nullptr) {
        const QSignalBlocker blocker(m_recordKeyboardSizeInput);
        m_recordKeyboardSizeInput->setValue(m_recordingKeyboardSize);
    }
}

int ScreenshotToolPalette::recordingKeyboardSize() const {
    return m_recordingKeyboardSize;
}

void ScreenshotToolPalette::setRecordingKeyboardBackgroundColor(const QColor& value) {
    if (!value.isValid()) {
        return;
    }
    m_recordingKeyboardBackgroundColor = value;
    if (m_recordKeyboardBackgroundPicker != nullptr) {
        const QSignalBlocker blocker(m_recordKeyboardBackgroundPicker);
        m_recordKeyboardBackgroundPicker->setValue(adqt::widgets::AdColorValue::solid(value));
    }
}

QColor ScreenshotToolPalette::recordingKeyboardBackgroundColor() const {
    return m_recordingKeyboardBackgroundColor;
}

void ScreenshotToolPalette::setRecordingKeyboardForegroundColor(const QColor& value) {
    if (!value.isValid()) {
        return;
    }
    m_recordingKeyboardForegroundColor = value;
    if (m_recordKeyboardForegroundPicker != nullptr) {
        const QSignalBlocker blocker(m_recordKeyboardForegroundPicker);
        m_recordKeyboardForegroundPicker->setValue(adqt::widgets::AdColorValue::solid(value));
    }
}

QColor ScreenshotToolPalette::recordingKeyboardForegroundColor() const {
    return m_recordingKeyboardForegroundColor;
}

void ScreenshotToolPalette::setRecordingRecordNumberKeys(bool value) {
    m_recordingRecordNumberKeys = value;
    refreshRecordingKeyboardOptions();
}

bool ScreenshotToolPalette::recordingRecordNumberKeys() const {
    return m_recordingRecordNumberKeys;
}

void ScreenshotToolPalette::setRecordingRecordLettersAndSymbols(bool value) {
    m_recordingRecordLettersAndSymbols = value;
    refreshRecordingKeyboardOptions();
}

bool ScreenshotToolPalette::recordingRecordLettersAndSymbols() const {
    return m_recordingRecordLettersAndSymbols;
}

void ScreenshotToolPalette::setRecordingRecordControlKeys(bool value) {
    m_recordingRecordControlKeys = value;
    refreshRecordingKeyboardOptions();
}

bool ScreenshotToolPalette::recordingRecordControlKeys() const {
    return m_recordingRecordControlKeys;
}

void ScreenshotToolPalette::setRecordingPreserveKeyboardShortcuts(bool value) {
    m_recordingPreserveKeyboardShortcuts = value;
    refreshRecordingKeyboardOptions();
}

bool ScreenshotToolPalette::recordingPreserveKeyboardShortcuts() const {
    return m_recordingPreserveKeyboardShortcuts;
}

adqt::widgets::AdPopover* ScreenshotToolPalette::recordingKeyboardPopover() const {
    return m_recordKeyboardPopover;
}

void ScreenshotToolPalette::setRecordingMouseTrailColor(const QColor& color) {
    const QColor value = color.isValid() ? color : QColor(0, 0, 0, 0);
    if (m_recordingMouseTrailColor == value) {
        return;
    }
    m_recordingMouseTrailColor = value;
    if (m_recordMouseTrailColorPicker != nullptr) {
        const QSignalBlocker blocker(m_recordMouseTrailColorPicker);
        m_recordMouseTrailColorPicker->setValue(adqt::widgets::AdColorValue::solid(value));
    }
    updateRecordingExportSettingsControls();
}

QColor ScreenshotToolPalette::recordingMouseTrailColor() const {
    return m_recordingMouseTrailColor;
}

void ScreenshotToolPalette::setRecordingMouseClickColor(const QColor& color) {
    const QColor value = color.isValid() ? color : QColor(0, 0, 0, 0);
    if (m_recordingMouseClickColor == value) {
        return;
    }
    m_recordingMouseClickColor = value;
    if (m_recordMouseClickColorPicker != nullptr) {
        const QSignalBlocker blocker(m_recordMouseClickColorPicker);
        m_recordMouseClickColorPicker->setValue(adqt::widgets::AdColorValue::solid(value));
    }
    updateRecordingExportSettingsControls();
}

QColor ScreenshotToolPalette::recordingMouseClickColor() const {
    return m_recordingMouseClickColor;
}

void ScreenshotToolPalette::setRecordingMouseHighlightEnabled(bool value) {
    m_recordingMouseHighlightEnabled = value;
    refreshRecordingMouseOptions();
}
bool ScreenshotToolPalette::recordingMouseHighlightEnabled() const {
    return m_recordingMouseHighlightEnabled;
}
void ScreenshotToolPalette::setRecordingRecordMouseClicks(bool value) {
    m_recordingRecordMouseClicks = value;
    refreshRecordingMouseOptions();
}
void ScreenshotToolPalette::setRecordingRecordMouseScrolling(bool value) {
    m_recordingRecordMouseScrolling = value;
    refreshRecordingMouseOptions();
}
bool ScreenshotToolPalette::recordingRecordMouseClicks() const {
    return m_recordingRecordMouseClicks;
}
bool ScreenshotToolPalette::recordingRecordMouseScrolling() const {
    return m_recordingRecordMouseScrolling;
}
void ScreenshotToolPalette::setRecordingMouseHighlightColor(const QColor& value) {
    m_recordingMouseHighlightColor = value.isValid() ? value : QColor(255, 255, 0, 128);
    if (m_recordHighlightColorPicker) {
        const QSignalBlocker blocker(m_recordHighlightColorPicker);
        m_recordHighlightColorPicker->setValue(
            adqt::widgets::AdColorValue::solid(m_recordingMouseHighlightColor));
    }
    refreshRecordingHighlightSwatch();
}
QColor ScreenshotToolPalette::recordingMouseHighlightColor() const {
    return m_recordingMouseHighlightColor;
}

void ScreenshotToolPalette::setRecordingMouseHighlightRadius(int value) {
    m_recordingMouseHighlightRadius = std::clamp(value, 8, 128);
    if (m_recordHighlightRadiusInput) {
        const QSignalBlocker blocker(m_recordHighlightRadiusInput);
        m_recordHighlightRadiusInput->setValue(m_recordingMouseHighlightRadius);
    }
}

int ScreenshotToolPalette::recordingMouseHighlightRadius() const {
    return m_recordingMouseHighlightRadius;
}

void ScreenshotToolPalette::setRecordingPostProcessingEnabled(bool enabled) {
    m_recordPostProcessingEnabled = enabled;
    if (m_recordPostProcessingButton) {
        const QSignalBlocker blocker(m_recordPostProcessingButton);
        m_recordPostProcessingButton->setChecked(enabled);
        setScreenshotToolPaletteButtonActive(m_recordPostProcessingButton, enabled);
    }
}
bool ScreenshotToolPalette::recordingPostProcessingEnabled() const {
    return m_recordPostProcessingEnabled;
}
void ScreenshotToolPalette::setRecordingPostProcessingEffect(const QString& effect) {
    m_recordPlaybackTimeSelected = effect == QStringLiteral("playback_time");
    refreshRecordingPostProcessingOptions();
}
QString ScreenshotToolPalette::recordingPostProcessingEffect() const {
    return m_recordPlaybackTimeSelected ? QStringLiteral("playback_time")
                                        : QStringLiteral("progress_bar");
}
void ScreenshotToolPalette::setRecordingProgressBarSize(int size) {
    m_recordProgressBarSize = std::clamp(size, 3, 32);
    if (m_recordProgressBarSizeInput) {
        const QSignalBlocker blocker(m_recordProgressBarSizeInput);
        m_recordProgressBarSizeInput->setValue(m_recordProgressBarSize);
    }
}
int ScreenshotToolPalette::recordingProgressBarSize() const {
    return m_recordProgressBarSize;
}

void ScreenshotToolPalette::setRecordingProgressBarColor(const QColor& color) {
    m_recordProgressBarColor = color.isValid() ? color : QColor(22, 119, 255);
    if (m_recordProgressBarColorPicker) {
        const QSignalBlocker blocker(m_recordProgressBarColorPicker);
        m_recordProgressBarColorPicker->setValue(
            adqt::widgets::AdColorValue::solid(m_recordProgressBarColor));
    }
}
QColor ScreenshotToolPalette::recordingProgressBarColor() const {
    return m_recordProgressBarColor;
}

void ScreenshotToolPalette::refreshRecordingMouseOptions() {
    if (!m_recordHighlightCheckbox || !m_recordClicksCheckbox || !m_recordScrollingCheckbox) {
        return;
    }
    const QSignalBlocker highlightBlocker(m_recordHighlightCheckbox);
    const QSignalBlocker clicksBlocker(m_recordClicksCheckbox);
    const QSignalBlocker scrollingBlocker(m_recordScrollingCheckbox);
    m_recordHighlightCheckbox->setText(tr("Mouse highlight"));
    m_recordClicksCheckbox->setText(tr("Record mouse clicks"));
    m_recordScrollingCheckbox->setText(tr("Record mouse scrolling"));
    m_recordHighlightCheckbox->setAccessibleName(tr("Mouse highlight"));
    m_recordClicksCheckbox->setAccessibleName(tr("Record mouse clicks"));
    m_recordScrollingCheckbox->setAccessibleName(tr("Record mouse scrolling"));
    m_recordHighlightCheckbox->setChecked(m_recordingMouseHighlightEnabled);
    m_recordClicksCheckbox->setChecked(m_recordingRecordMouseClicks);
    m_recordScrollingCheckbox->setChecked(m_recordingRecordMouseScrolling);
    for (auto* checkbox : {m_recordHighlightCheckbox.data(), m_recordClicksCheckbox.data(),
                           m_recordScrollingCheckbox.data()}) {
        auto tokens = adqt::widgets::AdCheckbox::ComponentTokens{};
        tokens.metrics.checkboxSize = scaledMetric(16);
        tokens.metrics.labelPaddingInlineStart = scaledMetric(8);
        tokens.metrics.textLineHeight = scaledMetric(22);
        checkbox->setComponentTokens(tokens);
        QFont textFont = font();
        textFont.setPixelSize(scaledMetric(14));
        checkbox->setFont(textFont);
    }
    if (auto* content = m_recordCursorPopover->contentWidget()) {
        content->layout()->setSpacing(scaledMetric(8));
    }
}

void ScreenshotToolPalette::refreshRecordingKeyboardOptions() {
    if (!m_recordNumberKeysCheckbox || !m_recordLettersAndSymbolsCheckbox ||
        !m_recordControlKeysCheckbox || !m_recordPreserveKeyboardShortcutsCheckbox) {
        return;
    }
    const QSignalBlocker numbersBlocker(m_recordNumberKeysCheckbox);
    const QSignalBlocker lettersBlocker(m_recordLettersAndSymbolsCheckbox);
    const QSignalBlocker controlsBlocker(m_recordControlKeysCheckbox);
    const QSignalBlocker shortcutsBlocker(m_recordPreserveKeyboardShortcutsCheckbox);
    m_recordNumberKeysCheckbox->setText(tr("Number keys"));
    m_recordLettersAndSymbolsCheckbox->setText(tr("Letters and symbols"));
    m_recordControlKeysCheckbox->setText(tr("Control keys"));
    m_recordPreserveKeyboardShortcutsCheckbox->setText(tr("Preserve keyboard shortcuts"));
    m_recordNumberKeysCheckbox->setChecked(m_recordingRecordNumberKeys);
    m_recordLettersAndSymbolsCheckbox->setChecked(m_recordingRecordLettersAndSymbols);
    m_recordControlKeysCheckbox->setChecked(m_recordingRecordControlKeys);
    m_recordPreserveKeyboardShortcutsCheckbox->setChecked(m_recordingPreserveKeyboardShortcuts);
    m_recordPreserveKeyboardShortcutsCheckbox->setEnabled(m_recordingRecordControlKeys);
    for (auto* checkbox :
         {m_recordNumberKeysCheckbox.data(), m_recordLettersAndSymbolsCheckbox.data(),
          m_recordControlKeysCheckbox.data(), m_recordPreserveKeyboardShortcutsCheckbox.data()}) {
        checkbox->setAccessibleName(checkbox->text());
        auto tokens = adqt::widgets::AdCheckbox::ComponentTokens{};
        tokens.metrics.checkboxSize = scaledMetric(16);
        tokens.metrics.labelPaddingInlineStart = scaledMetric(8);
        tokens.metrics.textLineHeight = scaledMetric(22);
        checkbox->setComponentTokens(tokens);
        QFont textFont = font();
        textFont.setPixelSize(scaledMetric(14));
        checkbox->setFont(textFont);
    }
    if (auto* content = m_recordKeyboardPopover->contentWidget()) {
        content->layout()->setSpacing(scaledMetric(8));
    }
}

void ScreenshotToolPalette::refreshRecordingFollowMouseOptions() {
    if (!m_recordFollowMouseSmoothMovementCheckbox || !m_recordFollowMouseReduceJitterCheckbox ||
        !m_recordFollowMouseOptimizeFullScreenCheckbox) {
        return;
    }
    const auto updateCheckbox = [this](adqt::widgets::AdCheckbox* checkbox, const QString& label,
                                       const QString& description, bool checked) {
        const QSignalBlocker blocker(checkbox);
        checkbox->setText(label);
        checkbox->setAccessibleName(label);
        checkbox->setToolTip(description);
        checkbox->setAccessibleDescription(description);
        checkbox->setChecked(checked);
        auto tokens = adqt::widgets::AdCheckbox::ComponentTokens{};
        tokens.metrics.checkboxSize = scaledMetric(16);
        tokens.metrics.labelPaddingInlineStart = scaledMetric(8);
        tokens.metrics.textLineHeight = scaledMetric(22);
        checkbox->setComponentTokens(tokens);
        QFont textFont = font();
        textFont.setPixelSize(scaledMetric(14));
        checkbox->setFont(textFont);
    };
    updateCheckbox(m_recordFollowMouseSmoothMovementCheckbox, tr("Smooth movement"),
                   tr("Animate the recording area as it follows the cursor."),
                   m_recordingFollowMouseSmoothMovement);
    updateCheckbox(
        m_recordFollowMouseReduceJitterCheckbox, tr("Reduce jitter"),
        tr("Start moving the recording area when the cursor enters the outer twelfth of its width "
           "or height."),
        m_recordingFollowMouseReduceJitter);
    updateCheckbox(
        m_recordFollowMouseOptimizeFullScreenCheckbox, tr("Optimize full-screen recording"),
        tr("When recording a full monitor, capture the entire monitor under the cursor."),
        m_recordingFollowMouseOptimizeFullScreen);
    if (auto* content = m_recordFollowMousePopover->contentWidget()) {
        content->layout()->setSpacing(scaledMetric(8));
    }
}

void ScreenshotToolPalette::refreshRecordingOptionRadio(adqt::widgets::AdRadio* radio,
                                                        const QString& label) {
    radio->setText(label);
    radio->setAccessibleName(label);
    auto tokens = adqt::widgets::AdRadio::ComponentTokens{};
    tokens.metrics.radioSize = scaledMetric(16);
    tokens.metrics.dotSize = scaledMetric(8);
    tokens.metrics.labelPaddingInlineStart = scaledMetric(8);
    tokens.metrics.textLineHeight = scaledMetric(22);
    radio->setComponentTokens(tokens);
    QFont textFont = font();
    textFont.setPixelSize(scaledMetric(14));
    radio->setFont(textFont);
}

void ScreenshotToolPalette::refreshRecordingWebcamOptions() {
    if (!m_recordWebcamSquareRadio || !m_recordWebcamCircleRadio) {
        return;
    }
    refreshRecordingOptionRadio(m_recordWebcamSquareRadio, tr("Square"));
    refreshRecordingOptionRadio(m_recordWebcamCircleRadio, tr("Circle"));
    m_recordWebcamSquareRadio->parentWidget()->layout()->setSpacing(scaledMetric(8));
}

void ScreenshotToolPalette::refreshRecordingPostProcessingOptions() {
    if (!m_recordProgressBarRadio || !m_recordPlaybackTimeRadio) {
        return;
    }
    const QSignalBlocker progressBlocker(m_recordProgressBarRadio);
    const QSignalBlocker playbackBlocker(m_recordPlaybackTimeRadio);
    refreshRecordingOptionRadio(m_recordProgressBarRadio, tr("Show progress bar"));
    refreshRecordingOptionRadio(m_recordPlaybackTimeRadio, tr("Show playback time"));
    m_recordProgressBarRadio->setChecked(!m_recordPlaybackTimeSelected);
    m_recordPlaybackTimeRadio->setChecked(m_recordPlaybackTimeSelected);
    if (auto* content = m_recordPostProcessingPopover->contentWidget()) {
        content->layout()->setSpacing(scaledMetric(8));
    }
}

void ScreenshotToolPalette::refreshRecordingHighlightSwatch() {
    if (!m_recordHighlightSwatch) {
        return;
    }
    QPixmap swatch(144, 48);
    swatch.fill(Qt::transparent);
    QPainter painter(&swatch);
    painter.fillRect(0, 0, 48, 48, Qt::white);
    painter.fillRect(48, 0, 48, 48, QColor(40, 40, 40));
    painter.fillRect(96, 0, 48, 48, QColor(80, 140, 220));
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    painter.setPen(Qt::NoPen);
    painter.setBrush(m_recordingMouseHighlightColor);
    for (int x : {24, 72, 120}) {
        painter.drawEllipse(QPointF(x, 24), 20, 20);
    }
    painter.end();
    m_recordHighlightSwatch->setPixmap(swatch);
}

void ScreenshotToolPalette::setRecordingCursorVisible(bool visible) {
    if (m_recordingCursorVisible == visible) {
        return;
    }
    m_recordingCursorVisible = visible;
    updateRecordingExportSettingsControls();
}

void ScreenshotToolPalette::setRecordingKeyboardVisible(bool visible) {
    if (m_recordingKeyboardVisible == visible) {
        return;
    }
    m_recordingKeyboardVisible = visible;
    updateRecordingExportSettingsControls();
}

bool ScreenshotToolPalette::recordingKeyboardVisible() const {
    return m_recordingKeyboardVisible;
}

bool ScreenshotToolPalette::recordingCursorVisible() const {
    return m_recordingCursorVisible;
}

void ScreenshotToolPalette::setScreenshotRegionType(ScreenshotRegionType type) {
    if (m_screenshotRegionType == type) {
        return;
    }
    m_screenshotRegionType = type;
    if (auto* group = findChild<adqt::widgets::AdRadioButtonGroup*>(
            QStringLiteral("screenshotMoveRegionTypeButtonGroup"))) {
        const QSignalBlocker blocker(group);
        group->setCheckedId(int(type));
    }
}

void ScreenshotToolPalette::setSelectionBackgroundOpacityState(int percent, bool available) {
    m_backgroundOpacityPercent = std::clamp(percent, 0, 100);
    m_backgroundOpacityAvailable = available;
    if (m_backgroundOpacityEditor) {
        m_backgroundOpacityEditor->setEnabled(available);
        m_backgroundOpacityEditor->setValue(
            m_backgroundOpacityPreviewPercent.value_or(m_backgroundOpacityPercent));
        m_backgroundOpacityEditor->setValueSuffix(QStringLiteral("%"));
        m_backgroundOpacityEditor->setAccessibleName(tr("Selection background opacity"));
        m_backgroundOpacityEditor->setAccessibleDescription(m_backgroundOpacityEditor->valueText());
        if (!available)
            emit selectionBackgroundPreviewVisibleChanged(false);
    }
}

void ScreenshotToolPalette::setSelectionBackgroundOpacityPreview(std::optional<int> percent) {
    if (m_backgroundOpacityPreviewPercent == percent)
        return;
    m_backgroundOpacityPreviewPercent = percent;
    emit selectionBackgroundOpacityPreviewChanged(percent);
}

void ScreenshotToolPalette::setSelectionBackgroundBlurPercent(int percent) {
    percent = std::clamp(percent, 0, 100);
    if (m_backgroundBlurPercent == percent)
        return;
    m_backgroundBlurPercent = percent;
    syncScreenshotToolPaletteNumericSliders(m_backgroundOpacityEditor);
}

void ScreenshotToolPalette::setLayoutCompactionState(ScreenshotLayoutCompaction options,
                                                     bool available, bool canvasUsesPoints) {
    m_layoutCompaction = options.normalized();
    m_layoutCompactionAvailable = available;
    m_layoutCompactionCanvasUsesPoints = canvasUsesPoints;
    if (m_layoutCompactionButton) {
        m_layoutCompactionButton->setEnabled(available);
        setScreenshotToolPaletteButtonActive(m_layoutCompactionButton, m_layoutCompaction.enabled);
        m_layoutCompactionButton->setAccessibleDescription(
            !available                   ? tr("Only available for multi-region selections")
            : m_layoutCompaction.enabled ? tr("Layout compaction enabled")
                                         : tr("Layout compaction disabled"));
    }
    if (m_layoutSpacingEditor) {
        m_layoutSpacingEditor->setEnabled(available);
        m_layoutSpacingEditor->setValue(m_layoutCompaction.spacing);
        m_layoutSpacingEditor->setValueSuffix(screenshotSelectionDisplayUnitText(
            canvasUsesPoints ? ScreenshotSelectionDisplayUnit::LogicalPixels
                             : ScreenshotSelectionDisplayUnit::PhysicalPixels));
        m_layoutSpacingEditor->setAccessibleDescription(
            available ? m_layoutSpacingEditor->valueText()
                      : tr("Only available for multi-region selections"));
    }
}

void ScreenshotToolPalette::setScrollingAutoScrollIntervalMs(int milliseconds) {
    m_scrollingAutoScrollIntervalMs =
        std::clamp(milliseconds, kScreenshotScrollingAutoScrollIntervalMinimum,
                   kScreenshotScrollingAutoScrollIntervalMaximum);
    if (m_scrollingAutoScrollIntervalEditor != nullptr) {
        m_scrollingAutoScrollIntervalEditor->setValue(m_scrollingAutoScrollIntervalMs);
    }
}

int ScreenshotToolPalette::scrollingAutoScrollIntervalMs() const {
    return m_scrollingAutoScrollIntervalMs;
}

void ScreenshotToolPalette::setScrollingCaptureInterface(bool enabled) {
    m_scrollingCaptureInterface = enabled;
    if (m_scrollingCaptureInterfaceCheckbox)
        m_scrollingCaptureInterfaceCheckbox->setChecked(enabled);
}

void ScreenshotToolPalette::setCursorVisible(bool enabled) {
    m_cursorVisible = enabled;
    setScreenshotToolPaletteButtonActive(m_cursorButton, enabled);
}

void ScreenshotToolPalette::setCursorAvailable(bool available) {
    m_cursorAvailable = available;
    if (m_cursorButton)
        m_cursorButton->setEnabled(available && !m_recaptureBusy);
    refreshShortcutTooltips();
}

bool ScreenshotToolPalette::cursorVisible() const {
    return m_cursorVisible;
}

void ScreenshotToolPalette::setSelectionDisplayUnit(ScreenshotSelectionDisplayUnit unit) {
    if (m_selectionDisplayUnit == unit)
        return;
    m_selectionDisplayUnit = unit;
    if (auto* group = m_selectionDisplayUnitGroup.data()) {
        const QSignalBlocker blocker(group);
        group->setCheckedId(int(unit));
    }
}

void ScreenshotToolPalette::setSelectionToolbarHidden(bool hidden) {
    m_selectionToolbarHidden = hidden;
    setScreenshotToolPaletteButtonActive(m_hideSelectionToolbarButton, hidden);
}

bool ScreenshotToolPalette::selectionToolbarHidden() const {
    return m_selectionToolbarHidden;
}

void ScreenshotToolPalette::setRecaptureBusy(bool busy) {
    m_recaptureBusy = busy;
    if (m_cursorButton)
        m_cursorButton->setEnabled(m_cursorAvailable && !busy);
    setQrCodeState(m_qrCodeAvailable, m_qrCodeVisible, m_qrCodeError);
    for (auto* button : {m_addRegionButton, m_subtractRegionButton})
        if (button)
            button->setEnabled(!busy);
    if (m_recaptureButton != nullptr) {
        m_recaptureButton->setEnabled(!busy);
    }
}

void ScreenshotToolPalette::setQrCodeState(bool available, bool visible, const QString& error) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_qrCodeAvailable = available;
    m_qrCodeVisible = visible;
    m_qrCodeError = error;
    if (m_showQrCodeButton) {
        m_showQrCodeButton->setEnabled(available && !m_recaptureBusy);
        m_showQrCodeButton->setCheckable(true);
        m_showQrCodeButton->setCheckedUsesActiveStyle(false);
        const QSignalBlocker blocker(m_showQrCodeButton);
        m_showQrCodeButton->setChecked(available && visible);
        setScreenshotToolPaletteButtonActive(m_showQrCodeButton, available && visible);
        m_showQrCodeButton->setAccessibleName(tr("Show QR code"));
        m_showQrCodeButton->setToolTip(error.isEmpty() ? tr("Show QR code") : error);
    }
#else
    Q_UNUSED(available);
    Q_UNUSED(visible);
    Q_UNUSED(error);
#endif
}

bool ScreenshotToolPalette::recaptureBusy() const {
    return m_recaptureBusy;
}

void ScreenshotToolPalette::setOcrBusy(bool busy) {
    m_ocrBusy = busy;
    updateTextRecognitionBusy();
}

void ScreenshotToolPalette::setOcrEnabled(bool enabled) {
    if (m_ocrEnabled == enabled) {
        return;
    }
    m_ocrEnabled = enabled;
    if (m_ocrButton != nullptr) {
        m_ocrButton->setEnabled(enabled);
    }
    if (m_textTranslationButton != nullptr) {
        m_textTranslationButton->setEnabled(enabled);
    }
    refreshActionToolGroups();
}

void ScreenshotToolPalette::setScrollingRecognitionMode(ScreenshotScrollingRecognitionMode mode) {
    finishScrollingSelectionMove();
    if (m_scrollingRecognitionMode == mode) {
        updateScrollingRecognitionButtons();
        return;
    }
    m_scrollingRecognitionMode = mode;
    updateScrollingRecognitionButtons();
    emit scrollingRecognitionModeChanged(mode);
}

ScreenshotScrollingRecognitionMode ScreenshotToolPalette::scrollingRecognitionMode() const {
    return m_scrollingRecognitionMode;
}

void ScreenshotToolPalette::updateScrollingRecognitionButtons() {
    if (m_scrollingSplitButton)
        m_scrollingSplitButton->setEnabled(!m_scrollingFileOnly);
    if (m_scrollingEditButton)
        m_scrollingEditButton->setEnabled(!m_scrollingFileOnly);
    if (m_scrollingMoveHorizontalButton)
        m_scrollingMoveHorizontalButton->setEnabled(
            m_scrollingScreenshotMode &&
            m_scrollingRecognitionMode == ScreenshotScrollingRecognitionMode::Horizontal);
    if (m_scrollingMoveVerticalButton)
        m_scrollingMoveVerticalButton->setEnabled(m_scrollingScreenshotMode &&
                                                  m_scrollingRecognitionMode ==
                                                      ScreenshotScrollingRecognitionMode::Vertical);
    setScreenshotToolPaletteButtonActive(m_scrollingAutoScrollButton, m_scrollingAutoScroll);
    const auto updateButton = [this](adqt::widgets::AdButton* button,
                                     ScreenshotScrollingRecognitionMode mode) {
        if (button == nullptr) {
            return;
        }
        setScreenshotToolPaletteButtonActive(button, m_scrollingRecognitionMode == mode);
    };
    updateButton(m_scrollingVerticalButton, ScreenshotScrollingRecognitionMode::Vertical);
    updateButton(m_scrollingHorizontalButton, ScreenshotScrollingRecognitionMode::Horizontal);
}

void ScreenshotToolPalette::setTableBusy(bool busy) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    m_tableBusy = busy;
    if (m_openSpreadsheetFileButton != nullptr)
        m_openSpreadsheetFileButton->setEnabled(m_tableEditingAvailable && !busy);
    updateTableQrBusy();
#else
    Q_UNUSED(busy);
#endif
}

void ScreenshotToolPalette::setTableEnabled(bool enabled) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEnabled == enabled) {
        return;
    }
    m_tableEnabled = enabled;
    updateTableQrEnabled();
#else
    Q_UNUSED(enabled);
#endif
}

void ScreenshotToolPalette::setQrBusy(bool busy) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_qrBusy = busy;
    updateTableQrBusy();
#else
    Q_UNUSED(busy);
#endif
}

void ScreenshotToolPalette::setQrEnabled(bool enabled) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrEnabled == enabled) {
        return;
    }
    m_qrEnabled = enabled;
    updateTableQrEnabled();
#else
    Q_UNUSED(enabled);
#endif
}

void ScreenshotToolPalette::setTableEditingState(bool available, bool canUndo, bool canRedo,
                                                 bool canMerge, bool canSplit, bool canReset) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    m_tableEditingAvailable = available;
    m_tableCanUndo = canUndo;
    m_tableCanRedo = canRedo;
    m_tableCanMerge = canMerge;
    m_tableCanSplit = canSplit;
    m_tableCanReset = canReset;
    if (m_openSpreadsheetFileButton != nullptr)
        m_openSpreadsheetFileButton->setEnabled(available && !m_tableBusy);
    if (m_tableMergeButton != nullptr) {
        m_tableMergeButton->setEnabled(available && canMerge);
    }
    if (m_tableSplitButton != nullptr) {
        m_tableSplitButton->setEnabled(available && canSplit);
    }
    if (m_tableResetButton != nullptr) {
        m_tableResetButton->setEnabled(available && canReset);
    }
    updateHistoryActionAvailability();
#else
    Q_UNUSED(available);
    Q_UNUSED(canUndo);
    Q_UNUSED(canRedo);
    Q_UNUSED(canMerge);
    Q_UNUSED(canSplit);
    Q_UNUSED(canReset);
#endif
}

void ScreenshotToolPalette::setTextEditingState(bool available, bool editing, bool canUndo,
                                                bool canRedo) {
    m_textResultAvailable = available;
    m_textEditing = editing;
    m_textEditingAvailable = available && editing;
    m_textCanUndo = canUndo;
    m_textCanRedo = canRedo;
    if (m_textEditButton != nullptr) {
        m_textEditButton->setEnabled(available);
        setScreenshotToolPaletteButtonActive(m_textEditButton, editing);
    }
    if (m_textTranslateButton != nullptr) {
        m_textTranslateButton->setEnabled(available);
    }
    if (m_jumpToTranslationPageButton != nullptr) {
        m_jumpToTranslationPageButton->setEnabled(available);
    }
    if (m_textFormattingSelect != nullptr) {
        m_textFormattingSelect->setEnabled(available && !m_textTranslating);
    }
    if (m_textPunctuationSelect != nullptr) {
        m_textPunctuationSelect->setEnabled(available && !m_textTranslating);
    }
    if (m_textResetButton != nullptr) {
        m_textResetButton->setEnabled(available &&
                                      (editing || (m_textTranslating && m_textCanReset)) &&
                                      !(m_textTranslating && m_textTranslationStreaming));
    }
    updateHistoryActionAvailability();
}

void ScreenshotToolPalette::setLatexEditingState(bool available, bool canUndo, bool canRedo) {
    m_latexEditingAvailable = available;
    m_latexCanUndo = canUndo;
    m_latexCanRedo = canRedo;
    updateHistoryActionAvailability();
}

void ScreenshotToolPalette::setTextTranslationState(bool available, bool translating,
                                                    bool streaming, bool canUndo, bool canRedo,
                                                    bool canReset, bool originalImage) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    m_textResultAvailable = available;
    m_textTranslating = translating;
    m_textTranslationStreaming = streaming;
    m_textTranslationInImage = translating && originalImage;
    const bool editingLocked = m_textTranslationInImage || (translating && streaming);
    const bool editorActive = translating ? !originalImage : m_textEditing;
    m_textEditingAvailable = available && editorActive;
    if (translating) {
        m_textCanUndo = canUndo;
        m_textCanRedo = canRedo;
    }
    m_textCanReset = canReset;
    if (m_textTranslateButton != nullptr) {
        m_textTranslateButton->setEnabled(available);
        setScreenshotToolPaletteButtonActive(m_textTranslateButton, translating);
    }
    if (m_jumpToTranslationPageButton != nullptr) {
        m_jumpToTranslationPageButton->setEnabled(available);
    }
    if (m_textEditButton != nullptr) {
        setScreenshotToolPaletteButtonActive(m_textEditButton, available && editorActive);
    }
    if (m_textFormattingSelect != nullptr) {
        m_textFormattingSelect->setEnabled(available && !editingLocked);
    }
    if (m_textPunctuationSelect != nullptr) {
        m_textPunctuationSelect->setEnabled(available && !editingLocked);
    }
    if (m_textResetButton != nullptr) {
        m_textResetButton->setEnabled(available && !editingLocked &&
                                      (translating ? canReset : m_textEditing));
    }
    if (m_textSettingsButton != nullptr) {
        m_textSettingsButton->setEnabled(available);
    }
    if (translating && m_activeTool == Tool::Ocr) {
        setActiveTool(Tool::TextTranslation);
    } else {
        updateTextRecognitionBusy();
    }
    updateHistoryActionAvailability();
#else
    Q_UNUSED(available);
    Q_UNUSED(translating);
    Q_UNUSED(streaming);
    Q_UNUSED(canUndo);
    Q_UNUSED(canRedo);
    Q_UNUSED(canReset);
    Q_UNUSED(originalImage);
#endif
}

void ScreenshotToolPalette::setJumpToTranslationPageVisible(bool visible) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_jumpToTranslationPageVisible == visible) {
        return;
    }
    m_jumpToTranslationPageVisible = visible && snow_shot::app::edition::textTranslation;
    if (m_jumpToTranslationPageButton == nullptr) {
        return;
    }
    if (applyActiveToolSecondaryToolbarVisibility()) {
        updateToolbarGeometry();
        update();
        emit visibleContentChanged();
    }
#else
    Q_UNUSED(visible);
#endif
}

void ScreenshotToolPalette::setTextTransformSelections(const QString& formatting,
                                                       const QString& punctuation) {
    m_textFormattingSelection = formatting;
    m_textPunctuationSelection = punctuation;
    if (m_textFormattingSelect != nullptr) {
        const QSignalBlocker blocker(m_textFormattingSelect);
        m_textFormattingSelect->setCurrentValue(formatting.isEmpty() ? QVariant{}
                                                                     : QVariant{formatting});
    }
    if (m_textPunctuationSelect != nullptr) {
        const QSignalBlocker blocker(m_textPunctuationSelect);
        m_textPunctuationSelect->setCurrentValue(punctuation.isEmpty() ? QVariant{}
                                                                       : QVariant{punctuation});
    }
}

bool ScreenshotToolPalette::scrollingScreenshotMode() const {
    return m_scrollingScreenshotMode;
}

SnowCanvasShapeStyle ScreenshotToolPalette::rectangleStyle() const {
    return m_styleControls->rectangleStyle();
}

void ScreenshotToolPalette::setRectangleStyle(const SnowCanvasShapeStyle& style) {
    m_styleControls->setRectangleStyle(style);
}

void ScreenshotToolPalette::setStyleToolbarState(const SnowCanvasStyleToolbarState& state) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.set_style_toolbar_state");
    m_styleControls->setStyleToolbarState(state);
    const bool hasSelectedElements = hasSelectedCanvasElements(state);
    const bool opacityAvailable = hasSelectedElements &&
                                  state.source != SnowCanvasStyleToolbarSource::SelectedSpotlight &&
                                  state.source != SnowCanvasStyleToolbarSource::SelectedMagnifier;
    updateSelectionActionAvailability(hasSelectedElements, state.selectedElementCount,
                                      opacityAvailable);
    // Canvas style state and palette tool state are delivered independently.
    // Style state synchronizes values, but only a style-capable active tool may
    // choose an editor. The active tool alone owns secondary-row visibility.
    const bool styleToolbarActive = activeToolUsesStyleToolbar();
    if (state.source == SnowCanvasStyleToolbarSource::Watermark) {
        if (!styleToolbarActive) {
            return;
        }
        const bool styleContentsEvicted = prepareStyleControlsForActivation(Tool::Watermark);
        static_cast<void>(ensureStyleFamily(Tool::Watermark));
        const bool styleControlsChanged = setStyleControlsActive(Tool::Watermark);
        const bool reconciled = finishStyleControlsActivation(Tool::Watermark);
        if (styleControlsChanged || styleContentsEvicted || reconciled) {
            updateToolbarGeometry();
            update();
            emit visibleContentChanged();
        }
        return;
    }
    if (state.source == SnowCanvasStyleToolbarSource::Eraser ||
        state.source == SnowCanvasStyleToolbarSource::DefaultRectangleEraser ||
        state.source == SnowCanvasStyleToolbarSource::DefaultBrushEraser) {
        if (state.source == SnowCanvasStyleToolbarSource::DefaultBrushEraser) {
            auto& styleState = m_styleControls->styleState();
            styleState.brushEraserStyle = state.brushEraserStyle;
            styleState.creationBrushEraserStyle = state.brushEraserStyle;
            m_styleControls->updateBrushEraserStrokeWidthControls(
                state.brushEraserStyle.strokeWidth);
        }
        return;
    }
    if (state.source == SnowCanvasStyleToolbarSource::DefaultRectangleFilter ||
        state.source == SnowCanvasStyleToolbarSource::SelectedRectangleFilter ||
        state.source == SnowCanvasStyleToolbarSource::DefaultPenFilter ||
        state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter) {
        const bool brushFilterSource =
            state.source == SnowCanvasStyleToolbarSource::DefaultPenFilter ||
            state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter;
        const Tool filterTool = brushFilterSource                  ? Tool::BrushFilter
                                : m_activeTool == Tool::AutoFilter ? Tool::AutoFilter
                                                                   : Tool::RectangleFilter;
        FilterEditor& activeFilterEditor = filterTool == Tool::AutoFilter ? m_autoFilterEditor
                                           : brushFilterSource            ? m_brushFilterEditor
                                                                          : m_filterEditor;
        if (styleToolbarActive) {
            static_cast<void>(prepareStyleControlsForActivation(filterTool));
            static_cast<void>(ensureStyleFamily(filterTool));
        }
        SnowCanvasFilterStyle& currentStyle =
            brushFilterSource ? m_styleControls->styleState().brushFilterStyle
                              : m_styleControls->styleState().rectangleFilterStyle;
        adqt::widgets::AdSelect* typeSelect = activeFilterEditor.typeSelect;
        adqt::widgets::AdSlider* intensitySlider = activeFilterEditor.intensitySlider;
        const bool sourceChanged = m_styleControls->styleState().filterStyleSource != state.source;
        const quint32 mixedChanged =
            m_styleControls->styleState().filterStyleMixed ^ state.filterStyleMixed;
        const bool typeChanged = sourceChanged || currentStyle.type != state.filterStyle.type ||
                                 (mixedChanged & SnowCanvasFilterStylePropertyType) != 0;
        const bool strengthChanged =
            sourceChanged ||
            !snowCanvasExactDoubleEqual(currentStyle.strength, state.filterStyle.strength) ||
            (mixedChanged & SnowCanvasFilterStylePropertyStrength) != 0;
        const bool opacityChanged =
            sourceChanged ||
            !snowCanvasExactDoubleEqual(currentStyle.opacity, state.filterStyle.opacity) ||
            (mixedChanged & SnowCanvasFilterStylePropertyOpacity) != 0;
        const bool strokeWidthChanged =
            sourceChanged ||
            !snowCanvasExactDoubleEqual(currentStyle.strokeWidth, state.filterStyle.strokeWidth) ||
            (mixedChanged & SnowCanvasFilterStylePropertyStrokeWidth) != 0;
        const bool mixedType = (state.filterStyleMixed & SnowCanvasFilterStylePropertyType) != 0;
        if (intensitySlider != nullptr) {
            intensitySlider->setEnabled(
                (state.filterStyleMixed & SnowCanvasFilterStyleMixedContainsSmartErase) == 0 &&
                (mixedType || filterTypeSupportsIntensity(state.filterStyle.type)));
        }
        FilterEditor& editor = activeFilterEditor;
        updateFilterIntensityIcon(editor);
        if (!typeChanged && !strengthChanged && !opacityChanged && !strokeWidthChanged &&
            m_activeStyleTool == filterTool) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
            return;
        }
        m_styleControls->styleState().filterStyleSource = state.source;
        currentStyle = state.filterStyle;
        if (state.source == SnowCanvasStyleToolbarSource::DefaultPenFilter) {
            m_styleControls->styleState().creationBrushFilterStyle = state.filterStyle;
        } else if (state.source == SnowCanvasStyleToolbarSource::DefaultRectangleFilter) {
            m_styleControls->styleState().creationRectangleFilterStyle = state.filterStyle;
        }
        if (state.source == SnowCanvasStyleToolbarSource::DefaultPenFilter ||
            state.source == SnowCanvasStyleToolbarSource::DefaultRectangleFilter) {
            m_styleControls->styleState().creationRectangleFilterStyle.strength =
                state.filterStyle.strength;
            m_styleControls->styleState().creationBrushFilterStyle.strength =
                state.filterStyle.strength;
        }
        m_styleControls->styleState().filterStyleMixed = state.filterStyleMixed;
        if ((state.source == SnowCanvasStyleToolbarSource::SelectedRectangleFilter ||
             state.source == SnowCanvasStyleToolbarSource::SelectedPenFilter) &&
            m_activeTool == Tool::Select && opacityChanged) {
            setSelectionOpacity(state.filterStyle.opacity,
                                (state.filterStyleMixed & SnowCanvasFilterStylePropertyOpacity) !=
                                    0);
        }
        if (typeChanged && typeSelect != nullptr) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_propertyGroupRefreshCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.filter.type_refresh");
            const QSignalBlocker blocker(typeSelect);
            if (mixedType) {
                typeSelect->setCurrentIndex(-1);
            } else {
                typeSelect->setCurrentData(static_cast<int>(state.filterStyle.type),
                                           adqt::widgets::AdSelect::DefaultValueRole);
            }
        }
        if (strengthChanged && intensitySlider != nullptr) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_propertyGroupRefreshCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.filter.strength_refresh");
            const QSignalBlocker blocker(intensitySlider);
            intensitySlider->setValue(qRound(state.filterStyle.strength * 100.0));
            intensitySlider->setAccessibleDescription(
                QStringLiteral("%1%").arg(intensitySlider->value()));
            intensitySlider->setProperty(
                "mixed", (state.filterStyleMixed & SnowCanvasFilterStylePropertyStrength) != 0);
        }
        if (opacityChanged) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_propertyGroupRefreshCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.filter.opacity_refresh");
        }
        if (brushFilterSource && strokeWidthChanged) {
            updateBrushFilterStrokeWidthControls();
        }
        synchronizeFilterModeGroups(filterTool);
        if (!styleToolbarActive) {
            return;
        }
        const bool styleControlsChanged = setStyleControlsActive(filterTool);
        const bool reconciled = finishStyleControlsActivation(filterTool);
        if (styleControlsChanged || reconciled) {
            updateToolbarGeometry();
            update();
            emit visibleContentChanged();
        }
        return;
    }
    Tool activeStyleTool = Tool::Shape;
    bool styleToolbarChanged = true;
    if (m_activeTool == Tool::Select) {
        qreal opacity = 1.0;
        bool mixed = false;
        if (state.source == SnowCanvasStyleToolbarSource::SelectedText) {
            opacity = state.textStyle.opacity;
            mixed = (state.textStyleMixed & SnowCanvasTextStyleMixedOpacity) != 0;
        } else if (state.source == SnowCanvasStyleToolbarSource::SelectedSerialNumber) {
            opacity = state.serialNumberStyle.opacity;
            mixed = (state.serialNumberStyleMixed & SnowCanvasSerialNumberStyleMixedOpacity) != 0;
        } else if (state.source == SnowCanvasStyleToolbarSource::SelectedSpeechBubble ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedRectangle ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedArrow ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedDistance ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedAngle ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedBracket ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedLine ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedFreeDraw ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedRectangleHighlight ||
                   state.source == SnowCanvasStyleToolbarSource::SelectedPenHighlight) {
            opacity = state.shapeStyle.opacity;
            mixed = (state.shapeStyleMixed & SnowCanvasShapeStyleMixedOpacity) != 0;
        }
        setSelectionOpacity(opacity, mixed);
        activeStyleTool = Tool::Shape;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultMagnifier ||
               state.source == SnowCanvasStyleToolbarSource::SelectedMagnifier) {
        activeStyleTool = Tool::Magnifier;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultBracket ||
               state.source == SnowCanvasStyleToolbarSource::SelectedBracket) {
        activeStyleTool = Tool::Bracket;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultAngle ||
               state.source == SnowCanvasStyleToolbarSource::SelectedAngle) {
        activeStyleTool = Tool::Angle;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultDistance ||
               state.source == SnowCanvasStyleToolbarSource::SelectedDistance) {
        activeStyleTool = Tool::Distance;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultArrow ||
               state.source == SnowCanvasStyleToolbarSource::SelectedArrow) {
        activeStyleTool = Tool::Arrow;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultLine ||
               state.source == SnowCanvasStyleToolbarSource::SelectedLine) {
        activeStyleTool = Tool::Line;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultFreeDraw ||
               state.source == SnowCanvasStyleToolbarSource::SelectedFreeDraw) {
        activeStyleTool = Tool::Brush;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultRectangleHighlight ||
               state.source == SnowCanvasStyleToolbarSource::SelectedRectangleHighlight) {
        activeStyleTool = Tool::RectangleHighlight;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultPenHighlight ||
               state.source == SnowCanvasStyleToolbarSource::SelectedPenHighlight) {
        activeStyleTool = Tool::BrushHighlight;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultSpotlight ||
               state.source == SnowCanvasStyleToolbarSource::SelectedSpotlight) {
        activeStyleTool = Tool::Spotlight;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultText ||
               state.source == SnowCanvasStyleToolbarSource::SelectedText) {
        activeStyleTool = Tool::Text;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultSerialNumber ||
               state.source == SnowCanvasStyleToolbarSource::SelectedSerialNumber) {
        activeStyleTool = Tool::SequenceNumber;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultSpeechBubble ||
               state.source == SnowCanvasStyleToolbarSource::SelectedSpeechBubble) {
        activeStyleTool = Tool::SpeechBubble;
    } else if (state.source == SnowCanvasStyleToolbarSource::DefaultRectangle ||
               state.source == SnowCanvasStyleToolbarSource::SelectedRectangle) {
        activeStyleTool = Tool::Shape;
    } else {
        styleToolbarChanged = false;
    }

    if (styleToolbarChanged && styleToolbarActive) {
        const bool styleContentsEvicted = prepareStyleControlsForActivation(activeStyleTool);
        static_cast<void>(ensureStyleFamily(activeStyleTool));
        const bool styleControlsChanged = setStyleControlsActive(activeStyleTool);
        const bool reconciled = finishStyleControlsActivation(activeStyleTool);
        if (styleControlsChanged || styleContentsEvicted || reconciled) {
            updateToolbarGeometry();
            update();
            emit visibleContentChanged();
        }
    }
}

void ScreenshotToolPalette::setWatermarkConfig(const SnowCanvasWatermarkConfig& config) {
    if (!config.text.isEmpty() || !config.templateValue.isEmpty() ||
        config.templateApplicationTime.has_value()) {
        m_watermarkContentRestorePending = false;
    }
    m_styleControls->setWatermarkConfig(config);
}

void ScreenshotToolPalette::restoreWatermarkContentForActivation(
    const SnowCanvasWatermarkConfig& current) {
    if (!m_watermarkContentRestorePending) {
        m_styleControls->setWatermarkConfig(current, true);
        return;
    }
    // Document content, including a deliberately cleared template, owns its timestamp.
    if (!current.text.isEmpty() || !current.templateValue.isEmpty() ||
        current.templateApplicationTime.has_value()) {
        m_watermarkContentRestorePending = false;
        m_styleControls->setWatermarkConfig(current, true);
        return;
    }
    const auto content = snow_shot::storage::WatermarkContentSettings().content();
    if (content.text.isEmpty() && content.templateValue.isEmpty()) {
        m_watermarkContentRestorePending = false;
        return;
    }
    auto restored = current;
    restored.text = content.text;
    restored.templateValue = content.templateValue;
    restored.templateApplicationTime = content.templateValue.isEmpty()
                                           ? std::nullopt
                                           : m_styleControls->watermarkTemplateApplicationTime();
    if (!submitStyleEdit(SnowCanvasWatermarkEdit{restored, SnowCanvasWatermarkText |
                                                               SnowCanvasWatermarkTemplate})) {
        return;
    }
    m_watermarkContentRestorePending = false;
    m_styleControls->setWatermarkConfig(restored, true);
}

void ScreenshotToolPalette::setWatermarkTemplateModalOwnerWindow(QWidget* owner) {
    m_watermarkTemplateModalOwnerWindow = owner;
}

void ScreenshotToolPalette::setDrawTemplateCallbacks(
    std::function<QByteArray()> selectedPayload,
    std::function<void(const QByteArray&)> insertPayload) {
    m_selectedDrawTemplatePayload = std::move(selectedPayload);
    m_insertDrawTemplatePayload = std::move(insertPayload);
}

void ScreenshotToolPalette::setSpotlightConfig(const SnowCanvasSpotlightConfig& config) {
    m_styleControls->styleState().spotlightConfig = config;
    m_styleControls->updateSpotlightColorControls(config.color);
    if (m_spotlightOpacitySlider != nullptr) {
        const QSignalBlocker blocker(m_spotlightOpacitySlider);
        m_spotlightOpacitySlider->setValue(qRound(std::clamp(config.opacity, 0.0, 1.0) * 100.0));
        m_spotlightOpacitySlider->setAccessibleDescription(
            QStringLiteral("%1%").arg(qRound(m_spotlightOpacitySlider->value())));
    }
}

void ScreenshotToolPalette::updateToolbarGeometry() {
    markLayoutDirty();
    ensureLayoutApplied();
}

void ScreenshotToolPalette::updateStyleToolbarGeometryOnly() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.style_panel_geometry");
    if (m_rectangleStylePanel == nullptr) {
        return;
    }

    m_rectangleStylePanel->ensurePolished();
    const QSize styleSize = styleToolbarSizeHint();
    if (m_rectangleStylePanel->size() != styleSize ||
        m_rectangleStylePanel->minimumSize() != styleSize ||
        m_rectangleStylePanel->maximumSize() != styleSize) {
        m_rectangleStylePanel->setFixedSize(styleSize);
    }
    // The root layout owns both row geometry and the palette extent.  Re-run
    // that single path after an active editor changes size so no stale row
    // position can leak into placement snapshots.
    updateToolbarGeometry();
}

void ScreenshotToolPalette::markLayoutDirty(bool rowOrderChanged) {
    m_layoutDirty = true;
    m_rowOrderDirty = m_rowOrderDirty || rowOrderChanged;
}

void ScreenshotToolPalette::ensureLayoutApplied() const {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.ensure_layout_applied");
    if (!m_layoutDirty || m_scaleCommitActive) {
        return;
    }

    auto* self = const_cast<ScreenshotToolPalette*>(this);
    self->m_layoutDirty = false;
    if (self->m_rootLayout == nullptr || self->m_mainPanel == nullptr) {
        return;
    }

    self->commitLayout();
    self->m_layoutResult.paletteSize = self->size();
    self->m_layoutResult.contentSize = self->contentSizeForVisibleRows();
    self->m_layoutResult.contentOffset = self->contentOffset();
    self->m_layoutResult.fullContentRect = QRect(QPoint(0, 0), self->fullContentSize());
    self->m_layoutResult.mainToolbarContentRect = self->panelContentRect(self->m_mainPanel);
    QRect cachedOccupied = self->m_layoutResult.mainToolbarContentRect;
    if (self->m_actionToolbarTargetVisible) {
        cachedOccupied = cachedOccupied.united(self->panelContentRect(self->m_selectActionPanel));
    }
    if (self->m_styleToolbarTargetVisible) {
        cachedOccupied = cachedOccupied.united(self->panelContentRect(self->m_rectangleStylePanel));
    }
    if (self->m_recordExportSettingsVisible) {
        cachedOccupied =
            cachedOccupied.united(self->panelContentRect(self->m_recordExportSettingsPanel));
    }
    if (self->m_recordTrimPanel)
        cachedOccupied = cachedOccupied.united(self->panelContentRect(self->m_recordTrimPanel));
    self->m_layoutResult.occupiedContentRect = cachedOccupied;
    SNOW_SHOT_TOOLBAR_PERF_COUNTER("layout.commit");
#if defined(SNOW_SHOT_TEST_HOOKS)
    ++self->m_layoutCommitCount;
#endif
}

void ScreenshotToolPalette::commitLayout() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.layout_commit");
    if (m_rootLayout == nullptr || m_mainPanel == nullptr) {
        return;
    }

    // Size hints are consumed synchronously by the placement code.  Activate
    // every row layout before reading them; otherwise a visibility/material-
    // ization change can leave the first committed frame with the previous
    // (usually much smaller) nested-layout extent.
    const auto activateLayout = [](QWidget* widget) {
        if (widget == nullptr) {
            return;
        }
        widget->ensurePolished();
        if (QLayout* layout = widget->layout()) {
            layout->activate();
        }
    };

    activateLayout(m_mainPanel);
    const QSize mainSize = m_mainPanel->sizeHint();
    if (m_mainPanel->size() != mainSize || m_mainPanel->minimumSize() != mainSize ||
        m_mainPanel->maximumSize() != mainSize) {
        m_mainPanel->setFixedSize(mainSize);
    }
    if (m_selectActionPanel != nullptr) {
        activateLayout(m_selectActionPanel);
        const QSize actionSize = m_selectActionPanel->sizeHint();
        if (m_selectActionPanel->size() != actionSize ||
            m_selectActionPanel->minimumSize() != actionSize ||
            m_selectActionPanel->maximumSize() != actionSize) {
            m_selectActionPanel->setFixedSize(actionSize);
        }
    }
    if (m_rectangleStylePanel != nullptr) {
        activateLayout(m_rectangleStylePanel);
        const QSize styleSize = styleToolbarSizeHint();
        if (m_rectangleStylePanel->size() != styleSize ||
            m_rectangleStylePanel->minimumSize() != styleSize ||
            m_rectangleStylePanel->maximumSize() != styleSize) {
            m_rectangleStylePanel->setFixedSize(styleSize);
        }
    }
    if (m_recordExportSettingsPanel != nullptr) {
        activateLayout(m_recordExportSettingsPanel);
        const QSize exportSettingsSize = m_recordExportSettingsPanel->sizeHint();
        if (m_recordExportSettingsPanel->size() != exportSettingsSize ||
            m_recordExportSettingsPanel->minimumSize() != exportSettingsSize ||
            m_recordExportSettingsPanel->maximumSize() != exportSettingsSize) {
            m_recordExportSettingsPanel->setFixedSize(exportSettingsSize);
        }
    }
    const QSize contentSize = contentSizeForVisibleRows();
    const QSize paletteSize = contentSize + QSize(m_shadowMargins.left() + m_shadowMargins.right(),
                                                  m_shadowMargins.top() + m_shadowMargins.bottom());
    if (m_rootLayout->contentsMargins() != m_shadowMargins) {
        m_rootLayout->setContentsMargins(m_shadowMargins.left(), m_shadowMargins.top(),
                                         m_shadowMargins.right(), m_shadowMargins.bottom());
    }
    const int rowSpacing = scaledMetric(TOOLBAR_ROW_SPACING);
    if (m_rootLayout->spacing() != rowSpacing) {
        m_rootLayout->setSpacing(rowSpacing);
    }
    if (size() != paletteSize || minimumSize() != paletteSize || maximumSize() != paletteSize) {
        setFixedSize(paletteSize);
    }
    updateToolbarRowGeometry(m_styleToolbarTargetVisible);
    // Always activate after visibility/order changes.  This is the synchronous
    // boundary used by placement callers and prevents first-show geometry from
    // observing a pre-layout child size.
    if (layout() != nullptr) {
        layout()->activate();
    }
    // A row can be resized by the palette's fixed-size commit after its own
    // metrics were applied. Reapply the child layout geometry at this
    // synchronous boundary so callers never observe the previous row extent.
    const auto activateRowLayout = [](QWidget* row) {
        if (row == nullptr || row->layout() == nullptr) {
            return;
        }
        row->layout()->setGeometry(row->contentsRect());
        row->layout()->activate();
    };
    activateRowLayout(m_mainPanel);
    activateRowLayout(m_selectActionPanel);
    activateRowLayout(m_rectangleStylePanel);
    activateRowLayout(m_recordExportSettingsPanel);
}

QSize ScreenshotToolPalette::styleToolbarSizeHint() {
    if (m_rectangleStylePanel == nullptr || m_rectangleStyleLayout == nullptr) {
        return {};
    }

    QSize controlsSize;
    if (m_activeStyleControlsWidget != nullptr) {
        if (m_activeStyleControlsWidget->layout() != nullptr) {
            m_activeStyleControlsWidget->layout()->activate();
            controlsSize = m_activeStyleControlsWidget->layout()->sizeHint();
        } else {
            controlsSize = m_activeStyleControlsWidget->sizeHint();
        }
    }

    const QMargins margins = m_rectangleStyleLayout->contentsMargins();
    // Some rows contain only a mode selector, whose natural radio height is shorter
    // than the standard style control. Keep the panel's content row at least as
    // tall as that shared control while allowing genuinely taller editors to fit.
    controlsSize.setHeight(std::max(controlsSize.height(), scaledMetric(STYLE_BUTTON_SIZE)));
    const QSize intrinsicSize =
        controlsSize + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
    return intrinsicSize;
}

QSize ScreenshotToolPalette::maximumSecondaryToolbarSizeHint() const {
    if (m_rectangleStylePanel == nullptr || m_rectangleStyleLayout == nullptr) {
        return {};
    }

    QSize controlsSize;
    const QWidget* controlGroups[] = {
        m_rectangleStyleControlsWidget,      m_speechBubbleStyleControlsWidget,
        m_arrowStyleControlsWidget,          m_distanceStyleControlsWidget,
        m_angleStyleControlsWidget,          m_magnifierStyleControlsWidget,
        m_bracketStyleControlsWidget,        m_highlightStyleControlsWidget,
        m_brushHighlightStyleControlsWidget, m_spotlightStyleControlsWidget,
        m_textStyleControlsWidget,           m_sequenceNumberStyleControlsWidget,
        m_watermarkStyleControlsWidget,
    };
    for (const QWidget* group : controlGroups) {
        if (group == nullptr) {
            continue;
        }

        if (group->layout() != nullptr) {
            group->layout()->activate();
        }
        controlsSize = controlsSize.expandedTo(group->sizeHint());
    }

    const QMargins margins = m_rectangleStyleLayout->contentsMargins();
    QSize result =
        controlsSize + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
    if (m_recordExportSettingsPanel != nullptr) {
        result = result.expandedTo(m_recordExportSettingsPanel->sizeHint());
    }
    return result;
}

int ScreenshotToolPalette::scaledMetric(int value) const {
    if (value <= 0) {
        return 0;
    }
    return adqt::widgets::scaleControlMetric(value, m_physicalScale);
}

qreal ScreenshotToolPalette::scaledMetric(qreal value) const {
    return value * m_physicalScale;
}

QMargins ScreenshotToolPalette::scaledMargins(int left, int top, int right, int bottom) const {
    return QMargins(scaledMetric(left), scaledMetric(top), scaledMetric(right),
                    scaledMetric(bottom));
}

QMargins ScreenshotToolPalette::scaledPanelMargins(int horizontalMargin, int verticalMargin,
                                                   int baseContentHeight) const {
    const int horizontal = scaledMetric(horizontalMargin);
    const int contentHeight = scaledMetric(baseContentHeight);
    const int totalHeight = scaledMetric(baseContentHeight + verticalMargin * 2);
    const int verticalSpace = std::max(0, totalHeight - contentHeight);
    // Qt rounds the offset of shorter children down. Put an odd padding pixel
    // above the row so those two rounding decisions do not accumulate upward.
    const int top = (verticalSpace + 1) / 2;
    const int bottom = verticalSpace - top;
    // Round the pair of margins together so it cannot add an extra logical
    // pixel to an otherwise cumulatively rounded row at fractional scales.
    const int right = scaledMetric(horizontalMargin * 2) - horizontal;
    return QMargins(horizontal, top, right, bottom);
}

void ScreenshotToolPalette::addMainToolbarSpacing(int baseSpacing) {
    if (m_mainPanel != nullptr) {
        m_mainPanel->addSpacing(baseSpacing);
    }
}

void ScreenshotToolPalette::addMainToolbarSeparator() {
    if (m_mainPanel != nullptr) {
        m_mainPanel->addSeparator();
    }
}

QSpacerItem* ScreenshotToolPalette::addStyleToolbarSpacing(QBoxLayout* layout, int baseSpacing) {
    if (layout == nullptr) {
        return nullptr;
    }

    auto* spacer =
        new QSpacerItem(scaledMetric(baseSpacing), 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    layout->addSpacerItem(spacer);
    m_styleSpacingItems.push_back(SpacingItem{spacer, layout->parentWidget(), baseSpacing});
    return spacer;
}

QSpacerItem* ScreenshotToolPalette::insertStyleToolbarSpacing(QBoxLayout* layout, int index,
                                                              int baseSpacing) {
    if (layout == nullptr) {
        return nullptr;
    }

    auto* spacer =
        new QSpacerItem(scaledMetric(baseSpacing), 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    layout->insertSpacerItem(index, spacer);
    m_styleSpacingItems.push_back(SpacingItem{spacer, layout->parentWidget(), baseSpacing});
    return spacer;
}

void ScreenshotToolPalette::setStyleToolbarSpacingVisible(QSpacerItem* spacer, bool visible) {
    if (spacer == nullptr) {
        return;
    }

    for (SpacingItem& item : m_styleSpacingItems) {
        if (item.item != spacer) {
            continue;
        }

        item.visible = visible;
        spacer->changeSize(visible ? scaledMetric(item.baseSpacing) : 0, 0, QSizePolicy::Fixed,
                           QSizePolicy::Minimum);
        if (m_rectangleStyleControlsWidget != nullptr) {
            if (QLayout* layout = m_rectangleStyleControlsWidget->layout()) {
                layout->invalidate();
            }
            m_rectangleStyleControlsWidget->updateGeometry();
        }
        return;
    }
}

QFrame* ScreenshotToolPalette::createStyleToolbarSeparator(QWidget* parent) {
    auto* separator = new QFrame(parent);
    separator->setFrameShape(QFrame::NoFrame);
    separator->setFixedSize(scaledMetric(TOOLBAR_SEPARATOR_WIDTH),
                            scaledMetric(TOOLBAR_SEPARATOR_HEIGHT));
    stampScreenshotToolbarReferenceWidth(separator, TOOLBAR_SEPARATOR_WIDTH);
    separator->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    separator->setStyleSheet(ScreenshotToolbarPanel::separatorStyleSheet());
    m_styleSeparatorFrames.push_back(separator);
    return separator;
}

void ScreenshotToolPalette::updatePanelMetrics(QFrame* panel) {
    if (auto* toolbarPanel = dynamic_cast<ScreenshotToolbarPanel*>(panel)) {
        toolbarPanel->setPanelScale(m_physicalScale);
    }
}

void ScreenshotToolPalette::applyScaledToolbarMetrics() {
    if (m_recordSettingsButton != nullptr) {
        m_recordSettingsButton->setFixedHeight(scaledMetric(STYLE_BUTTON_SIZE));
    }
    if (auto* participant =
            dynamic_cast<adqt::widgets::AdControlScaleParticipant*>(m_recordTrimPanel.data()))
        participant->commitControlScale(adqt::widgets::controlScaleContextFor(this));
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.apply_scaled_toolbar_metrics");
    m_shadowMargins = scaledMargins(m_baseShadowMargins.left(), m_baseShadowMargins.top(),
                                    m_baseShadowMargins.right(), m_baseShadowMargins.bottom());

    const auto configureGroupTriggers = [this](const auto& groups) {
        for (const auto& group : groups) {
            if (group.ownsTrigger) {
                configureScreenshotToolPaletteBaseButton(group.trigger, nullptr,
                                                         actionButtonMetrics(m_physicalScale));
            }
        }
    };
    configureGroupTriggers(m_drawingToolGroups);
    configureGroupTriggers(m_actionToolGroups);

    applyStyleMetricsForScope(m_activeStyleControlsWidget);

    if (m_selectActionPanel != nullptr) {
        const auto metrics = actionButtonMetrics(m_physicalScale);
        for (adqt::widgets::AdButton* button :
             m_selectActionPanel->findChildren<adqt::widgets::AdButton*>()) {
            if (button != nullptr && button != m_scrollingAutoScrollIntervalEditor &&
                button != m_layoutSpacingEditor && button != m_backgroundOpacityEditor) {
                configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
            }
        }
        for (adqt::widgets::AdSelect* select :
             {m_textFormattingSelect, m_textPunctuationSelect, m_textRecognitionModelSelect,
              m_textTargetLanguageSelect, m_textTranslationServiceSelect, m_drawTemplateSelect}) {
            ScreenshotToolPaletteSelectEditor editor{select, TEXT_TRANSFORM_SELECT_WIDTH};
            configureScreenshotToolPaletteSelectEditor(editor, metrics);
        }
        ScreenshotToolPaletteSelectEditor recognitionModelEditor{m_recognitionModelSelect,
                                                                 RECOGNITION_MODEL_SELECT_WIDTH};
        configureScreenshotToolPaletteSelectEditor(recognitionModelEditor, metrics);
        for (adqt::widgets::AdButton* button :
             {m_scrollingVerticalButton, m_scrollingHorizontalButton,
              m_scrollingMoveHorizontalButton, m_scrollingMoveVerticalButton, m_addRegionButton,
              m_subtractRegionButton}) {
            configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
        }
        if (auto* regionTypes = m_selectActionPanel->findChild<adqt::widgets::AdRadioButtonGroup*>(
                QStringLiteral("screenshotMoveRegionTypeButtonGroup"))) {
            configureScreenshotToolPaletteStyleRadioButtonGroup(regionTypes, metrics, true);
            const QSignalBlocker blocker(regionTypes);
            regionTypes->setCheckedId(int(m_screenshotRegionType));
        }
        if (auto* units = m_selectionDisplayUnitGroup.data()) {
            configureScreenshotToolPaletteStyleRadioButtonGroup(units, metrics, true);
            const QSignalBlocker blocker(units);
            units->setCheckedId(int(m_selectionDisplayUnit));
        }
        if (m_scrollingRecognitionControls != nullptr &&
            m_scrollingRecognitionControls->layout() != nullptr) {
            m_scrollingRecognitionControls->layout()->setSpacing(0);
        }
        ScreenshotToolPaletteSliderEditor opacityEditor;
        opacityEditor.icon = m_selectionOpacityIcon;
        opacityEditor.slider = m_selectionOpacitySlider;
        opacityEditor.iconRef = custom_outlined_icons::Opacity();
        opacityEditor.baseIconSize = STYLE_ICON_SIZE;
        opacityEditor.baseSliderWidth = COMPACT_SLIDER_WIDTH;
        configureScreenshotToolPaletteSliderEditor(opacityEditor, metrics);
        updateSelectionOpacityIcon();
    }

    if (m_rectangleStyleLayout != nullptr) {
        m_rectangleStyleLayout->setContentsMargins(scaledPanelMargins(
            STYLE_PANEL_HORIZONTAL_MARGIN, STYLE_PANEL_VERTICAL_MARGIN, STYLE_BUTTON_SIZE));
        m_rectangleStyleLayout->setSpacing(0);
        m_rectangleStyleLayout->invalidate();
    }
    if (m_selectActionLayout != nullptr) {
        m_selectActionLayout->setContentsMargins(
            scaledPanelMargins(TOOLBAR_PANEL_HORIZONTAL_MARGIN, TOOLBAR_PANEL_VERTICAL_MARGIN,
                               screenshot_action_toolbar::ControlSize));
        m_selectActionLayout->setSpacing(0);
        m_selectActionLayout->invalidate();
    }
    if (m_recordExportSettingsLayout != nullptr) {
        m_recordExportSettingsLayout->setContentsMargins(scaledPanelMargins(
            STYLE_PANEL_HORIZONTAL_MARGIN, STYLE_PANEL_VERTICAL_MARGIN, STYLE_BUTTON_SIZE));
        m_recordExportSettingsLayout->setSpacing(scaledMetric(STYLE_ITEM_SPACING));
        m_recordExportSettingsLayout->invalidate();
    }
    for (adqt::widgets::AdColorPicker* picker :
         {m_recordMouseTrailColorPicker, m_recordMouseClickColorPicker}) {
        if (picker != nullptr) {
            snow_shot::presentation::refreshScreenshotToolPaletteColorPickerMetrics(
                picker, styleButtonMetrics(m_physicalScale));
        }
    }
    for (auto* presets :
         {m_recordMouseTrailColorPresets.get(), m_recordMouseClickColorPresets.get()}) {
        if (presets != nullptr) {
            // Presets are owned by the persistent recording settings row.
            presets->refreshMetrics(styleButtonMetrics(m_physicalScale));
        }
    }
    refreshRecordingMouseEffectIcons();
    if (m_recordCursorButton != nullptr) {
        configureScreenshotToolPaletteStyleButton(m_recordCursorButton, nullptr,
                                                  styleButtonMetrics(m_physicalScale));
    }
    if (m_recordKeyboardButton != nullptr) {
        configureScreenshotToolPaletteStyleButton(m_recordKeyboardButton, nullptr,
                                                  styleButtonMetrics(m_physicalScale));
        m_recordKeyboardButton->setFocusPolicy(Qt::StrongFocus);
    }
    refreshRecordingKeyboardOptions();
    if (m_recordPostProcessingButton != nullptr) {
        configureScreenshotToolPaletteStyleButton(m_recordPostProcessingButton, nullptr,
                                                  styleButtonMetrics(m_physicalScale));
    }
    if (m_recordFollowMouseButton) {
        configureScreenshotToolPaletteStyleButton(m_recordFollowMouseButton, nullptr,
                                                  styleButtonMetrics(m_physicalScale));
        m_recordFollowMouseButton->setFocusPolicy(Qt::StrongFocus);
    }
    refreshRecordingFollowMouseOptions();
    if (m_recordWebcamButton) {
        configureScreenshotToolPaletteStyleButton(m_recordWebcamButton, nullptr,
                                                  styleButtonMetrics(m_physicalScale));
        m_recordWebcamButton->setFocusPolicy(Qt::StrongFocus);
    }
    refreshRecordingWebcamOptions();
    refreshRecordingPostProcessingOptions();
    if (m_recordPreferencesButton != nullptr) {
        configureScreenshotToolPaletteStyleButton(m_recordPreferencesButton,
                                                  "Screen recording settings",
                                                  styleButtonMetrics(m_physicalScale));
    }
    if (m_backgroundOpacityEditor) {
        configureScreenshotToolPaletteScrollingIntervalEditor(m_backgroundOpacityEditor,
                                                              actionButtonMetrics(m_physicalScale));
    }
    if (m_layoutSpacingEditor) {
        configureScreenshotToolPaletteScrollingIntervalEditor(m_layoutSpacingEditor,
                                                              actionButtonMetrics(m_physicalScale));
    }
    if (m_scrollingAutoScrollIntervalEditor != nullptr) {
        configureScreenshotToolPaletteScrollingIntervalEditor(m_scrollingAutoScrollIntervalEditor,
                                                              actionButtonMetrics(m_physicalScale));
    }
    updateScrollingCaptureInterfaceMetrics();
    if (m_recordDelayButton != nullptr) {
        configureScreenshotToolPaletteRecordingDelayEditor(m_recordDelayButton,
                                                           styleButtonMetrics(m_physicalScale));
        // Text-style buttons keep a font-derived height; pin it again after
        // the shared metrics pass so the export row stays single-height.
        m_recordDelayButton->setFixedHeight(scaledMetric(STYLE_BUTTON_SIZE));
    }

    for (QFrame* separator : std::as_const(m_styleSeparatorFrames)) {
        const bool selectionSeparator = separator != nullptr && m_selectActionPanel != nullptr &&
                                        (separator->parentWidget() == m_selectActionPanel ||
                                         m_selectActionPanel->isAncestorOf(separator));
        const bool exportSettingsSeparator =
            separator != nullptr && m_recordExportSettingsPanel != nullptr &&
            separator->parentWidget() == m_recordExportSettingsPanel;
        if (selectionSeparator || exportSettingsSeparator) {
            separator->setFixedSize(scaledMetric(TOOLBAR_SEPARATOR_WIDTH),
                                    scaledMetric(TOOLBAR_SEPARATOR_HEIGHT));
        }
    }
    for (const SpacingItem& item : std::as_const(m_styleSpacingItems)) {
        const bool selectionSpacing =
            item.owner != nullptr && m_selectActionPanel != nullptr &&
            (item.owner == m_selectActionPanel || m_selectActionPanel->isAncestorOf(item.owner));
        const bool exportSettingsSpacing =
            item.owner != nullptr && item.owner == m_recordExportSettingsPanel;
        if (item.item != nullptr && (selectionSpacing || exportSettingsSpacing)) {
            item.item->changeSize(item.visible ? scaledMetric(item.baseSpacing) : 0, 0,
                                  QSizePolicy::Fixed, QSizePolicy::Minimum);
        }
    }
    applyCumulativeStyleLayoutMetrics(m_scrollingRecognitionControls);
    applyCumulativeStyleLayoutMetrics(m_selectActionPanel);

    for (QFrame* panel : m_panelFrames) {
        updatePanelMetrics(panel);
    }

    updateRecordingControlMetrics();
    updateToolbarGeometry();
}

void ScreenshotToolPalette::applyStyleMetricsForScope(QWidget* scope) {
    if (scope == nullptr || m_styleMetricRevisions.value(scope) == m_metricProfileRevision) {
        return;
    }

    ScreenshotToolPaletteButtonMetrics metrics = styleButtonMetrics(m_physicalScale);
    metrics.scope = scope;
    if (m_styleControls != nullptr) {
        m_styleControls->refreshToolbarMetrics(metrics);
    }
    for (adqt::widgets::AdRadioButtonGroup* group : m_highlightModeGroups) {
        configureScreenshotToolPaletteStyleRadioButtonGroup(group, metrics);
    }
    for (adqt::widgets::AdRadioButtonGroup* group : m_filterModeGroups) {
        configureScreenshotToolPaletteStyleRadioButtonGroup(group, metrics);
    }
    for (adqt::widgets::AdRadioButtonGroup* group : m_eraserModeGroups) {
        configureScreenshotToolPaletteStyleRadioButtonGroup(group, metrics);
    }

    if (auto* reset = scope->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotResetCanvasButton"))) {
        configureScreenshotToolPaletteStyleButton(reset, nullptr, metrics);
    }

    if (scope == m_filterStyleControlsWidget) {
        refreshFilterEditorMetrics(m_filterEditor);
    }
    if (scope == m_brushFilterStyleControlsWidget) {
        refreshFilterEditorMetrics(m_brushFilterEditor);
    }
    if (scope == m_spotlightStyleControlsWidget) {
        ScreenshotToolPaletteSliderEditor spotlightEditor;
        spotlightEditor.icon = m_spotlightOpacityIcon;
        spotlightEditor.slider = m_spotlightOpacitySlider;
        spotlightEditor.iconRef = custom_outlined_icons::Opacity();
        spotlightEditor.baseIconSize = COMPACT_SLIDER_ICON_SIZE;
        spotlightEditor.baseSliderWidth = COMPACT_SLIDER_WIDTH;
        configureScreenshotToolPaletteSliderEditor(spotlightEditor, metrics);
    }

    for (QFrame* separator : std::as_const(m_styleSeparatorFrames)) {
        if (separator != nullptr && scope->isAncestorOf(separator)) {
            separator->setFixedSize(scaledMetric(TOOLBAR_SEPARATOR_WIDTH),
                                    scaledMetric(TOOLBAR_SEPARATOR_HEIGHT));
        }
    }
    for (const SpacingItem& item : std::as_const(m_styleSpacingItems)) {
        if (item.item != nullptr && item.owner != nullptr &&
            (item.owner == scope || scope->isAncestorOf(item.owner))) {
            item.item->changeSize(item.visible ? scaledMetric(item.baseSpacing) : 0, 0,
                                  QSizePolicy::Fixed, QSizePolicy::Minimum);
        }
    }
    if (QBoxLayout* layout = qobject_cast<QBoxLayout*>(scope->layout())) {
        layout->invalidate();
    }
    applyCumulativeStyleLayoutMetrics(scope);
    m_styleMetricRevisions.insert(scope, m_metricProfileRevision);
}

void ScreenshotToolPalette::initializeStyleLayoutProfiles() {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.initialize_style_layout_profiles");
    for (QBoxLayout* layout : std::as_const(m_styleControlLayouts)) {
        if (layout == nullptr) {
            continue;
        }

        auto existingProfile = std::find_if(
            m_styleLayoutProfiles.begin(), m_styleLayoutProfiles.end(),
            [layout](const StyleLayoutProfile& profile) { return profile.layout == layout; });
        const qsizetype managedItemCount =
            existingProfile == m_styleLayoutProfiles.end()
                ? 0
                : existingProfile->segments.size() + existingProfile->automaticGaps.size();
        if (existingProfile != m_styleLayoutProfiles.end() &&
            static_cast<qsizetype>(layout->count()) == managedItemCount) {
            continue;
        }

        layout->activate();
        const int originalSpacing = existingProfile != m_styleLayoutProfiles.end()
                                        ? existingProfile->referenceAutomaticSpacing
                                        : (layout->spacing() > 0 ? STYLE_ITEM_SPACING : 0);
        const QVector<StyleLayoutSegment> previousSegments =
            existingProfile != m_styleLayoutProfiles.end() ? existingProfile->segments
                                                           : QVector<StyleLayoutSegment>{};
        const QVector<QSpacerItem*> previousAutomaticGaps =
            existingProfile != m_styleLayoutProfiles.end() ? existingProfile->automaticGaps
                                                           : QVector<QSpacerItem*>{};

        QVector<QLayoutItem*> items;
        while (layout->count() > 0) {
            if (QLayoutItem* item = layout->takeAt(0)) {
                if (previousAutomaticGaps.contains(item->spacerItem())) {
                    delete item;
                    continue;
                }
                items.append(item);
            }
        }
        if (existingProfile != m_styleLayoutProfiles.end()) {
            m_styleLayoutProfiles.erase(existingProfile);
        }

        StyleLayoutProfile profile;
        profile.layout = layout;
        profile.owner = layout->parentWidget();
        profile.referenceAutomaticSpacing = originalSpacing;
        profile.segments.reserve(items.size());
        profile.automaticGaps.reserve(std::max<qsizetype>(0, items.size() - 1));
        layout->setSpacing(0);
        for (qsizetype index = 0; index < items.size(); ++index) {
            QLayoutItem* item = items.at(index);
            StyleLayoutSegment segment;
            segment.widget = item->widget();
            segment.spacer = item->spacerItem();

            const auto previousSegment = std::find_if(
                previousSegments.cbegin(), previousSegments.cend(),
                [&segment](const StyleLayoutSegment& candidate) {
                    return (segment.widget != nullptr && candidate.widget == segment.widget) ||
                           (segment.spacer != nullptr && candidate.spacer == segment.spacer);
                });
            if (previousSegment != previousSegments.cend()) {
                segment.referenceWidth = previousSegment->referenceWidth;
            } else if (segment.spacer != nullptr) {
                const auto spacing =
                    std::find_if(m_styleSpacingItems.cbegin(), m_styleSpacingItems.cend(),
                                 [&segment](const SpacingItem& candidate) {
                                     return candidate.item == segment.spacer;
                                 });
                if (spacing != m_styleSpacingItems.cend()) {
                    segment.referenceWidth = spacing->baseSpacing;
                } else if (m_styleControls != nullptr) {
                    segment.referenceWidth = m_styleControls->spacerReferenceWidth(segment.spacer);
                }
            } else if (m_styleSeparatorFrames.contains(qobject_cast<QFrame*>(segment.widget))) {
                segment.referenceWidth = TOOLBAR_SEPARATOR_WIDTH;
            } else if (segment.widget != nullptr) {
                // Reference widths are stamped from the same constants used to size
                // controls.  Never recover them from already-rounded sizeHint values.
                segment.referenceWidth = screenshotToolbarReferenceWidth(segment.widget);
            }
            profile.segments.append(segment);
            layout->addItem(item);

            if (profile.referenceAutomaticSpacing > 0 && index + 1 < items.size()) {
                auto* gap = new QSpacerItem(STYLE_ITEM_SPACING, 0, QSizePolicy::Fixed,
                                            QSizePolicy::Minimum);
                layout->addSpacerItem(gap);
                profile.automaticGaps.append(gap);
            }
        }
        m_styleLayoutProfiles.append(std::move(profile));
    }
}
void ScreenshotToolPalette::applyCumulativeStyleLayoutMetrics(QWidget* scope) {
    if (scope == nullptr) {
        return;
    }

    for (StyleLayoutProfile& profile : m_styleLayoutProfiles) {
        if (profile.layout == nullptr || profile.owner != scope) {
            continue;
        }

        QVector<bool> activeSegments;
        activeSegments.reserve(profile.segments.size());
        for (const StyleLayoutSegment& segment : std::as_const(profile.segments)) {
            bool active = segment.widget == nullptr || !segment.widget->isHidden();
            if (segment.spacer != nullptr) {
                const auto spacing =
                    std::find_if(m_styleSpacingItems.cbegin(), m_styleSpacingItems.cend(),
                                 [&segment](const SpacingItem& candidate) {
                                     return candidate.item == segment.spacer;
                                 });
                active = spacing == m_styleSpacingItems.cend() || spacing->visible;
            }
            activeSegments.append(active && segment.referenceWidth > 0);
        }

        QVector<int> referenceWidths;
        referenceWidths.reserve(profile.segments.size() + profile.automaticGaps.size());
        bool hasActiveWidget = false;
        for (qsizetype index = 0; index < profile.segments.size(); ++index) {
            referenceWidths.append(
                activeSegments.at(index) ? profile.segments.at(index).referenceWidth : 0);
            hasActiveWidget = hasActiveWidget || (activeSegments.at(index) &&
                                                  profile.segments.at(index).widget != nullptr);
            if (index < profile.automaticGaps.size()) {
                const StyleLayoutSegment& next = profile.segments.at(index + 1);
                const bool nextIsActiveWidget =
                    activeSegments.at(index + 1) && next.widget != nullptr;
                referenceWidths.append(
                    hasActiveWidget && nextIsActiveWidget ? profile.referenceAutomaticSpacing : 0);
            }
        }

        const int activeReferenceWidth =
            std::accumulate(referenceWidths.cbegin(), referenceWidths.cend(), 0);
        const int targetWidth =
            qMax(0, qRound(std::max(0, activeReferenceWidth) * m_physicalScale));
        const QVector<int> edges =
            adqt::widgets::scaleCumulativeWidths(referenceWidths, m_physicalScale, targetWidth);
        QVector<int> widths;
        for (qsizetype i = 1; i < edges.size(); ++i)
            widths.append(edges.at(i) - edges.at(i - 1));
        qsizetype separatorIndex = 0;
        for (qsizetype i = 0; i < profile.segments.size(); ++i) {
            const auto& segment = profile.segments.at(i);
            if (activeSegments.at(i) && segment.widget &&
                m_styleSeparatorFrames.contains(qobject_cast<QFrame*>(segment.widget)) &&
                widths.at(separatorIndex) == 0) {
                // A visible separator must remain at least one logical pixel wide.
                // Borrow that pixel from the nearest nonempty segment so the
                // container's cumulative extent remains unchanged.
                for (qsizetype distance = 1; distance < widths.size(); ++distance) {
                    const qsizetype before = separatorIndex - distance;
                    const qsizetype after = separatorIndex + distance;
                    const qsizetype donor =
                        before >= 0 && widths.at(before) > 1
                            ? before
                            : (after < widths.size() && widths.at(after) > 1 ? after : -1);
                    if (donor >= 0) {
                        --widths[donor];
                        ++widths[separatorIndex];
                        break;
                    }
                }
            }
            separatorIndex += i < profile.automaticGaps.size() ? 2 : 1;
        }
        qsizetype edgeIndex = 0;
        for (qsizetype index = 0; index < profile.segments.size(); ++index) {
            const int activeWidth = widths.at(edgeIndex);
            StyleLayoutSegment& segment = profile.segments[index];
            if (segment.widget != nullptr) {
                const int standaloneWidth =
                    qMax(1, qRound(segment.referenceWidth * m_physicalScale));
                const bool isSeparator =
                    m_styleSeparatorFrames.contains(qobject_cast<QFrame*>(segment.widget));
                segment.widget->setFixedWidth(
                    activeSegments.at(index) ? (isSeparator ? qMax(1, activeWidth) : activeWidth)
                                             : standaloneWidth);
            } else if (segment.spacer != nullptr) {
                segment.spacer->changeSize(activeWidth, 0, QSizePolicy::Fixed,
                                           QSizePolicy::Minimum);
            }
            ++edgeIndex;

            if (index < profile.automaticGaps.size()) {
                const int gapWidth = widths.at(edgeIndex);
                profile.automaticGaps.at(index)->changeSize(gapWidth, 0, QSizePolicy::Fixed,
                                                            QSizePolicy::Minimum);
                ++edgeIndex;
            }
        }
        profile.layout->invalidate();
        return;
    }
}

void ScreenshotToolPalette::installWheelFilters(QObject* receiver, QWidget* scope) {
    auto* widget = qobject_cast<QWidget*>(receiver);
    if (widget == nullptr) {
        return;
    }

    const auto installRecursive = [&](auto&& self, QWidget* current) -> void {
        if (current == nullptr) {
            return;
        }

        if (current != widget) {
            current->installEventFilter(receiver);
        }

        const QList<QWidget*> childWidgets =
            current->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* child : childWidgets) {
            self(self, child);
        }
    };

    installRecursive(installRecursive, scope != nullptr ? scope : this);
}

void ScreenshotToolPalette::resetAngleWheelInput() {
    m_angleWheelSteps.reset();
}

bool ScreenshotToolPalette::handleToolbarWheel(QWheelEvent* event, const QWidget* receiver) {
    if (receiver != nullptr && receiver->window() != window())
        return false;
    if (event != nullptr && (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd))
        m_angleWheelSteps.reset();
    const int deltaY = wheelVerticalDelta(event);
    if (deltaY == 0) {
        return false;
    }
    const int direction = deltaY > 0 ? 1 : -1;
    const QWidget* toolbarWindow = window();
    // Qt has already mapped delivered events into their receiver's coordinate space.
    // Stay within the window so fractional positions and mixed display scales are preserved.
    const ScreenshotToolPaletteWheelPosition position{
        *toolbarWindow, receiver != nullptr
                            ? receiver->mapTo(toolbarWindow, event->position())
                            : toolbarWindow->mapFromGlobal(event->globalPosition())};
    if (position.isOver(m_backgroundOpacityEditor) && m_backgroundOpacityEditor->isEnabled()) {
        const int opacityDelta = direction * 10;
        const int percent = std::clamp(m_backgroundOpacityPercent + opacityDelta, 0, 100);
        if (percent != m_backgroundOpacityPercent) {
            setSelectionBackgroundOpacityState(percent, m_backgroundOpacityAvailable);
        }
        emit selectionBackgroundOpacityWheelAdjusted(opacityDelta);
        event->accept();
        return true;
    }
    if (position.isOver(m_layoutSpacingEditor) && m_layoutSpacingEditor->isEnabled()) {
        auto options = m_layoutCompaction;
        options.spacing = std::clamp(options.spacing + direction * 5, 0,
                                     ScreenshotLayoutCompaction::maximumSpacing);
        if (options != m_layoutCompaction) {
            setLayoutCompactionState(options, m_layoutCompactionAvailable,
                                     m_layoutCompactionCanvasUsesPoints);
            emit layoutCompactionChanged(options.enabled, options.spacing);
        }
        event->accept();
        return true;
    }
    if (position.isOver(m_scrollingAutoScrollIntervalEditor) &&
        m_scrollingAutoScrollIntervalEditor->isEnabled()) {
        const int previous = m_scrollingAutoScrollIntervalMs;
        setScrollingAutoScrollIntervalMs(previous + direction * 10);
        if (previous != m_scrollingAutoScrollIntervalMs) {
            emit scrollingAutoScrollIntervalMsChanged(m_scrollingAutoScrollIntervalMs);
        }
        event->accept();
        return true;
    }
    // The delay editor lives on the export settings sub-toolbar, which is
    // available regardless of the active tool, so it is hit-tested before the
    // style/action toolbar visibility gate below.
    if (position.isOver(m_recordDelayButton) && m_recordDelayButton->isEnabled()) {
        if (stepRecordingStartDelay(direction)) {
            event->accept();
            return true;
        }
        return false;
    }
    if (!m_styleToolbarTargetVisible && !m_actionToolbarTargetVisible) {
        return false;
    }

    const auto source = m_styleControls->styleState().m_styleSource;
    const bool angleTarget =
        m_activeTool == Tool::Angle || source == SnowCanvasStyleToolbarSource::SelectedAngle;
    const auto modifiers = event->modifiers();
    if (m_styleControls->handleSymbolSizeWheel(position, direction)) {
        event->accept();
        return true;
    }
    if (angleTarget && m_styleControls->handleAngleStrokeWidthWheel(position, direction)) {
        m_angleWheelSteps.reset();
        event->accept();
        return true;
    }
    if (angleTarget && (modifiers == Qt::NoModifier || modifiers == Qt::ShiftModifier)) {
        const int steps = m_angleWheelSteps.consume(*event);
        if (steps != 0)
            emit angleValueAdjustmentRequested(steps, modifiers == Qt::ShiftModifier);
        event->accept();
        return true;
    }
    m_angleWheelSteps.reset();
    if (angleTarget)
        return false;

    if (m_activeTool == Tool::Select) {
        if (!stepSelectionOpacity(direction)) {
            return false;
        }
        event->accept();
        return true;
    }
    if (m_activeTool == Tool::Move) {
        return false;
    }
    if (m_activeTool == Tool::Magnifier ||
        source == SnowCanvasStyleToolbarSource::SelectedMagnifier) {
        if (!m_styleControls->handleMagnifierWheel(position, direction))
            return false;
        event->accept();
        return true;
    }
    if (m_activeTool == Tool::Spotlight) {
        if (m_styleControls->handleCornerRadiusWheel(position, direction)) {
            event->accept();
            return true;
        }
        if (!position.isOver(m_spotlightOpacitySlider) || !m_spotlightOpacitySlider->isEnabled()) {
            return false;
        }
        static_cast<void>(stepSpotlightOpacity(direction));
        event->accept();
        return true;
    }
    if (m_activeTool == Tool::RectangleFilter || m_activeTool == Tool::AutoFilter) {
        if (!stepFilterIntensity(direction)) {
            return false;
        }
        event->accept();
        return true;
    }
    if (m_activeTool == Tool::BrushEraser) {
        static_cast<void>(stepBrushEraserStrokeWidth(direction));
        event->accept();
        return true;
    }
    if (m_activeTool == Tool::BrushFilter) {
        static_cast<void>(stepBrushFilterStrokeWidth(direction));
        event->accept();
        return true;
    }
    if (m_watermarkStyleControlsWidget != nullptr && m_watermarkStyleControlsWidget->isVisible()) {
        if (m_styleControls->handleWatermarkWheel(position, direction)) {
            event->accept();
            return true;
        }
        return false;
    }
    if (m_textStyleControlsWidget != nullptr && m_textStyleControlsWidget->isVisible()) {
        if (m_styleControls->handleTextCornerRadiusWheel(position, direction) ||
            m_styleControls->handleTextStrokeWidthWheel(position, direction) ||
            m_styleControls->stepTextFontSize(direction)) {
            event->accept();
            return true;
        }
        return false;
    }
    if (m_sequenceNumberStyleControlsWidget != nullptr &&
        m_sequenceNumberStyleControlsWidget->isVisible()) {
        if (m_styleControls->handleSequenceNumberWheel(position, direction)) {
            event->accept();
            return true;
        }
        return false;
    }
    if (m_styleControls->handleDistanceWheel(position, direction)) {
        event->accept();
        return true;
    }
    if (m_styleControls->handleArrowOutlineWidthWheel(position, direction) ||
        m_styleControls->handleArrowRatioWheel(position, direction)) {
        event->accept();
        return true;
    }
    if (m_styleControls->handleCornerRadiusWheel(position, direction)) {
        event->accept();
        return true;
    }

    if (!stepStrokeWidth(direction)) {
        return false;
    }

    event->accept();
    return true;
}

void ScreenshotToolPalette::finishScrollingSelectionMove() {
    if (!m_scrollingMoveButton)
        return;
    const auto button = m_scrollingMoveButton;
    m_scrollingMoveButton.clear();
    button->setDown(false);
    if (QWidget::mouseGrabber() == button)
        button->releaseMouse();
    emit scrollingSelectionMoveFinished();
}

bool ScreenshotToolPalette::eventFilter(QObject* watched, QEvent* event) {
    if (event && (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride)) {
        const auto* widget = qobject_cast<QWidget*>(watched);
        adqt::widgets::AdPopover* visiblePopoverToDismiss = nullptr;
        for (auto* popover :
             {m_recordKeyboardPopover, m_recordFollowMousePopover, m_recordWebcamPopover}) {
            if (!popover) {
                continue;
            }
            const auto* content = popover->contentWidget();
            const bool inOptions =
                content && widget && (content == widget || content->isAncestorOf(widget));
            auto* source = popover->sourceWidget();
            auto* key = static_cast<QKeyEvent*>(event);
            const bool sourceDown =
                watched == source && key->key() == Qt::Key_Down &&
                (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::AltModifier);
            const bool escape = key->key() == Qt::Key_Escape;
            const bool dismissThisPopover =
                escape && (inOptions || (popover->isVisible() && watched == source));
            if (escape && popover->isVisible()) {
                visiblePopoverToDismiss = popover;
            }
            if (event->type() == QEvent::ShortcutOverride) {
                if (sourceDown || dismissThisPopover || inOptions) {
                    if (escape && inOptions && source) {
                        // The popup host can close and release the options before the key press
                        // reaches this filter. Save the trigger while the options still exist.
                        QMetaObject::invokeMethod(
                            source,
                            [source, popup = QPointer(popover)] {
                                if (popup && !popup->isVisible() && source->isVisible() &&
                                    source->isEnabled() && !source->hasFocus()) {
                                    source->window()->activateWindow();
                                    source->setFocus(Qt::OtherFocusReason);
                                }
                            },
                            Qt::QueuedConnection);
                    }
                    key->accept();
                    return true;
                }
            } else if (dismissThisPopover) {
                popover->hide();
                if (inOptions) {
                    source->window()->activateWindow();
                    source->setFocus(Qt::OtherFocusReason);
                }
                key->accept();
                return true;
            } else if (sourceDown && popover->isEnabled()) {
                // Keyboard editing can continue with the pointer outside the popover.
                popover->show();
                auto* surface = popover->surfaceWidget();
                if (const auto* options = popover->contentWidget();
                    options && surface && surface->isVisible()) {
                    auto* focusTarget =
                        options->findChild<QAbstractButton*>(Qt::FindDirectChildrenOnly);
                    if (popover == m_recordWebcamPopover && m_recordWebcamCircleRadio &&
                        m_recordWebcamCircleRadio->isChecked()) {
                        focusTarget = m_recordWebcamCircleRadio;
                    }
                    if (focusTarget) {
                        surface->activateWindow();
                        focusTarget->setFocus(Qt::OtherFocusReason);
                    }
                }
                key->accept();
                return true;
            }
        }
        if (visiblePopoverToDismiss) {
            if (event->type() == QEvent::KeyPress) {
                visiblePopoverToDismiss->hide();
            }
            event->accept();
            return true;
        }
    }
    if (event && watched &&
        (watched == m_scrollingMoveHorizontalButton || watched == m_scrollingMoveVerticalButton)) {
        auto* button = static_cast<adqt::widgets::AdButton*>(watched);
        if (event->type() == QEvent::MouseButtonPress && button->isEnabled()) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                finishScrollingSelectionMove();
                m_scrollingMoveButton = button;
                button->setDown(true);
                button->grabMouse();
                emit scrollingSelectionMoveStarted(
                    button == m_scrollingMoveHorizontalButton
                        ? ScreenshotScrollingRecognitionMode::Horizontal
                        : ScreenshotScrollingRecognitionMode::Vertical,
                    mouse->globalPosition());
                return true;
            }
        }
        if (m_scrollingMoveButton == button) {
            if (event->type() == QEvent::MouseMove) {
                auto* mouse = static_cast<QMouseEvent*>(event);
                if (!(mouse->buttons() & Qt::LeftButton))
                    finishScrollingSelectionMove();
                else
                    emit scrollingSelectionMoveUpdated(mouse->globalPosition());
                return true;
            }
            if (event->type() == QEvent::MouseButtonRelease &&
                static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
                emit scrollingSelectionMoveUpdated(
                    static_cast<QMouseEvent*>(event)->globalPosition());
                finishScrollingSelectionMove();
                return true;
            }
            if (event->type() == QEvent::UngrabMouse || event->type() == QEvent::Hide ||
                event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Destroy ||
                (event->type() == QEvent::EnabledChange && !button->isEnabled()))
                finishScrollingSelectionMove();
        }
    }
    if (m_options.recordingDrawingMode && event != nullptr && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (snow_shot::shortcuts::commandKey(*key) == Qt::Key_Escape && !key->isAutoRepeat()) {
            bool dismissedTransient = false;
            if (m_recordOutputFormatSelect != nullptr &&
                m_recordOutputFormatSelect->popupVisible()) {
                m_recordOutputFormatSelect->setPopupVisible(false);
                dismissedTransient = true;
            }
            for (adqt::widgets::AdColorPicker* picker :
                 {m_recordMouseTrailColorPicker, m_recordMouseClickColorPicker}) {
                if (picker != nullptr && picker->popupVisible()) {
                    picker->setPopupVisible(false);
                    dismissedTransient = true;
                }
            }
            for (const DrawingToolGroup& group : std::as_const(m_drawingToolGroups)) {
                if (group.popover != nullptr && group.popover->isVisible()) {
                    group.popover->hide();
                    dismissedTransient = true;
                }
            }
            if (dismissedTransient) {
                key->accept();
                return true;
            }
            if (m_activeTool.has_value() && *m_activeTool != Tool::Select) {
                clearActiveTool();
                emit selectRequested();
                key->accept();
                return true;
            }
        }
    }

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    // Translation remains a navigation action while its background requests are busy.
    auto* watchedButton = qobject_cast<adqt::widgets::AdButton*>(watched);
    const bool translationTrigger =
        watchedButton != nullptr && watchedButton->property("screenshotToolbarItemId").toString() ==
                                        QStringLiteral("text-translation");
    if (event != nullptr && ((watched == m_textTranslationButton) || translationTrigger) &&
        watchedButton != nullptr && watchedButton->isEnabled() && watchedButton->busy()) {
        if (event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseButtonRelease) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                const bool pressed = event->type() == QEvent::MouseButtonPress;
                const bool activate = !pressed && watchedButton->isDown() &&
                                      watchedButton->rect().contains(mouse->position().toPoint());
                watchedButton->setDown(pressed);
                if (activate) {
                    activateToolFromToolbar(Tool::TextTranslation);
                }
                return true;
            }
        } else if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if (snow_shot::shortcuts::commandKey(*key) == Qt::Key_Space ||
                snow_shot::shortcuts::commandKey(*key) == Qt::Key_Return ||
                snow_shot::shortcuts::commandKey(*key) == Qt::Key_Enter) {
                if (!key->isAutoRepeat()) {
                    const bool pressed = event->type() == QEvent::KeyPress;
                    const bool activate = !pressed && watchedButton->isDown();
                    watchedButton->setDown(pressed);
                    if (activate) {
                        activateToolFromToolbar(Tool::TextTranslation);
                    }
                }
                return true;
            }
        }
    }
#endif
    if (event != nullptr && event->type() == QEvent::Wheel &&
        handleToolbarWheel(static_cast<QWheelEvent*>(event), qobject_cast<QWidget*>(watched))) {
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

bool ScreenshotToolPalette::event(QEvent* event) {
    const bool handled = QWidget::event(event);
    if (event->type() == QEvent::DevicePixelRatioChange) {
        refreshRecordingMouseEffectIcons();
    }
    return handled;
}

void ScreenshotToolPalette::changeEvent(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::LanguageChange) {
        retranslateUi();
    }
    QWidget::changeEvent(event);
}

void ScreenshotToolPalette::retranslateUi() {
    if (m_scrollingAutoScrollIntervalEditor != nullptr) {
        m_scrollingAutoScrollIntervalEditor->setValueSuffix(tr("ms", "Auto-scroll interval unit"));
    }
    if (m_scrollingCaptureInterfaceCheckbox) {
        updateScrollingCaptureInterfaceMetrics();
        applyCumulativeStyleLayoutMetrics(m_scrollingRecognitionControls);
        applyCumulativeStyleLayoutMetrics(m_selectActionPanel);
        updateToolbarGeometry();
    }
    retranslateScreenshotToolPalette(this);
    if (m_textRecognitionModelSelect != nullptr) {
        m_textRecognitionModelSelect->setLabelFormatter(
            m_textRecognitionModelSelect->labelFormatter());
    }
    setSelectionBackgroundOpacityState(m_backgroundOpacityPercent, m_backgroundOpacityAvailable);
    setLayoutCompactionState(m_layoutCompaction, m_layoutCompactionAvailable,
                             m_layoutCompactionCanvasUsesPoints);
    refreshRecognitionModelSelect();
    retranslateDrawTemplateUi();
    refreshTextTranslationServiceSelect();
    if (m_styleControls != nullptr) {
        m_styleControls->retranslateWatermarkTemplateUi();
        m_styleControls->retranslateTextEmphasisUi();
        m_styleControls->retranslateMagnifierUi();
    }
    if (m_mainPanel != nullptr) {
        retranslateScreenshotToolPalette(m_mainPanel);
    }
    if (m_selectionOpacitySlider != nullptr) {
        m_selectionOpacitySlider->setAccessibleDescription(
            m_selectionOpacityMixed
                ? tr("Mixed")
                : QStringLiteral("%1%").arg(qRound(m_selectionOpacity * 100.0)));
    }
    if (m_recordDurationLabel != nullptr) {
        m_recordDurationLabel->setAccessibleName(tr("Recording duration"));
    }
    refreshRecordingExportSettingsText();
    updateRecordingControls();
    refreshShortcutTooltips();
    setCursorAvailable(m_cursorAvailable);
    setQrCodeState(m_qrCodeAvailable, m_qrCodeVisible, m_qrCodeError);
}

void ScreenshotToolPalette::setGlobalCanvasClickThrough(bool enabled) {
    if (m_globalCanvasClickThroughButton != nullptr) {
        m_globalCanvasClickThroughButton->setChecked(enabled);
    }
}

void ScreenshotToolPalette::setGlobalCanvasLaserPointer(bool enabled) {
    if (m_globalCanvasLaserPointerButton != nullptr) {
        m_globalCanvasLaserPointerButton->setChecked(enabled);
    }
}

void ScreenshotToolPalette::refreshShortcutTooltips() {
    if (m_globalCanvasExitButton != nullptr) {
        const QString title = tr("Exit");
        const QString hint =
            snow_shot::presentation::formatShortcutListDisplayText({QStringLiteral("Esc")});
        configureScreenshotToolPaletteTooltip(
            m_globalCanvasExitButton,
            ScreenshotToolPaletteTranslationText(QStringLiteral("%1 (%2)")).arg(title).arg(hint));
        setScreenshotToolPaletteAccessibleNameSource(m_globalCanvasExitButton, "Exit");
        m_globalCanvasExitButton->setAccessibleName(title);
    }
    if (m_globalCanvasClickThroughButton != nullptr) {
        const QString hint = snow_shot::presentation::formatShortcutListDisplayText(
            snow_shot::storage::ShortcutSettings().globalCanvas());
        const QString title = tr("Click-through");
        m_globalCanvasClickThroughButton->setToolTip(
            hint.isEmpty() ? title : QStringLiteral("%1 (%2)").arg(title, hint));
        m_globalCanvasClickThroughButton->setAccessibleName(title);
    }
    if (m_mainPanel != nullptr) {
        for (adqt::widgets::AdButton* button : findChildren<adqt::widgets::AdButton*>()) {
            if (button == nullptr) {
                continue;
            }
            const QString source =
                button->property("snowShotDrawingShortcutTooltipSource").toString();
            if (!source.isEmpty()) {
                applyDrawingShortcutTooltip(button, source,
                                            button->property("screenshotToolbarItemId").toString());
            }
            const QString screenshotSource =
                button->property("snowShotScreenshotShortcutTooltipSource").toString();
            const QString screenshotActionId =
                button->property("snowShotScreenshotShortcutTooltipActionId").toString();
            if (!screenshotSource.isEmpty() && !screenshotActionId.isEmpty()) {
                applyScreenshotShortcutTooltip(button, screenshotSource, screenshotActionId);
            }
            const QString pinToScreenSource =
                button->property("snowShotPinToScreenShortcutTooltipSource").toString();
            const QString pinToScreenActionId =
                button->property("snowShotPinToScreenShortcutTooltipActionId").toString();
            if (!pinToScreenSource.isEmpty() && !pinToScreenActionId.isEmpty()) {
                applyPinToScreenShortcutTooltip(button, pinToScreenSource, pinToScreenActionId);
            }
        }
    }
    for (int groupIndex = 0; groupIndex < m_drawingToolGroups.size(); ++groupIndex) {
        refreshDrawingToolGroup(groupIndex);
    }
    if (m_tableButton != nullptr) {
        refreshTableQrTrigger();
    }
    refreshActionToolGroups();
    refreshConfirmShortcutHint();
    refreshRecordingShortcutTooltips();
    if (m_cursorButton) {
        m_cursorButton->setAccessibleDescription(
            m_cursorAvailable ? QString() : tr("Cursor data is unavailable for this screenshot"));
        if (m_cursorAvailable)
            applyScreenshotShortcutTooltip(m_cursorButton, QStringLiteral("Show cursor"),
                                           QStringLiteral("toggle_cursor_visibility"));
        else {
            configureScreenshotToolPaletteTooltip(m_cursorButton,
                                                  "Cursor data is unavailable for this screenshot");
            setScreenshotToolPaletteAccessibleNameSource(m_cursorButton, "Show cursor");
            m_cursorButton->setAccessibleName(tr("Show cursor"));
        }
    }
    if (m_recaptureButton != nullptr) {
        applyScreenshotShortcutTooltip(m_recaptureButton, QStringLiteral("Recapture"),
                                       QStringLiteral("recapture"));
    }
}

void ScreenshotToolPalette::refreshConfirmShortcutHint() {
    if (!m_options.showDrawingModeShortcutOnConfirm || m_confirmButton == nullptr) {
        return;
    }
    applyPinToScreenShortcutTooltip(m_confirmButton, QStringLiteral("Confirm edit"),
                                    QStringLiteral("drawing_mode"));
    for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
        const QString entryItemId = group.trigger->property("screenshotToolbarItemId").toString();
        if (entryItemId == QStringLiteral("confirm")) {
            applyActionToolShortcutTooltip(group.trigger, entryItemId);
        }
        for (auto* button : group.optionButtons) {
            if (button != nullptr && button->property("screenshotToolbarItemId").toString() ==
                                         QStringLiteral("confirm")) {
                applyActionToolShortcutTooltip(button, QStringLiteral("confirm"));
            }
        }
    }
}

void ScreenshotToolPalette::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_options.preserveParentBackground)
        return;

    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
}

void ScreenshotToolPalette::wheelEvent(QWheelEvent* event) {
    if (handleToolbarWheel(event, this)) {
        return;
    }
    QWidget::wheelEvent(event);
}

adqt::widgets::AdButton* ScreenshotToolPalette::addToolButton(const char* tooltip,
                                                              const adqt::icons::IconRef& iconRef) {
    if (m_mainPanel == nullptr) {
        return nullptr;
    }

    auto* button = m_mainPanel->createToolButton(tooltip, iconRef);
    applyDrawingShortcutTooltip(button, QString::fromUtf8(tooltip != nullptr ? tooltip : ""));
    return button;
}

adqt::widgets::AdButton* ScreenshotToolPalette::addActionButton(const char* tooltip,
                                                                const adqt::icons::IconRef& iconRef,
                                                                bool danger, bool primary) {
    return m_mainPanel != nullptr
               ? m_mainPanel->createActionButton(tooltip, iconRef, danger, primary)
               : nullptr;
}

void ScreenshotToolPalette::createMainToolbar(const Options& options) {
    ScreenshotToolbarMainPanel::Options panelOptions;
    panelOptions.showDragHandle = options.showDragHandle;
    m_mainPanel = new ScreenshotToolbarMainPanel(panelOptions, this);
    m_mainPanel->commitControlScale(adqt::widgets::controlScaleContextFor(this));
    QBoxLayout* panelLayout = m_mainPanel->contentLayout();

    if (options.showRecordingControls) {
        m_recordExportSettingsButton =
            addActionButton("Export settings", custom_outlined_icons::ExportSettings());
        m_recordExportSettingsButton->setObjectName(
            QStringLiteral("screenRecordingExportSettings"));
        panelLayout->addWidget(m_recordExportSettingsButton);
        connect(m_recordExportSettingsButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { setRecordingExportSettingsVisible(true); });
    }

    const bool hasEditingTools = addMainToolButtons(options, panelLayout);
    const bool hasSecondaryTools =
        options.showScreenRecordButton || options.showOcrTool ||
        (options.showTextTranslationTool && snow_shot::app::edition::textTranslation) ||
        (options.showTableTool && snow_shot::app::edition::tableRecognition) ||
        (options.showQrTool && snow_shot::app::edition::qrRecognition) ||
        (options.showImageConversionTools && snow_shot::app::edition::imageConversion) ||
        options.showScrollingScreenshotTool ||
        (options.showSaveButton && !options.saveButtonWithResultActions) ||
        (!options.showRecordingControls && (options.actions & PinAction) != 0);
    if (hasEditingTools && hasSecondaryTools) {
        addMainToolbarSeparator();
    }
    addMainSecondaryButtons(options, panelLayout);
    if (options.showRecordingControls) {
        if (hasEditingTools) {
            addMainToolbarSeparator();
        }
        addRecordingControls(panelLayout);
    } else {
        const bool hasResultActions =
            options.showGlobalCanvasActions ||
            (options.actions & (CancelAction | CopyAction)) != 0 ||
            (options.showSaveButton && options.saveButtonWithResultActions) ||
            ((options.actions & ConfirmAction) != 0 &&
             (options.separatorBeforeConfirm || (options.actions & PinAction) != 0));
        if ((hasEditingTools || hasSecondaryTools) && hasResultActions) {
            addMainToolbarSeparator();
        }
        addMainActionButtons(options, panelLayout);
    }

    if (options.showImageEditingAction) {
        m_imageEditingButton =
            addActionButton(QT_TR_NOOP("Image editing"), custom_outlined_icons::ImageEditing());
        m_imageEditingButton->setObjectName(QStringLiteral("screenshotImageEditingButton"));
        applyActionToolShortcutTooltip(m_imageEditingButton, QStringLiteral("image-editing"));
        connect(m_imageEditingButton, &adqt::widgets::AdButton::clicked, this,
                [this] { activateActionTool(QStringLiteral("image-editing")); });
    }

    if (options.showTrailingDragHandle) {
        m_mainPanel->addTrailingDragHandle();
    }

    if (m_rootLayout != nullptr) {
        m_rootLayout->addWidget(m_mainPanel, 0, Qt::AlignRight);
    }
    applyMainToolbarLayout(false);
}

adqt::widgets::AdButton* ScreenshotToolPalette::drawingToolButton(const QString& itemId) const {
    const toolbar_layout::Descriptor* descriptor = toolbar_layout::descriptor(itemId);
    if (descriptor == nullptr) {
        return nullptr;
    }
    switch (descriptor->item) {
    case toolbar_layout::Item::Select:
        return m_selectButton;
    case toolbar_layout::Item::Shape:
        return m_shapeButton;
    case toolbar_layout::Item::SpeechBubble:
        return m_speechBubbleButton;
    case toolbar_layout::Item::Arrow:
        return m_arrowButton;
    case toolbar_layout::Item::Distance:
        return m_distanceButton;
    case toolbar_layout::Item::Angle:
        return m_angleButton;
    case toolbar_layout::Item::Bracket:
        return m_bracketButton;
    case toolbar_layout::Item::Line:
        return m_lineButton;
    case toolbar_layout::Item::Brush:
        return m_brushButton;
    case toolbar_layout::Item::Highlighter:
        return m_highlighterButton;
    case toolbar_layout::Item::Spotlight:
        return m_spotlightButton;
    case toolbar_layout::Item::Magnifier:
        return m_magnifierButton;
    case toolbar_layout::Item::Text:
        return m_textButton;
    case toolbar_layout::Item::SequenceNumber:
        return m_sequenceNumberButton;
    case toolbar_layout::Item::Filter:
        return m_filterButton;
    case toolbar_layout::Item::Eraser:
        return m_eraserButton;
    case toolbar_layout::Item::Watermark:
        return m_watermarkButton;
    }
    return nullptr;
}

adqt::widgets::AdButton* ScreenshotToolPalette::drawingItemButton(const QString& itemId) const {
    if (itemId == QStringLiteral("undo")) {
        return m_undoButton;
    }
    if (itemId == QStringLiteral("redo")) {
        return m_redoButton;
    }
    return drawingToolButton(itemId);
}

adqt::widgets::AdButton* ScreenshotToolPalette::drawingToolEntryButton(Tool tool) const {
    const QString itemId = drawingToolItemId(tool);
    for (const DrawingToolGroup& group : m_drawingToolGroups) {
        if (group.itemIds.contains(itemId)) {
            return group.trigger;
        }
    }
    return drawingToolButton(itemId);
}

void ScreenshotToolPalette::clearDrawingToolGroups() {
    for (const DrawingToolGroup& group : std::as_const(m_drawingToolGroups)) {
        if (group.ownsTrigger) {
            if (m_activeToolButton == group.trigger) {
                m_activeToolButton = nullptr;
            }
            delete group.trigger;
        }
    }
    m_drawingToolGroups.clear();
}

void ScreenshotToolPalette::releaseDrawingToolGroupPopover(adqt::widgets::AdButton* trigger) {
    for (DrawingToolGroup& group : m_drawingToolGroups) {
        if (group.trigger != trigger) {
            continue;
        }
        group.optionButtons.clear();
        group.optionValues.clear();
        group.popoverConstructing = false;
        return;
    }
}

void ScreenshotToolPalette::activateDrawingTool(Tool tool) {
    // Toolbar activations express user intent; reflective canvas synchronization
    // must not rewrite the remembered drawing modes.
    recordUserDrawingToolIntent(tool);
    setActiveTool(tool);
    switch (tool) {
    case Tool::Move:
        emit moveRequested();
        break;
    case Tool::Select:
        emit selectRequested();
        break;
    case Tool::SpeechBubble:
        emit speechBubbleRequested();
        break;
    case Tool::Shape:
        emit shapeRequested();
        break;
    case Tool::Distance:
        emit distanceToolRequested();
        break;
    case Tool::Angle:
        emit angleToolRequested();
        break;
    case Tool::Bracket:
        emit bracketToolRequested();
        break;
    case Tool::Arrow:
        emit arrowRequested();
        break;
    case Tool::Line:
        emit lineRequested();
        break;
    case Tool::Brush:
        emit brushRequested();
        break;
    case Tool::RectangleHighlight:
        emit highlightRequested();
        break;
    case Tool::BrushHighlight:
        emit brushHighlightRequested();
        break;
    case Tool::Magnifier:
        emit magnifierRequested();
        break;
    case Tool::Spotlight:
        emit spotlightRequested();
        break;
    case Tool::Eraser:
        emit eraserRequested();
        break;
    case Tool::RectangleEraser:
        emit rectangleEraserRequested();
        break;
    case Tool::BrushEraser:
        emit brushEraserRequested();
        break;
    case Tool::AutoFilter:
        emit autoFilterRequested();
        break;
    case Tool::RectangleFilter:
        emit rectangleFilterRequested();
        break;
    case Tool::BrushFilter:
        emit brushFilterRequested();
        break;
    case Tool::Watermark:
        emit watermarkRequested();
        emit watermarkActivated();
        break;
    case Tool::Text:
        emit textRequested();
        break;
    case Tool::SequenceNumber:
        emit sequenceNumberRequested();
        break;
    case Tool::Ocr:
        emit ocrRequested();
        break;
    case Tool::TextTranslation:
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        emit textTranslationRequested();
#endif
        break;
    case Tool::Document:
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        emit documentRequested();
#endif
        break;
    case Tool::Table:
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        emit tableRequested();
#endif
        break;
    case Tool::Qr:
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        emit qrRequested();
#endif
        break;
    case Tool::Latex:
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        emit latexRequested();
#endif
        break;
    case Tool::Markdown:
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        emit markdownRequested();
#endif
        break;
    case Tool::Html:
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        emit htmlRequested();
#endif
        break;
    case Tool::ScrollingScreenshot:
        emit scrollingScreenshotRequested();
        break;
    default:
        break;
    }
}

ScreenshotToolPalette::Tool ScreenshotToolPalette::rememberedDrawingMode(Tool tool) const {
    const auto isHighlightVariant = [](Tool candidate) {
        return candidate == Tool::RectangleHighlight || candidate == Tool::BrushHighlight;
    };
    const auto isEraserVariant = [](Tool candidate) {
        return candidate == Tool::Eraser || candidate == Tool::RectangleEraser ||
               candidate == Tool::BrushEraser;
    };
    const auto isFilterVariant = [](Tool candidate) {
        return candidate == Tool::AutoFilter || candidate == Tool::RectangleFilter ||
               candidate == Tool::BrushFilter;
    };
    // Reflective canvas synchronization can activate a family variant without user
    // intent (for example while creation defaults are applied). The active variant
    // stays stable across such syncs; the remembered mode only picks the entry that
    // a toolbar or shortcut activation returns to.
    if (isHighlightVariant(tool)) {
        if (m_activeTool.has_value() && isHighlightVariant(*m_activeTool)) {
            return *m_activeTool;
        }
        return m_lastHighlightTool;
    }
    if (isEraserVariant(tool)) {
        if (m_activeTool.has_value() && isEraserVariant(*m_activeTool))
            return *m_activeTool;
        return m_lastEraserTool;
    }
    if (isFilterVariant(tool)) {
        if (m_activeTool.has_value() && isFilterVariant(*m_activeTool)) {
            return *m_activeTool;
        }
        return m_lastFilterTool;
    }
    return tool;
}

void ScreenshotToolPalette::rememberDrawingMode(Tool tool) {
    const bool eraserVariant =
        tool == Tool::Eraser || tool == Tool::RectangleEraser || tool == Tool::BrushEraser;
    if (eraserVariant) {
        if (m_lastEraserTool != tool) {
            m_lastEraserTool = tool;
            static_cast<void>(toolbar_settings::ScreenshotToolbarSettings().setLastEraserTool(
                eraserToolSetting(tool)));
        }
        return;
    }
    const bool highlightVariant = tool == Tool::RectangleHighlight || tool == Tool::BrushHighlight;
    const bool filterVariant =
        !highlightVariant &&
        (tool == Tool::AutoFilter || tool == Tool::RectangleFilter || tool == Tool::BrushFilter);
    if (!highlightVariant && !filterVariant) {
        return;
    }
    if (highlightVariant ? m_lastHighlightTool == tool : m_lastFilterTool == tool) {
        return;
    }
    // The remembered mode must outlive this palette: pin-to-screen edit sessions
    // rebuild the toolbar, so the memory lives in the persisted toolbar settings.
    const toolbar_settings::ScreenshotToolbarSettings settings;
    if (highlightVariant) {
        m_lastHighlightTool = tool;
        static_cast<void>(settings.setLastHighlightTool(highlightToolSetting(tool)));
    } else {
        m_lastFilterTool = tool;
        static_cast<void>(settings.setLastFilterTool(filterToolSetting(tool)));
    }
}

void ScreenshotToolPalette::rememberLastUsedDrawingTool(Tool tool) {
    if (tool == Tool::Select) {
        return;
    }
    const QString itemId = drawingToolItemId(tool);
    if (itemId.isEmpty()) {
        return;
    }
    // Like the remembered highlight/filter modes, the last used tool must
    // outlive this palette: capture sessions rebuild the toolbar and pin edit
    // sessions recreate it, so the memory lives in the persisted settings.
    const toolbar_settings::ScreenshotToolbarSettings settings;
    if (settings.lastDrawingTool() != itemId) {
        static_cast<void>(settings.setLastDrawingTool(itemId));
    }
}

void ScreenshotToolPalette::recordUserDrawingToolIntent(Tool tool) {
    rememberDrawingMode(tool);
    rememberLastUsedDrawingTool(tool);
}

bool ScreenshotToolPalette::drawingToolCanBeActivated(Tool tool) const {
    return tool != Tool::Select && !drawingToolItemId(tool).isEmpty() &&
           canActivateToolShortcut(tool);
}

adqt::widgets::AdButton* ScreenshotToolPalette::toolEntryButton(Tool tool) const {
    adqt::widgets::AdButton* requestedButton = nullptr;
    switch (tool) {
    case Tool::Move:
        requestedButton = m_moveButton;
        break;
    case Tool::Select:
        requestedButton = drawingToolEntryButton(tool);
        break;
    case Tool::Ocr:
        requestedButton = actionToolEntryButton(QStringLiteral("text-recognition"));
        break;
    case Tool::TextTranslation:
        requestedButton = actionToolEntryButton(QStringLiteral("text-translation"));
        break;
    case Tool::Document:
    case Tool::Latex:
    case Tool::Markdown:
    case Tool::Html:
        requestedButton = actionToolEntryButton(actionToolItemId(tool));
        break;
    case Tool::Table:
        requestedButton = actionToolEntryButton(QStringLiteral("table-recognition"));
        break;
    case Tool::Qr:
        requestedButton = actionToolEntryButton(QStringLiteral("barcode-recognition"));
        break;
    case Tool::ScrollingScreenshot:
        requestedButton = actionToolEntryButton(QStringLiteral("scrolling-screenshot"));
        break;
    default:
        requestedButton = drawingToolEntryButton(tool);
        break;
    }
    return requestedButton;
}

bool ScreenshotToolPalette::canActivateToolShortcut(Tool tool) const {
    if (m_recordTrimPanel || recordingDrawingBlocked())
        return false;
    tool = rememberedDrawingMode(tool);
    const QString actionId = actionToolItemId(tool);
    if (!actionId.isEmpty())
        return actionToolAvailable(actionId) && actionToolState(actionId).enabled;
    // A stack trigger represents several commands and can be enabled for a sibling.
    // The underlying control owns this command's state even when its button is hidden.
    const auto* button = tool == Tool::Move     ? m_moveButton
                         : tool == Tool::Select ? m_selectButton
                                                : drawingToolButton(drawingToolItemId(tool));
    return button != nullptr && button->isEnabled();
}

bool ScreenshotToolPalette::activateToolFromToolbar(Tool tool, bool toggleVisibleButton) {
    tool = rememberedDrawingMode(tool);
    if (!canActivateToolShortcut(tool)) {
        return false;
    }

    // Toolbar clicks and shortcuts return the active drawing/action tool to
    // the toolbar's default. Programmatic setActiveTool() calls remain
    // explicit so state synchronization does not unexpectedly toggle.
    adqt::widgets::AdButton* requestedButton = toolEntryButton(tool);
    const bool groupButtonFollowsActiveTool =
        requestedButton != nullptr &&
        requestedButton->property("screenshotToolbarPositionItems").toStringList().size() > 1 &&
        toolbar_settings::DrawingSettings().alwaysShowFirstToolbarGroupButton();
    const bool alreadyActive =
        !toggleVisibleButton || groupButtonFollowsActiveTool || requestedButton == nullptr
            ? m_activeTool == tool
            : m_activeToolButton == requestedButton;
    if (alreadyActive) {
        // The translation button can still receive navigation input while busy.
        if (toggleVisibleButton && groupButtonFollowsActiveTool && requestedButton->busy()) {
            return false;
        }
        activateDefaultToolbarTool();
    } else {
        activateDrawingTool(tool);
    }
    return true;
}

void ScreenshotToolPalette::activateDefaultToolbarTool() {
    if (m_options.showRecordingControls && m_options.recordingDrawingMode) {
        setRecordingExportSettingsVisible(true);
    } else if (m_options.showMoveTool) {
        activateDrawingTool(Tool::Move);
    } else {
        activateDrawingTool(Tool::Select);
    }
}

bool ScreenshotToolPalette::historyActionEnabled(const QString& itemId) const {
    if (recordingDrawingBlocked() || !m_options.showHistoryActions ||
        (itemId != QStringLiteral("undo") && itemId != QStringLiteral("redo"))) {
        return false;
    }
    const bool undo = itemId == QStringLiteral("undo");
    if (m_activeTool == Tool::Latex)
        return m_latexEditingAvailable && (undo ? m_latexCanUndo : m_latexCanRedo);
    if (m_activeTool == Tool::Document || m_activeTool == Tool::Qr ||
        m_activeTool == Tool::Markdown || m_activeTool == Tool::Html) {
        return false;
    }
    if (m_activeTool == Tool::Table) {
        return m_tableEditingAvailable && (undo ? m_tableCanUndo : m_tableCanRedo);
    }
    if (m_activeTool == Tool::Ocr || m_activeTool == Tool::TextTranslation) {
        return m_textEditingAvailable && (undo ? m_textCanUndo : m_textCanRedo);
    }
    return undo ? m_canvasHistoryState.canUndo : m_canvasHistoryState.canRedo;
}

bool ScreenshotToolPalette::canActivateHistoryItem(const QString& itemId) const {
    const auto* button = drawingItemButton(itemId);
    return historyActionEnabled(itemId) && (button == nullptr || button->isEnabled());
}

bool ScreenshotToolPalette::activateDrawingItem(const QString& itemId, bool toggleVisibleButton) {
    if (itemId == QStringLiteral("undo") || itemId == QStringLiteral("redo")) {
        if (!canActivateHistoryItem(itemId)) {
            return false;
        }
        selectDrawingItemGroupEntry(itemId);
        if (itemId == QStringLiteral("undo")) {
            emit undoRequested();
        } else {
            emit redoRequested();
        }
        return true;
    }
    const auto* descriptor = toolbar_layout::descriptor(itemId);
    return descriptor != nullptr &&
           activateToolFromToolbar(drawingToolFromItem(descriptor->item), toggleVisibleButton);
}

void ScreenshotToolPalette::selectDrawingToolGroupEntry(Tool tool) {
    const Tool entryTool = toolbarFacingDrawingTool(tool);
    selectDrawingItemGroupEntry(drawingToolItemId(entryTool));
}

void ScreenshotToolPalette::selectDrawingItemGroupEntry(const QString& itemId) {
    for (int groupIndex = 0; groupIndex < m_drawingToolGroups.size(); ++groupIndex) {
        DrawingToolGroup& group = m_drawingToolGroups[groupIndex];
        if (!group.itemIds.contains(itemId) || group.entryItemId == itemId) {
            continue;
        }
        group.entryItemId = itemId;
        refreshDrawingToolGroup(groupIndex);
        return;
    }
}

void ScreenshotToolPalette::refreshDrawingToolGroup(int groupIndex) {
    if (groupIndex < 0 || groupIndex >= m_drawingToolGroups.size()) {
        return;
    }
    DrawingToolGroup& group = m_drawingToolGroups[groupIndex];
    const QString activeId = m_activeTool ? drawingToolItemId(*m_activeTool) : QString();
    const QString itemId = toolbarGroupEntryItemId(group, activeId);
    const auto& definitions = toolbar_layout::drawingEditorDescriptors();
    const auto descriptor =
        std::find_if(definitions.cbegin(), definitions.cend(), [&itemId](const auto& candidate) {
            return itemId == QLatin1String(candidate.id);
        });
    if (group.trigger == nullptr || descriptor == definitions.cend()) {
        return;
    }
    const bool blocked = recordingDrawingBlocked();
    configureScreenshotToolPaletteTooltip(group.trigger, descriptor->label);
    if (itemId == QStringLiteral("undo") || itemId == QStringLiteral("redo")) {
        applyScreenshotShortcutTooltip(group.trigger, QString::fromUtf8(descriptor->label), itemId);
    } else {
        applyDrawingShortcutTooltip(group.trigger, QString::fromUtf8(descriptor->label), itemId);
    }
    setScreenshotToolPaletteToolButtonIcon(group.trigger, toolbar_layout::icon(descriptor->icon));
    group.trigger->setProperty("screenshotToolbarItemId", itemId);
    group.trigger->setProperty("screenshotToolbarPositionItems", group.itemIds);
    group.trigger->setEnabled(!blocked && (group.itemIds.size() > 1 ||
                                           toolbar_layout::descriptor(itemId) != nullptr ||
                                           historyActionEnabled(itemId)));
    for (adqt::widgets::AdButton* optionButton : group.optionButtons) {
        if (optionButton == nullptr) {
            continue;
        }
        const QString optionId = optionButton->property("screenshotToolbarItemId").toString();
        if (optionId == QStringLiteral("undo") || optionId == QStringLiteral("redo")) {
            applyScreenshotShortcutTooltip(optionButton,
                                           optionId == QStringLiteral("undo")
                                               ? QStringLiteral("Undo")
                                               : QStringLiteral("Redo"),
                                           optionId);
            optionButton->setEnabled(historyActionEnabled(optionId));
        } else {
            applyDrawingShortcutTooltip(
                optionButton,
                optionButton->property("snowShotDrawingShortcutTooltipSource").toString(),
                optionId);
            optionButton->setEnabled(!blocked);
        }
    }
    const auto active =
        std::find_if(definitions.cbegin(), definitions.cend(), [&activeId](const auto& candidate) {
            return activeId == QLatin1String(candidate.id);
        });
    const int activeValue =
        active == definitions.cend() ? -1 : static_cast<int>(active - definitions.cbegin());
    updateScreenshotToolPaletteOptionPopoverEditor(group.optionButtons, group.optionValues,
                                                   activeValue);
}

void ScreenshotToolPalette::ensureDrawingToolGroupPopover(adqt::widgets::AdButton* trigger) {
    for (DrawingToolGroup& group : m_drawingToolGroups) {
        if (group.trigger != trigger || group.popover == nullptr ||
            group.popover->contentWidget() != nullptr || group.popoverConstructing) {
            continue;
        }
        group.popoverConstructing = true;
        ScreenshotToolPaletteOptionPopoverEditorConfig config;
        const QSet<QString> items(group.itemIds.cbegin(), group.itemIds.cend());
        if (items == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line")} ||
            items == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line"),
                                   QStringLiteral("distance")} ||
            items == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line"),
                                   QStringLiteral("distance"), QStringLiteral("angle")} ||
            items == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line"),
                                   QStringLiteral("distance"), QStringLiteral("angle"),
                                   QStringLiteral("bracket")}) {
            config.contentObjectName = QStringLiteral("screenshotArrowLinePopoverContent");
        } else if (items ==
                   QSet<QString>{QStringLiteral("highlighter"), QStringLiteral("spotlight")}) {
            config.contentObjectName = QStringLiteral("screenshotHighlightPopoverContent");
        } else {
            config.contentObjectName = QStringLiteral("screenshotDrawingToolGroupPopoverContent");
        }
        config.optionSpacing = TOOLBAR_ITEM_SPACING;
        const auto& definitions = toolbar_layout::drawingEditorDescriptors();
        for (const QString& itemId : std::as_const(group.popoverItemIds)) {
            const auto descriptor = std::find_if(
                definitions.cbegin(), definitions.cend(),
                [&itemId](const auto& candidate) { return itemId == QLatin1String(candidate.id); });
            if (descriptor == definitions.cend()) {
                continue;
            }
            config.options.push_back({static_cast<int>(descriptor - definitions.cbegin()),
                                      QString::fromUtf8(descriptor->label),
                                      toolbar_layout::icon(descriptor->icon)});
        }
        const auto editor = materializeScreenshotToolPaletteOptionPopoverEditor(
            group.popover, this, config,
            [this](int value) {
                const auto& definitions = toolbar_layout::drawingEditorDescriptors();
                if (value >= 0 && value < definitions.size()) {
                    activateDrawingItem(QString::fromLatin1(definitions.at(value).id), false);
                }
            },
            actionButtonMetrics(m_toolGroupPopoverScale));
        group.optionButtons = editor.buttons;
        group.optionValues = editor.values;
        for (int index = 0;
             index < group.optionButtons.size() && index < group.popoverItemIds.size(); ++index) {
            auto* button = group.optionButtons.at(index);
            const QString itemId = group.popoverItemIds.at(index);
            button->setObjectName(
                QStringLiteral("screenshotDrawingToolGroupOption-%1").arg(itemId));
            button->setProperty("screenshotToolbarItemId", itemId);
            const toolbar_layout::Descriptor* descriptor = toolbar_layout::descriptor(itemId);
            if (descriptor != nullptr) {
                applyDrawingShortcutTooltip(button, QString::fromUtf8(descriptor->label), itemId);
            } else if (itemId == QStringLiteral("undo") || itemId == QStringLiteral("redo")) {
                applyScreenshotShortcutTooltip(button,
                                               itemId == QStringLiteral("undo")
                                                   ? QStringLiteral("Undo")
                                                   : QStringLiteral("Redo"),
                                               itemId);
                button->setEnabled(historyActionEnabled(itemId));
            }
        }
        group.popoverConstructing = false;
        refreshDrawingToolGroup(static_cast<int>(&group - m_drawingToolGroups.data()));
        if (group.popover->contentWidget() != nullptr) {
            emit materializedScope(group.popover->contentWidget());
        }
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("hydrate.group_popover");
        return;
    }
}

adqt::widgets::AdButton*
ScreenshotToolPalette::actionToolSourceButton(const QString& itemId) const {
    if (m_options.showRecordingControls) {
        return recordingActionSourceButton(itemId);
    }
    if (itemId == QStringLiteral("document-recognition"))
        return m_documentButton;
    if (itemId == QStringLiteral("latex-recognition"))
        return m_latexButton;
    if (itemId == QStringLiteral("convert-to-markdown")) {
        return m_markdownButton;
    }
    if (itemId == QStringLiteral("convert-to-html")) {
        return m_htmlButton;
    }
    if (itemId == QStringLiteral("barcode-recognition") ||
        itemId == QStringLiteral("table-recognition")) {
        return m_tableButton;
    }
    if (itemId == QStringLiteral("record-screen")) {
        return m_screenRecordButton;
    }
    if (itemId == QStringLiteral("pin-to-screen")) {
        return m_pinButton;
    }
    if (itemId == QStringLiteral("pin-window-to-screen")) {
        return m_pinWindowButton;
    }
    if (itemId == QStringLiteral("text-recognition")) {
        return m_ocrButton;
    }
    if (itemId == QStringLiteral("text-translation")) {
        return m_textTranslationButton;
    }
    if (itemId == QStringLiteral("scrolling-screenshot")) {
        return m_scrollingScreenshotButton;
    }
    if (itemId == QStringLiteral("upload-to-cloud"))
        return m_cloudUploadButton;
    if (itemId == QStringLiteral("airdrop")) {
        return m_airDropButton;
    }
    if (itemId == QStringLiteral("print")) {
        return m_printButton;
    }
    if (itemId == QStringLiteral("save-as-file")) {
        return m_saveButton;
    }
    if (itemId == QStringLiteral("image-editing")) {
        return m_imageEditingButton;
    }
    if (itemId == QStringLiteral("quick-save")) {
        return m_quickSaveButton;
    }
    if (itemId == QStringLiteral("copy")) {
        return m_copyButton;
    }
    if (itemId == QStringLiteral("confirm")) {
        return m_confirmButton;
    }
    if (itemId == QStringLiteral("cancel")) {
        return m_cancelButton;
    }
    return nullptr;
}

adqt::widgets::AdButton* ScreenshotToolPalette::actionToolEntryButton(const QString& itemId) const {
    for (const ActionToolGroup& group : m_actionToolGroups) {
        if (group.itemIds.contains(itemId)) {
            return group.trigger;
        }
    }
    return actionToolSourceButton(itemId);
}

bool ScreenshotToolPalette::actionToolAvailable(const QString& itemId) const {
    if (!snow_shot::app::editionActionToolAvailable(itemId))
        return false;
    if (itemId == QStringLiteral("barcode-recognition")) {
        return (m_options.showQrTool && snow_shot::app::edition::qrRecognition);
    }
    if (itemId == QStringLiteral("table-recognition")) {
        return (m_options.showTableTool && snow_shot::app::edition::tableRecognition);
    }
    return actionToolSourceButton(itemId) != nullptr;
}

ScreenshotToolPalette::ActionToolState
ScreenshotToolPalette::actionToolState(const QString& itemId) const {
    if (m_scrollingFileOnly &&
        snow_shot::presentation::captureActionRequiresInteractiveImage(itemId))
        return {};
    if (itemId == QStringLiteral("document-recognition"))
        return {m_tableEnabled, m_documentRecognitionModelState.loading};
    if (itemId == QStringLiteral("table-recognition")) {
        return {m_tableEnabled, m_tableBusy};
    }
    if (itemId == QStringLiteral("barcode-recognition")) {
        return {m_qrEnabled, m_qrBusy};
    }
    if (auto* source = actionToolSourceButton(itemId)) {
        // Loading/cropping can disable the entire floating toolbar. Do not turn that
        // inherited state into a command's explicit disabled state when refreshing groups.
        return {source->isEnabledTo(this), source->busy()};
    }
    return {};
}

bool ScreenshotToolPalette::canActivateActionTool(const QString& itemId) const {
    if (!isEnabled())
        return false;
    if (const auto tool = actionTool(itemId))
        return canActivateToolShortcut(*tool);
    return actionToolAvailable(itemId) && actionToolState(itemId).enabled;
}

bool ScreenshotToolPalette::activateActionTool(const QString& itemId, bool toggleVisibleButton) {
    if (!canActivateActionTool(itemId)) {
        return false;
    }
    if (itemId != QStringLiteral("image-editing")) {
        selectActionToolGroupEntry(itemId);
    }
    if (m_options.showRecordingControls) {
        for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
            if (group.itemIds.contains(itemId) && group.popover != nullptr) {
                group.popover->hide();
            }
        }
        refreshRecordingAudioGainTriggers();
        if (const auto command = recordingItemCommand(itemId))
            return invokeRecordingCommand(*command);
        if (itemId == QStringLiteral("microphone"))
            activateRecordingAudio(RecordingAudioControl::Microphone);
        else if (itemId == QStringLiteral("system-audio"))
            activateRecordingAudio(RecordingAudioControl::SystemAudio);
        else
            return false;
        return true;
    }
    if (itemId == QStringLiteral("barcode-recognition")) {
        setTableQrEntryTool(Tool::Qr);
        return activateTableQrTool(Tool::Qr, toggleVisibleButton);
    } else if (itemId == QStringLiteral("table-recognition")) {
        setTableQrEntryTool(Tool::Table);
        return activateTableQrTool(Tool::Table, toggleVisibleButton);
    } else if (itemId == QStringLiteral("document-recognition")) {
        return activateToolFromToolbar(Tool::Document, toggleVisibleButton);
    } else if (itemId == QStringLiteral("record-screen")) {
        emit screenRecordRequested();
    } else if (itemId == QStringLiteral("pin-to-screen")) {
        emit pinRequested();
    } else if (itemId == QStringLiteral("pin-window-to-screen")) {
        // Native targeting runs before screenshot teardown; retire the popup
        // surface first so it cannot become the selected source window.
        for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
            if (group.popover)
                group.popover->hide();
        }
        emit pinWindowRequested();
    } else if (itemId == QStringLiteral("text-recognition")) {
        return activateToolFromToolbar(Tool::Ocr, toggleVisibleButton);
    } else if (itemId == QStringLiteral("text-translation")) {
        return activateToolFromToolbar(Tool::TextTranslation, toggleVisibleButton);
    } else if (itemId == QStringLiteral("latex-recognition")) {
        return activateToolFromToolbar(Tool::Latex, toggleVisibleButton);
    } else if (itemId == QStringLiteral("convert-to-markdown")) {
        return activateToolFromToolbar(Tool::Markdown, toggleVisibleButton);
    } else if (itemId == QStringLiteral("convert-to-html")) {
        return activateToolFromToolbar(Tool::Html, toggleVisibleButton);
    } else if (itemId == QStringLiteral("scrolling-screenshot")) {
        return activateToolFromToolbar(Tool::ScrollingScreenshot, toggleVisibleButton);
    } else if (itemId == QStringLiteral("quick-save")) {
        emit quickSaveRequested();
    } else if (itemId == QStringLiteral("airdrop")) {
        emit airDropRequested();
    } else if (itemId == QStringLiteral("print")) {
        emit printRequested();
    } else if (itemId == QStringLiteral("upload-to-cloud")) {
        emit cloudUploadRequested();
    } else if (itemId == QStringLiteral("save-as-file")) {
        emit saveRequested();
    } else if (itemId == QStringLiteral("image-editing")) {
        emit imageEditingRequested();
    } else if (itemId == QStringLiteral("copy")) {
        emit copyRequested();
    } else if (itemId == QStringLiteral("confirm")) {
        emit confirmRequested();
    } else if (itemId == QStringLiteral("cancel")) {
        emit cancelRequested();
    }
    return true;
}

void ScreenshotToolPalette::selectActionToolGroupEntry(const QString& itemId) {
    for (int groupIndex = 0; groupIndex < m_actionToolGroups.size(); ++groupIndex) {
        ActionToolGroup& group = m_actionToolGroups[groupIndex];
        if (!group.itemIds.contains(itemId) || group.entryItemId == itemId) {
            continue;
        }
        group.entryItemId = itemId;
        refreshActionToolGroup(groupIndex);
        return;
    }
}

void ScreenshotToolPalette::clearActionToolGroups() {
    if (m_options.showRecordingControls) {
        closeRecordingAudioGainPopovers();
        if (m_recordMicrophoneGainPopover != nullptr) {
            m_recordMicrophoneGainPopover->setTrigger(m_recordMicrophoneButton);
        }
        if (m_recordSystemAudioGainPopover != nullptr) {
            m_recordSystemAudioGainPopover->setTrigger(m_recordSystemAudioButton);
        }
    }
    for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
        if (group.ownsTrigger) {
            if (m_activeToolButton == group.trigger) {
                m_activeToolButton = nullptr;
            }
            delete group.trigger;
        }
    }
    m_actionToolGroups.clear();
    if (m_tableQrPopover != nullptr) {
        m_tableQrPopover->hide();
        m_tableOptionButton = nullptr;
        m_qrButton = nullptr;
        m_tableQrOptionButtons.clear();
        m_tableQrOptionValues.clear();
    }
}

void ScreenshotToolPalette::releaseActionToolGroupPopover(adqt::widgets::AdButton* trigger) {
    for (ActionToolGroup& group : m_actionToolGroups) {
        if (group.trigger != trigger) {
            continue;
        }
        group.optionButtons.clear();
        group.optionValues.clear();
        group.popoverConstructing = false;
        if (group.popover == m_tableQrPopover) {
            m_tableOptionButton = nullptr;
            m_qrButton = nullptr;
            m_tableQrOptionButtons.clear();
            m_tableQrOptionValues.clear();
        }
        return;
    }
}

void ScreenshotToolPalette::applyActionToolShortcutTooltip(QWidget* widget, const QString& itemId) {
    const auto* descriptor = paletteActionDescriptor(itemId, m_options.showRecordingControls);
    if (widget == nullptr || descriptor == nullptr) {
        return;
    }
    if (m_options.showRecordingControls) {
        if (auto* source = recordingActionSourceButton(itemId);
            source != nullptr && source != widget) {
            for (const char* property :
                 {"snowShotTranslationTooltipSource", "snowShotTranslationTooltipArguments",
                  "snowShotTranslationAccessibleNameSource",
                  "snowShotTranslationAccessibleNameArguments"}) {
                widget->setProperty(property, source->property(property));
            }
            widget->setToolTip(source->toolTip());
            widget->setAccessibleName(source->accessibleName());
            widget->setAccessibleDescription(source->accessibleDescription());
        }
        return;
    }
    widget->setProperty("snowShotScreenshotShortcutTooltipSource", QVariant{});
    widget->setProperty("snowShotScreenshotShortcutTooltipActionId", QVariant{});
    widget->setProperty("snowShotPinToScreenShortcutTooltipSource", QVariant{});
    widget->setProperty("snowShotPinToScreenShortcutTooltipActionId", QVariant{});
    configureScreenshotToolPaletteTooltip(widget, descriptor->label);
    if (itemId == QStringLiteral("confirm")) {
        if (m_options.showDrawingModeShortcutOnConfirm) {
            applyPinToScreenShortcutTooltip(widget, QString::fromUtf8(descriptor->label),
                                            QStringLiteral("drawing_mode"));
        }
    } else if (itemId == QStringLiteral("image-editing") &&
               m_options.actionToolsLayoutKind ==
                   snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools) {
        applyPinToScreenShortcutTooltip(widget, QString::fromUtf8(descriptor->label),
                                        actionToolShortcutId(itemId));
    } else {
        applyScreenshotShortcutTooltip(widget, QString::fromUtf8(descriptor->label),
                                       actionToolShortcutId(itemId));
    }
}

void ScreenshotToolPalette::refreshActionToolGroup(int groupIndex) {
    if (groupIndex < 0 || groupIndex >= m_actionToolGroups.size()) {
        return;
    }
    ActionToolGroup& group = m_actionToolGroups[groupIndex];
    const QString activeItemId = m_activeTool ? actionToolItemId(*m_activeTool) : QString();
    QString entryItemId = toolbarGroupEntryItemId(group, activeItemId);
    if (m_scrollingFileOnly) {
        const QString save = QStringLiteral("save-as-file");
        if (group.itemIds.contains(save)) {
            entryItemId = save;
        } else if (snow_shot::presentation::captureActionRequiresInteractiveImage(entryItemId)) {
            const auto enabled = std::ranges::find_if(
                group.itemIds, [this](const QString& id) { return actionToolState(id).enabled; });
            if (enabled != group.itemIds.end())
                entryItemId = *enabled;
        }
    }
    if (m_options.showRecordingControls && !group.ownsTrigger) {
        group.trigger = recordingActionSourceButton(entryItemId);
    }
    if (group.trigger == nullptr) {
        return;
    }

    const auto* entryDescriptor =
        paletteActionDescriptor(entryItemId, m_options.showRecordingControls);
    if (entryDescriptor == nullptr) {
        return;
    }
    if (m_options.showRecordingControls) {
        const auto updateButton = [this](adqt::widgets::AdButton* button, const QString& itemId) {
            auto* source = recordingActionSourceButton(itemId);
            if (button == nullptr || source == nullptr || button == source) {
                return;
            }
            button->setIconRef(source->iconRef());
            button->setButtonStyle(source->buttonStyle());
            button->setAccentRole(source->accentRole());
            button->setBusyIndicatorPresentation(
                adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
            button->setBusy(source->busy());
            applyActionToolShortcutTooltip(button, itemId);
        };
        updateButton(group.trigger, entryItemId);
        if (group.ownsTrigger) {
            group.trigger->setEnabled(std::any_of(
                group.itemIds.cbegin(), group.itemIds.cend(),
                [this](const QString& itemId) { return actionToolState(itemId).enabled; }));
        }
        group.trigger->setProperty("screenshotToolbarItemId", entryItemId);
        group.trigger->setProperty("screenshotToolbarPositionItems", group.itemIds);
        for (auto* optionButton : std::as_const(group.optionButtons)) {
            const QString itemId = optionButton->property("screenshotToolbarItemId").toString();
            updateButton(optionButton, itemId);
            optionButton->setEnabled(actionToolState(itemId).enabled);
        }
        updateScreenshotToolPaletteOptionPopoverEditor(group.optionButtons, group.optionValues,
                                                       actionToolIndex(group.entryItemId, true));
        refreshRecordingAudioGainTriggers();
        return;
    }
    const auto updateAppearance = [this](adqt::widgets::AdButton* button, const QString& itemId) {
        if (const auto tool = actionTool(itemId)) {
            setScreenshotToolPaletteButtonActive(button, m_activeTool == tool);
        } else if (auto* source = actionToolSourceButton(itemId)) {
            // Commands retain their semantic appearance rather than a tool's selection state.
            setScreenshotToolPaletteToolButtonIcon(button, source->iconRef());
            button->setButtonStyle(source->buttonStyle());
            button->setAccentRole(source->accentRole());
        }
    };
    applyActionToolShortcutTooltip(group.trigger, entryItemId);
    auto entryIcon = toolbar_layout::icon(entryDescriptor->icon);
    if (entryItemId == QStringLiteral("confirm") ||
        (entryItemId == QStringLiteral("copy") && !m_options.copyButtonWithNeutralIcon)) {
        entryIcon = snow_shot::presentation::icons::withPrimaryColor(
            entryIcon,
            snow_shot::presentation::styles::generateThemeColorScheme().map.colorPrimary);
    }
    setScreenshotToolPaletteToolButtonIcon(group.trigger, entryIcon);
    updateAppearance(group.trigger, entryItemId);
    // A disabled entry must not prevent hovering the stack to choose an enabled alternative.
    group.trigger->setEnabled(
        std::any_of(group.itemIds.cbegin(), group.itemIds.cend(),
                    [this](const QString& itemId) { return actionToolState(itemId).enabled; }));
    group.trigger->setBusy(actionToolState(entryItemId).busy);
    group.trigger->setProperty("screenshotToolbarItemId", entryItemId);
    group.trigger->setProperty("screenshotToolbarPositionItems", group.itemIds);

    for (adqt::widgets::AdButton* optionButton : std::as_const(group.optionButtons)) {
        if (optionButton == nullptr) {
            continue;
        }
        const QString itemId = optionButton->property("screenshotToolbarItemId").toString();
        const auto state = actionToolState(itemId);
        optionButton->setEnabled(state.enabled);
        optionButton->setBusy(state.busy);
        applyActionToolShortcutTooltip(optionButton, itemId);
        updateAppearance(optionButton, itemId);
    }
}

void ScreenshotToolPalette::refreshActionToolGroups() {
    for (int index = 0; index < m_actionToolGroups.size(); ++index) {
        refreshActionToolGroup(index);
    }
}

void ScreenshotToolPalette::ensureActionToolGroupPopover(adqt::widgets::AdButton* trigger) {
    for (ActionToolGroup& group : m_actionToolGroups) {
        if (group.trigger != trigger || group.popover == nullptr ||
            group.popover->contentWidget() != nullptr || group.popoverConstructing) {
            continue;
        }
        group.popoverConstructing = true;
        ScreenshotToolPaletteOptionPopoverEditorConfig config;
        config.contentObjectName = group.popover == m_tableQrPopover
                                       ? QStringLiteral("screenshotTableQrPopoverContent")
                                       : QStringLiteral("screenshotActionToolGroupPopoverContent");
        config.optionSpacing = TOOLBAR_ITEM_SPACING;
        for (const QString& itemId : std::as_const(group.popoverItemIds)) {
            const toolbar_layout::EditorDescriptor* descriptor =
                paletteActionDescriptor(itemId, m_options.showRecordingControls);
            if (descriptor == nullptr) {
                continue;
            }
            config.options.push_back({actionToolIndex(itemId, m_options.showRecordingControls),
                                      QString::fromUtf8(descriptor->label),
                                      toolbar_layout::icon(descriptor->icon)});
        }
        const auto editor = materializeScreenshotToolPaletteOptionPopoverEditor(
            group.popover, this, config,
            [this](int value) {
                const auto& descriptors = m_options.showRecordingControls
                                              ? toolbar_layout::recordingDescriptors()
                                              : toolbar_layout::actionDescriptors();
                if (value >= 0 && value < descriptors.size()) {
                    activateActionTool(QString::fromLatin1(descriptors.at(value).id), false);
                }
            },
            actionButtonMetrics(m_toolGroupPopoverScale));
        group.optionButtons = editor.buttons;
        group.optionValues = editor.values;
        for (int index = 0;
             index < group.optionButtons.size() && index < group.popoverItemIds.size(); ++index) {
            adqt::widgets::AdButton* button = group.optionButtons.at(index);
            const QString itemId = group.popoverItemIds.at(index);
            button->setObjectName(QStringLiteral("screenshotActionToolGroupOption-%1").arg(itemId));
            button->setProperty("screenshotToolbarItemId", itemId);
            button->setBusyIndicatorPresentation(
                adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
            if (group.popover == m_tableQrPopover) {
                const bool table = itemId == QStringLiteral("table-recognition");
                (table ? m_tableOptionButton : m_qrButton) = button;
                button->setObjectName(table
                                          ? QStringLiteral("screenshotTableRecognitionOptionButton")
                                          : QStringLiteral("screenshotQrRecognitionOptionButton"));
                m_tableQrOptionButtons.push_back(button);
                m_tableQrOptionValues.push_back(static_cast<int>(table ? Tool::Table : Tool::Qr));
            }
        }
        group.popoverConstructing = false;
        refreshActionToolGroup(static_cast<int>(&group - m_actionToolGroups.data()));
        if (group.popover->contentWidget() != nullptr) {
            emit materializedScope(group.popover->contentWidget());
        }
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("hydrate.action_group_popover");
        return;
    }
}

adqt::widgets::AdButton* ScreenshotToolPalette::createActionToolGroup(const QStringList& itemIds) {
    const auto stack = toolbar_layout::stackPresentation(itemIds, [this](const QString& id) {
        return paletteActionDescriptor(id, m_options.showRecordingControls) != nullptr &&
               actionToolAvailable(id);
    });
    const QStringList& availableItemIds = stack.itemIds;
    if (availableItemIds.isEmpty())
        return nullptr;
    const QSet<QString> recognitionItems{QStringLiteral("barcode-recognition"),
                                         QStringLiteral("table-recognition")};
    ActionToolGroup group;
    group.itemIds = availableItemIds;
    group.entryItemId = stack.entryItemId();
    group.popoverItemIds = stack.popoverItemIds;
    const QSet<QString> items(availableItemIds.cbegin(), availableItemIds.cend());
    const bool nativeRecognitionGroup =
        items == recognitionItems && m_tableButton != nullptr && m_tableQrPopover != nullptr &&
        m_options.actionToolsLayoutKind !=
            snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools;
    const bool recognitionNeedsIndependentTrigger =
        availableItemIds.size() == 1 &&
        (availableItemIds.constFirst() == QStringLiteral("barcode-recognition") ||
         availableItemIds.constFirst() == QStringLiteral("table-recognition")) &&
        (m_options.showTableTool && snow_shot::app::edition::tableRecognition) &&
        (m_options.showQrTool && snow_shot::app::edition::qrRecognition);

    if (nativeRecognitionGroup) {
        group.trigger = m_tableButton;
        group.popover = m_tableQrPopover;
        if (!m_actionToolsLayoutExplicit) {
            const QString persistedEntry = actionToolItemId(m_tableQrEntryTool);
            if (group.itemIds.contains(persistedEntry)) {
                group.entryItemId = persistedEntry;
            }
        }
        m_tableQrEntryTool =
            group.entryItemId == QStringLiteral("barcode-recognition") ? Tool::Qr : Tool::Table;
        refreshTableQrTrigger();
    } else if (availableItemIds.size() == 1 && !recognitionNeedsIndependentTrigger) {
        group.trigger = actionToolSourceButton(group.entryItemId);
    } else {
        const toolbar_layout::EditorDescriptor* descriptor =
            paletteActionDescriptor(group.entryItemId, m_options.showRecordingControls);
        if (descriptor == nullptr) {
            return nullptr;
        }
        group.trigger = createScreenshotToolPaletteToolButton(
            m_mainPanel, descriptor->label, toolbar_layout::icon(descriptor->icon),
            actionButtonMetrics(m_physicalScale));
        group.ownsTrigger = true;
        group.trigger->setObjectName(availableItemIds.size() == 1
                                         ? (group.entryItemId == QStringLiteral("table-recognition")
                                                ? QStringLiteral("screenshotTableRecognitionButton")
                                                : QStringLiteral("screenshotQrRecognitionButton"))
                                         : QStringLiteral("screenshotActionToolGroupButton%1")
                                               .arg(m_actionToolGroups.size()));
        if (availableItemIds.size() > 1) {
            group.popover = createScreenshotToolPaletteOptionPopoverShell(
                group.trigger, this,
                [this, trigger = group.trigger]() { ensureActionToolGroupPopover(trigger); },
                [this, trigger = group.trigger]() { releaseActionToolGroupPopover(trigger); });
            group.trigger->installEventFilter(this);
        }
        connect(group.trigger, &adqt::widgets::AdButton::clicked, this,
                [this, trigger = group.trigger]() {
                    activateActionTool(trigger->property("screenshotToolbarItemId").toString());
                });
    }
    if (group.trigger == nullptr) {
        return nullptr;
    }
    m_actionToolGroups.push_back(group);
    refreshActionToolGroup(static_cast<int>(m_actionToolGroups.size()) - 1);
    return group.trigger;
}

void ScreenshotToolPalette::applyMainToolbarLayout(bool notify) {
    if (m_mainPanel == nullptr) {
        return;
    }

    snow_shot::storage::ScreenshotToolbarLayout normalized;
    if (m_toolbarLayout.has_value()) {
        normalized = toolbar_layout::normalizedLayout(*m_toolbarLayout);
        m_toolbarLayout = normalized;
    }
    m_mainPanel->resetContentLayout();
    clearDrawingToolGroups();
    clearActionToolGroups();
    QBoxLayout* layout = m_mainPanel->contentLayout();
    if (layout == nullptr) {
        return;
    }

    bool hasContent = false;
    bool separated = false;
    const auto addFixedWidget = [this, layout, &hasContent, &separated](QWidget* widget) {
        if (widget == nullptr) {
            return;
        }
        if (hasContent && !separated) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        widget->show();
        layout->addWidget(widget, 0, Qt::AlignBottom);
        hasContent = true;
        separated = false;
    };
    const auto addSeparator = [this, &hasContent, &separated]() {
        if (hasContent && !separated) {
            addMainToolbarSeparator();
            separated = true;
        }
    };

    addFixedWidget(m_recordExportSettingsButton);
    addFixedWidget(m_moveButton);
    if (!m_toolbarLayout.has_value()) {
        addFixedWidget(m_selectButton);
    }

    for (adqt::widgets::AdButton* source : {m_selectButton, m_undoButton, m_redoButton}) {
        if (source != nullptr) {
            if (source != m_selectButton || m_toolbarLayout.has_value()) {
                source->hide();
            }
            source->setProperty("screenshotToolbarPositionItems", QStringList{});
        }
    }

    for (const QStringList& position : normalized.positions) {
        if (std::any_of(position.cbegin(), position.cend(), toolbar_layout::isSeparator)) {
            addSeparator();
            continue;
        }
        const auto stack =
            toolbar_layout::stackPresentation(position, [this](const QString& itemId) {
                return drawingItemButton(itemId) != nullptr;
            });
        const QStringList& availableItemIds = stack.itemIds;
        if (availableItemIds.isEmpty()) {
            continue;
        }
        if (hasContent && !separated) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        DrawingToolGroup group;
        group.itemIds = availableItemIds;
        group.entryItemId = stack.entryItemId();
        group.popoverItemIds = stack.popoverItemIds;
        if (availableItemIds.size() == 1) {
            group.trigger = drawingItemButton(availableItemIds.constFirst());
        } else {
            const auto& definitions = toolbar_layout::drawingEditorDescriptors();
            const auto entryDescriptor = std::find_if(
                definitions.cbegin(), definitions.cend(), [&stack](const auto& candidate) {
                    return stack.entryItemId() == QLatin1String(candidate.id);
                });
            if (entryDescriptor == definitions.cend()) {
                continue;
            }
            group.trigger = createScreenshotToolPaletteToolButton(
                m_mainPanel, entryDescriptor->label, toolbar_layout::icon(entryDescriptor->icon),
                actionButtonMetrics(m_physicalScale));
            group.ownsTrigger = true;
            const QSet<QString> groupItems(availableItemIds.cbegin(), availableItemIds.cend());
            const QSet<QString> arrowLineItems{QStringLiteral("arrow"), QStringLiteral("line")};
            const QSet<QString> highlightItems{QStringLiteral("highlighter"),
                                               QStringLiteral("spotlight")};
            const QSet<QString> distanceArrowLineItems{
                QStringLiteral("arrow"), QStringLiteral("line"), QStringLiteral("distance")};
            const bool arrowLineGroup =
                groupItems == arrowLineItems || groupItems == distanceArrowLineItems ||
                groupItems == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line"),
                                            QStringLiteral("distance"), QStringLiteral("angle")} ||
                groupItems == QSet<QString>{QStringLiteral("arrow"), QStringLiteral("line"),
                                            QStringLiteral("distance"), QStringLiteral("angle"),
                                            QStringLiteral("bracket")};
            const bool highlightGroup = groupItems == highlightItems;
            group.trigger->setObjectName(
                arrowLineGroup   ? QStringLiteral("screenshotArrowLineButton")
                : highlightGroup ? QStringLiteral("screenshotHighlightButton")
                                 : QStringLiteral("screenshotDrawingToolGroupButton%1")
                                       .arg(m_drawingToolGroups.size()));

            group.popover = createScreenshotToolPaletteOptionPopoverShell(
                group.trigger, this,
                [this, trigger = group.trigger]() { ensureDrawingToolGroupPopover(trigger); },
                [this, trigger = group.trigger]() { releaseDrawingToolGroupPopover(trigger); });
            group.trigger->installEventFilter(this);
            connect(group.trigger, &adqt::widgets::AdButton::clicked, this,
                    [this, trigger = group.trigger]() {
                        activateDrawingItem(
                            trigger->property("screenshotToolbarItemId").toString());
                    });
        }
        if (group.trigger == nullptr) {
            continue;
        }
        group.trigger->show();
        layout->addWidget(group.trigger);
        m_drawingToolGroups.push_back(group);
        refreshDrawingToolGroup(static_cast<int>(m_drawingToolGroups.size()) - 1);
        hasContent = true;
        separated = false;
    }

    if (m_options.showRecordingControls) {
        const bool hasRecordingActions = std::any_of(
            m_actionToolsLayout.positions.cbegin(), m_actionToolsLayout.positions.cend(),
            [](const QStringList& position) {
                return !position.isEmpty() && !std::any_of(position.cbegin(), position.cend(),
                                                           toolbar_layout::isSeparator);
            });
        if (hasContent && hasRecordingActions) {
            addSeparator();
        }
        addRecordingControls(layout);
        updateToolbarGeometry();
        if (notify) {
            emit visibleContentChanged();
        }
        return;
    }

    const bool configurableResultActions =
        m_options.actionToolsLayoutKind ==
            snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools ||
        m_options.actionToolsLayoutKind ==
            snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const bool configurableCancel = m_options.actionToolsLayoutKind ==
                                    snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const bool configurableConfirm =
        m_options.actionToolsLayoutKind ==
        snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools;
    const QVector<adqt::widgets::AdButton*> actionSources{
        m_tableButton,
        m_markdownButton,
        m_latexButton,
        m_htmlButton,
        m_screenRecordButton,
        m_pinButton,
        m_pinWindowButton,
        m_ocrButton,
        m_textTranslationButton,
        m_scrollingScreenshotButton,
        m_printButton,
        m_airDropButton,
        m_saveButton,
        m_imageEditingButton,
        m_quickSaveButton,
        configurableResultActions ? m_copyButton : nullptr,
        configurableCancel ? m_cancelButton : nullptr,
        configurableConfirm ? m_confirmButton : nullptr,
    };
    for (adqt::widgets::AdButton* source : actionSources) {
        if (source != nullptr) {
            source->hide();
            source->setProperty("screenshotToolbarPositionItems", QStringList{});
        }
    }

    bool stripToolsAdded = false;
    const auto addStripTools = [&] {
        for (auto* button : m_imageEditingStripButtons)
            addFixedWidget(button);
        stripToolsAdded = true;
    };
    bool hasActionPositions = false;
    bool actionSeparatorPending = false;
    auto actionPositions = m_actionToolsLayout.positions;
    const QString save = QStringLiteral("save-as-file");
    if (m_scrollingFileOnly && m_saveButton &&
        std::ranges::none_of(actionPositions,
                             [&save](const auto& items) { return items.contains(save); }))
        actionPositions.push_back({save});
    if (m_pinButton && m_options.actionToolsLayoutKind ==
                           snow_shot::storage::ScreenshotToolbarLayoutKind::PinnedActionTools) {
        // Image Editing shares the pinned layout, but adds its own fixed pin action.
        const auto recognition = std::find_if(
            actionPositions.cbegin(), actionPositions.cend(), [](const auto& position) {
                return position.contains(QStringLiteral("text-recognition"));
            });
        actionPositions.insert(recognition == actionPositions.cend() ? actionPositions.cbegin()
                                                                     : recognition,
                               QStringList{QStringLiteral("pin-to-screen")});
    }
    for (const QStringList& position : std::as_const(actionPositions)) {
        if (std::any_of(position.cbegin(), position.cend(), toolbar_layout::isSeparator)) {
            actionSeparatorPending = true;
            continue;
        }
        const auto stack = toolbar_layout::stackPresentation(
            position, [this, configurableResultActions](const QString& itemId) {
                return toolbar_layout::actionDescriptor(itemId) != nullptr &&
                       !(m_options.saveButtonWithResultActions && !configurableResultActions &&
                         (itemId == QStringLiteral("save-as-file") ||
                          itemId == QStringLiteral("quick-save"))) &&
                       actionToolAvailable(itemId);
            });
        const QStringList& availableItemIds = stack.itemIds;
        if (availableItemIds.isEmpty()) {
            continue;
        }
        if (actionSeparatorPending) {
            addSeparator();
            actionSeparatorPending = false;
        }
        if (!hasActionPositions && hasContent) {
            addSeparator();
        }
        if (!stripToolsAdded && availableItemIds.contains(QStringLiteral("table-recognition"))) {
            addStripTools();
        }
        if (hasContent && !separated) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }

        if (auto* trigger = createActionToolGroup(availableItemIds)) {
            trigger->show();
            layout->addWidget(trigger, 0, Qt::AlignBottom);
        }
        hasContent = true;
        separated = false;
        hasActionPositions = true;
    }

    // Keep the editor tools available even when recognition is hidden or unavailable.
    if (!stripToolsAdded) {
        addStripTools();
    }

    QVector<QWidget*> resultActions{
        configurableCancel ? nullptr : m_cancelButton,
        m_options.saveButtonWithResultActions && !configurableResultActions
            ? createActionToolGroup({QStringLiteral("upload-to-cloud"), QStringLiteral("airdrop"),
                                     QStringLiteral("print"), QStringLiteral("quick-save"),
                                     QStringLiteral("save-as-file")})
            : nullptr,
        configurableResultActions ? nullptr : m_copyButton,
        configurableConfirm ? nullptr : m_confirmButton,
        m_globalCanvasLaserPointerButton,
        m_globalCanvasClickThroughButton,
        m_globalCanvasExitButton,
    };
    resultActions.erase(std::remove(resultActions.begin(), resultActions.end(), nullptr),
                        resultActions.end());
    if (!resultActions.isEmpty() && hasContent) {
        addSeparator();
    }
    for (QWidget* widget : resultActions) {
        if (widget == m_confirmButton && m_options.separatorBeforeConfirm && !separated) {
            addSeparator();
        }
        addFixedWidget(widget);
    }
    if (m_options.showTrailingDragHandle) {
        m_mainPanel->addTrailingDragHandle();
    }

    if (m_activeTool.has_value() && !drawingToolItemId(*m_activeTool).isEmpty()) {
        selectDrawingToolGroupEntry(*m_activeTool);
        setActiveToolButton(drawingToolEntryButton(*m_activeTool));
    } else if (m_activeTool.has_value()) {
        selectDynamicEntryTool(*m_activeTool);
        setActiveToolButton(actionToolEntryButton(actionToolItemId(*m_activeTool)));
    }

    if (m_scaleScope != nullptr)
        m_scaleScope->applyCurrentScaleToSubtree(m_mainPanel);
    updateToolbarGeometry();
    if (notify) {
        emit visibleContentChanged();
    }
}

bool ScreenshotToolPalette::addMainToolButtons(const Options& options, QBoxLayout* layout) {
    if (layout == nullptr) {
        return false;
    }

    bool hasButton = false;
    bool separated = false;
    const auto addButton = [this, layout, &hasButton, &separated](adqt::widgets::AdButton* button) {
        if (button == nullptr) {
            return;
        }
        if (hasButton && !separated) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        layout->addWidget(button);
        hasButton = true;
        separated = false;
    };
    const auto addSeparator = [this, &hasButton, &separated]() {
        if (hasButton && !separated) {
            addMainToolbarSeparator();
            separated = true;
        }
    };

    if (options.showMoveTool) {
        if (options.moveToolPresentation ==
            ScreenshotToolPalette::MoveToolPresentation::ResizeWindow) {
            m_moveButton = addToolButton("Resize window", custom_outlined_icons::ToolMove());
            applyPinToScreenShortcutTooltip(m_moveButton, QStringLiteral("Resize window"),
                                            QStringLiteral("resize_window"));
        } else if (options.moveToolPresentation == MoveToolPresentation::Pan) {
            m_moveButton = addToolButton("Pan", custom_outlined_icons::ToolMove());
        } else {
            m_moveButton = addToolButton("Edit selection", custom_outlined_icons::ToolMove());
            applyScreenshotShortcutTooltip(m_moveButton, QStringLiteral("Edit selection"),
                                           QStringLiteral("move_tool"));
        }
        addButton(m_moveButton);
        connect(m_moveButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Move); });
    }

    if (options.showSelectTool) {
        m_selectButton = addToolButton("Select elements", custom_outlined_icons::ToolSelect());
        addButton(m_selectButton);
        connect(m_selectButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Select); });
    }

    if (options.showShapeTool && (options.separatorAfterSelect || options.separatorBeforeShape)) {
        addSeparator();
    }

    if (options.showShapeTool) {
        m_shapeButton = addToolButton("Shape", custom_outlined_icons::ToolRectangle());
        addButton(m_shapeButton);
        connect(m_shapeButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Shape); });
    }

    if (options.showSpeechBubbleTool) {
        m_speechBubbleButton =
            addToolButton("Speech bubble", custom_outlined_icons::ToolSpeechBubble());
        m_speechBubbleButton->setObjectName(QStringLiteral("screenshotSpeechBubbleButton"));
        addButton(m_speechBubbleButton);
        connect(m_speechBubbleButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::SpeechBubble); });
    }

    if (options.showArrowTool) {
        m_arrowButton = addToolButton("Arrow", custom_outlined_icons::ToolArrow());
        m_arrowButton->setObjectName(QStringLiteral("screenshotArrowButton"));
        addButton(m_arrowButton);
        connect(m_arrowButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Arrow); });
    }
    if (options.showAngleTool) {
        m_angleButton = addToolButton("Angle annotation", custom_outlined_icons::AngleAnnotation());
        m_angleButton->setObjectName(QStringLiteral("screenshotAngleButton"));
        addButton(m_angleButton);
        connect(m_angleButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Angle); });
    }
    if (options.showBracketTool) {
        m_bracketButton =
            addToolButton("Symbol annotation", custom_outlined_icons::BracketAnnotation());
        m_bracketButton->setObjectName(QStringLiteral("screenshotBracketButton"));
        addButton(m_bracketButton);
        connect(m_bracketButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Bracket); });
    }
    if (options.showDistanceTool) {
        m_distanceButton =
            addToolButton("Distance annotation", custom_outlined_icons::DistanceAnnotation());
        m_distanceButton->setObjectName(QStringLiteral("screenshotDistanceButton"));
        addButton(m_distanceButton);
        connect(m_distanceButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Distance); });
    }
    if (options.showLineTool) {
        m_lineButton = addToolButton("Line", custom_outlined_icons::ToolLine());
        m_lineButton->setObjectName(QStringLiteral("screenshotLineButton"));
        addButton(m_lineButton);
        connect(m_lineButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Line); });
    }

    if (options.showBrushTool) {
        m_brushButton = addToolButton("Brush", custom_outlined_icons::ToolFreeDraw());
        addButton(m_brushButton);
        connect(m_brushButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Brush); });
    }

    if (options.showHighlightTool || options.showRectangleHighlightTool ||
        options.showBrushHighlightTool) {
        m_highlighterButton = addToolButton("Highlight", custom_outlined_icons::ToolHighlight());
        m_highlighterButton->setObjectName(QStringLiteral("screenshotHighlighterButton"));
        addButton(m_highlighterButton);
        connect(m_highlighterButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::BrushHighlight); });
    }
    if (options.showMagnifierTool) {
        m_magnifierButton = addToolButton("Magnifier", custom_outlined_icons::ToolMagnifier());
        m_magnifierButton->setObjectName(QStringLiteral("screenshotMagnifierButton"));
        addButton(m_magnifierButton);
        connect(m_magnifierButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Magnifier); });
    }
    if (options.showSpotlightTool) {
        m_spotlightButton = addToolButton("Spotlight", custom_outlined_icons::ToolSpotlight());
        m_spotlightButton->setObjectName(QStringLiteral("screenshotSpotlightButton"));
        addButton(m_spotlightButton);
        connect(m_spotlightButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Spotlight); });
    }

    if (options.showTextTool) {
        m_textButton = addToolButton("Text", custom_outlined_icons::ToolText());
        addButton(m_textButton);
        connect(m_textButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Text); });
    }

    if (options.showSequenceNumberTool) {
        m_sequenceNumberButton =
            addToolButton("Sequence number", custom_outlined_icons::ToolSerialNumber());
        addButton(m_sequenceNumberButton);
        connect(m_sequenceNumberButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::SequenceNumber); });
    }

    if (options.showFilterTool) {
        m_filterButton = addToolButton("Mosaic", custom_outlined_icons::ToolFilter());
        addButton(m_filterButton);
        connect(m_filterButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::BrushFilter); });
    }

    if (options.showEraserTool) {
        m_eraserButton = addToolButton("Eraser", custom_outlined_icons::ToolEraser());
        m_eraserButton->setObjectName(QStringLiteral("screenshotEraserButton"));
        addButton(m_eraserButton);
        connect(m_eraserButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Eraser); });
    }

    if (options.showWatermarkTool) {
        m_watermarkButton = addToolButton("Watermark", custom_outlined_icons::ToolWatermark());
        m_watermarkButton->setObjectName(QStringLiteral("screenshotWatermarkButton"));
        addButton(m_watermarkButton);
        connect(m_watermarkButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateToolFromToolbar(Tool::Watermark); });
    }

    if (options.showHistoryActions) {
        addSeparator();
        static_cast<void>(addMainHistoryButtons(options, layout));
    }

    return hasButton;
}

void ScreenshotToolPalette::setHistoryState(const SnowCanvasHistoryState& state) {
    m_canvasHistoryState = state;
    updateHistoryActionAvailability();
}

void ScreenshotToolPalette::setImageEditingMode(ImageEditingMode mode) {
    for (std::size_t i = 0; i < m_imageEditingStripButtons.size(); ++i) {
        if (auto* button = m_imageEditingStripButtons[i]) {
            const bool active = mode == kImageEditingStripButtons[i].mode;
            button->setChecked(active);
            setScreenshotToolPaletteButtonActive(button, active);
        }
    }
}

void ScreenshotToolPalette::updateHistoryActionAvailability() {
    if (m_undoButton != nullptr) {
        m_undoButton->setEnabled(historyActionEnabled(QStringLiteral("undo")));
    }
    if (m_redoButton != nullptr) {
        m_redoButton->setEnabled(historyActionEnabled(QStringLiteral("redo")));
    }
    for (int index = 0; index < m_drawingToolGroups.size(); ++index) {
        if (m_drawingToolGroups.at(index).itemIds.contains(QStringLiteral("undo")) ||
            m_drawingToolGroups.at(index).itemIds.contains(QStringLiteral("redo"))) {
            refreshDrawingToolGroup(index);
        }
    }
}

void ScreenshotToolPalette::updateTextRecognitionBusy() {
    const bool translationActive = m_activeTool == Tool::TextTranslation;
    if (m_ocrButton != nullptr) {
        m_ocrButton->setBusy(m_ocrBusy && !translationActive);
    }
    if (m_textTranslationButton != nullptr) {
        m_textTranslationButton->setBusy(m_textTranslationStreaming ||
                                         (translationActive && m_ocrBusy));
    }
    refreshActionToolGroups();
}

bool ScreenshotToolPalette::addMainHistoryButtons(const Options& options, QBoxLayout* layout) {
    if (!options.showHistoryActions || layout == nullptr) {
        return false;
    }

    m_undoButton = addActionButton("Undo", outlined_icons::Undo());
    m_redoButton = addActionButton("Redo", outlined_icons::Redo());
    applyScreenshotShortcutTooltip(m_undoButton, QStringLiteral("Undo"), QStringLiteral("undo"));
    applyScreenshotShortcutTooltip(m_redoButton, QStringLiteral("Redo"), QStringLiteral("redo"));
    m_undoButton->setObjectName(QStringLiteral("screenshotUndoButton"));
    m_redoButton->setObjectName(QStringLiteral("screenshotRedoButton"));
    m_undoButton->setEnabled(false);
    m_redoButton->setEnabled(false);
    layout->addWidget(m_undoButton);
    addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
    layout->addWidget(m_redoButton);
    connect(m_undoButton, &adqt::widgets::AdButton::clicked, this,
            [this]() { activateDrawingItem(QStringLiteral("undo")); });
    connect(m_redoButton, &adqt::widgets::AdButton::clicked, this,
            [this]() { activateDrawingItem(QStringLiteral("redo")); });
    return true;
}

bool ScreenshotToolPalette::addMainSecondaryButtons(const Options& options, QBoxLayout* layout) {
    if (layout == nullptr) {
        return false;
    }

    bool hasButton = false;
    const auto addButton = [this, layout, &hasButton](adqt::widgets::AdButton* button) {
        if (button == nullptr) {
            return;
        }
        if (hasButton) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        layout->addWidget(button);
        hasButton = true;
    };

    if (options.showImageEditingStripTools) {
        static_assert(std::size(kImageEditingStripButtons) ==
                      std::tuple_size_v<decltype(m_imageEditingStripButtons)>);
        for (std::size_t i = 0; i < m_imageEditingStripButtons.size(); ++i) {
            const auto& definition = kImageEditingStripButtons[i];
            auto* button = addToolButton(definition.text, definition.icon({}));
            button->setObjectName(definition.objectName);
            button->setCheckable(true);
            button->setCheckedUsesActiveStyle(false);
            m_imageEditingStripButtons[i] = button;
            addButton(button);
            connect(button, &adqt::widgets::AdButton::clicked, this,
                    [this, mode = definition.mode](bool checked) {
                        if (checked)
                            emit imageEditingStripToolRequested(mode);
                        else
                            activateDefaultToolbarTool();
                    });
        }
    }

    if ((options.showTableTool && snow_shot::app::edition::tableRecognition) &&
        (options.showQrTool && snow_shot::app::edition::qrRecognition)) {
        m_tableButton =
            addToolButton("Table recognition", custom_outlined_icons::TableRecognition());
        applyScreenshotShortcutTooltip(m_tableButton, QStringLiteral("Table recognition"),
                                       QStringLiteral("table_recognition"));
        m_tableButton->setObjectName(QStringLiteral("screenshotTableQrButton"));
        m_tableButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_tableButton);

        m_tableQrPopover = createScreenshotToolPaletteOptionPopoverShell(
            m_tableButton, this, [this]() { ensureActionToolGroupPopover(m_tableButton); },
            [this]() { releaseActionToolGroupPopover(m_tableButton); });
        m_tableButton->installEventFilter(this);
        connect(m_tableButton, &adqt::widgets::AdButton::clicked, this, [this]() {
            activateActionTool(m_tableButton->property("screenshotToolbarItemId").toString());
        });
        refreshTableQrTrigger();
        updateTableQrBusy();
    } else if ((options.showTableTool && snow_shot::app::edition::tableRecognition)) {
        m_tableQrEntryTool = Tool::Table;
        m_tableButton =
            addToolButton("Table recognition", custom_outlined_icons::TableRecognition());
        applyScreenshotShortcutTooltip(m_tableButton, QStringLiteral("Table recognition"),
                                       QStringLiteral("table_recognition"));
        m_tableButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_tableButton);
        connect(m_tableButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("table-recognition")); });
    } else if ((options.showQrTool && snow_shot::app::edition::qrRecognition)) {
        m_tableQrEntryTool = Tool::Qr;
        m_tableButton = addToolButton("Barcode recognition", outlined_icons::Qrcode());
        applyScreenshotShortcutTooltip(m_tableButton, QStringLiteral("Barcode recognition"),
                                       QStringLiteral("qr_code_recognition"));
        m_tableButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_tableButton);
        connect(m_tableButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("barcode-recognition")); });
    }

    if (options.showTableTool && snow_shot::app::edition::documentRecognition) {
        m_documentButton =
            addToolButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Document recognition"),
                          custom_outlined_icons::DocumentRecognition());
        m_documentButton->setObjectName(QStringLiteral("screenshotDocumentRecognitionButton"));
        m_documentButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_documentButton);
        connect(m_documentButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("document-recognition")); });
    }

    if ((options.showImageConversionTools && snow_shot::app::edition::imageConversion)) {
        m_latexButton =
            addToolButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "LaTeX formula recognition"),
                          adqt::icons::antd::outlined::Function());
        m_latexButton->setObjectName(QStringLiteral("screenshotLatexRecognitionButton"));
        connect(m_latexButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("latex-recognition")); });
        m_markdownButton =
            addToolButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Convert to Markdown"),
                          custom_outlined_icons::Markdown());
        m_markdownButton->setObjectName(QStringLiteral("screenshotConvertToMarkdownButton"));
        m_htmlButton = addToolButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Convert to HTML"),
                                     custom_outlined_icons::Html());
        m_htmlButton->setObjectName(QStringLiteral("screenshotConvertToHtmlButton"));
        for (auto* button : {m_markdownButton, m_htmlButton, m_latexButton}) {
            button->setBusyIndicatorPresentation(
                adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
            addButton(button);
        }
        connect(m_markdownButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("convert-to-markdown")); });
        connect(m_htmlButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("convert-to-html")); });
    }

    if (options.showScreenRecordButton) {
        m_screenRecordButton =
            addToolButton("Record screen", custom_outlined_icons::RecordScreen());
        applyScreenshotShortcutTooltip(m_screenRecordButton, QStringLiteral("Record screen"),
                                       QStringLiteral("video_recording"));
        addButton(m_screenRecordButton);
        connect(m_screenRecordButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("record-screen")); });
    }

    if (!options.showRecordingControls && (options.actions & PinAction) != 0) {
        m_pinButton = addActionButton("Pin to screen", custom_outlined_icons::PinToScreen());
        applyScreenshotShortcutTooltip(m_pinButton, QStringLiteral("Pin to screen"),
                                       QStringLiteral("pin_to_screen"));
        m_pinButton->setObjectName(QStringLiteral("screenshotPinToScreenButton"));
        addButton(m_pinButton);
        connect(m_pinButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("pin-to-screen")); });
        if (snow_shot::app::editionActionToolAvailable(QStringLiteral("pin-window-to-screen"))) {
            m_pinWindowButton =
                addActionButton("Pin window to screen", custom_outlined_icons::PinWindowToScreen());
            applyScreenshotShortcutTooltip(m_pinWindowButton,
                                           QStringLiteral("Pin window to screen"),
                                           QStringLiteral("pin_window_to_screen"));
            m_pinWindowButton->setObjectName(QStringLiteral("screenshotPinWindowToScreenButton"));
            addButton(m_pinWindowButton);
            connect(m_pinWindowButton, &adqt::widgets::AdButton::clicked, this,
                    [this]() { activateActionTool(QStringLiteral("pin-window-to-screen")); });
        }
    }

    if (options.showOcrTool) {
        m_ocrButton = addToolButton("Text recognition", custom_outlined_icons::TextRecognition());
        applyScreenshotShortcutTooltip(m_ocrButton, QStringLiteral("Text recognition"),
                                       QStringLiteral("text_recognition"));
        m_ocrButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_ocrButton);
        connect(m_ocrButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("text-recognition")); });
    }

    if ((options.showTextTranslationTool && snow_shot::app::edition::textTranslation)) {
        m_textTranslationButton = addToolButton("Text translation", outlined_icons::Translation());
        applyScreenshotShortcutTooltip(m_textTranslationButton, QStringLiteral("Text translation"),
                                       QStringLiteral("text_translation"));
        m_textTranslationButton->setObjectName(QStringLiteral("screenshotTextTranslationButton"));
        m_textTranslationButton->installEventFilter(this);
        m_textTranslationButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        addButton(m_textTranslationButton);
        connect(m_textTranslationButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("text-translation")); });
    }

    if (options.showScrollingScreenshotTool) {
        m_scrollingScreenshotButton =
            addToolButton("Scrolling screenshot", custom_outlined_icons::ScrollingScreenshot());
        applyScreenshotShortcutTooltip(m_scrollingScreenshotButton,
                                       QStringLiteral("Scrolling screenshot"),
                                       QStringLiteral("scrolling_screenshot"));
        m_scrollingScreenshotButton->setObjectName(
            QStringLiteral("screenshotScrollingScreenshotButton"));
        addButton(m_scrollingScreenshotButton);
        connect(m_scrollingScreenshotButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("scrolling-screenshot")); });
    }

    if (options.showSaveButton && !options.saveButtonWithResultActions) {
        if (options.showAirDropButton &&
            snow_shot::app::editionActionToolAvailable(QStringLiteral("airdrop"))) {
            m_airDropButton = addActionButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "AirDrop"),
                                              custom_outlined_icons::AirDrop());
            m_airDropButton->setObjectName(QStringLiteral("screenshotAirDropButton"));
            m_airDropButton->hide();
            connect(m_airDropButton, &adqt::widgets::AdButton::clicked, this,
                    [this] { activateActionTool(QStringLiteral("airdrop")); });
        }
        m_printButton = addActionButton("Print", outlined_icons::Printer());
        applyScreenshotShortcutTooltip(m_printButton, QStringLiteral("Print"),
                                       QStringLiteral("print"));
        m_printButton->setObjectName(QStringLiteral("screenshotPrintButton"));
        m_printButton->hide();
        connect(m_printButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("print")); });
        m_quickSaveButton = addActionButton("Quick save", custom_outlined_icons::QuickSave());
        applyScreenshotShortcutTooltip(m_quickSaveButton, QStringLiteral("Quick save"),
                                       QStringLiteral("quick_save"));
        m_quickSaveButton->setObjectName(QStringLiteral("screenshotQuickSaveButton"));
        m_quickSaveButton->hide();
        connect(m_quickSaveButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("quick-save")); });
        m_cloudUploadButton =
            addActionButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Upload to cloud"),
                            outlined_icons::CloudUpload());
        m_cloudUploadButton->setObjectName(QStringLiteral("screenshotCloudUploadButton"));
        m_cloudUploadButton->hide();
        applyScreenshotShortcutTooltip(m_cloudUploadButton, QStringLiteral("Upload to cloud"),
                                       QStringLiteral("upload_to_cloud"));
        connect(m_cloudUploadButton, &adqt::widgets::AdButton::clicked, this,
                [this] { activateActionTool(QStringLiteral("upload-to-cloud")); });
        setCloudUploadBusy(m_cloudUploadBusy);
        m_saveButton = addActionButton("Save as file", custom_outlined_icons::Save());
        applyScreenshotShortcutTooltip(m_saveButton, QStringLiteral("Save as file"),
                                       QStringLiteral("save_as_file"));
        m_saveButton->setObjectName(QStringLiteral("screenshotSaveAsFileButton"));
        addButton(m_saveButton);
        connect(m_saveButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("save-as-file")); });
    }

    return hasButton;
}

std::optional<ScreenshotToolPalette::Tool>
ScreenshotToolPalette::drawingShortcutTool(const QString& toolId) {
    if (!toolId.isEmpty())
        for (const auto& tool : snow_shot::presentation::screenshotCanvasTools)
            if (tool.shortcut == toolId)
                return tool.paletteTool;
    return std::nullopt;
}

bool ScreenshotToolPalette::annotationOptionsActive() const {
    return m_activeTool && m_activeTool == m_activeStyleTool && m_styleToolbarTargetVisible &&
           m_activeStyleControlsWidget && !m_recordTrimPanel && !recordingDrawingBlocked();
}

QAbstractButton* ScreenshotToolPalette::nextAnnotationOptionButton() const {
    const auto* group = m_activeStyleControlsWidget->findChild<adqt::widgets::AdRadioButtonGroup*>(
        QStringLiteral("screenshotAnnotationOptionGroup"));
    const auto options = screenshotToolPaletteRadioOptions(group);
    if (options.size() < 2)
        return nullptr;

    const qsizetype current = options.indexOf(group->checkedButton());
    return options.at((current + 1) % options.size());
}

bool ScreenshotToolPalette::canActivateDrawingShortcut(const QString& toolId) const {
    if (toolId == snow_shot::shortcuts::kCycleAnnotationToolOptions) {
        return annotationOptionsActive() &&
               (m_activeTool == Tool::Distance ? m_styleControls->canCycleDistanceUnit()
                                               : nextAnnotationOptionButton() != nullptr);
    }
    if (toolId == QStringLiteral("reset_canvas")) {
        return canActivateToolShortcut(Tool::Eraser);
    }
    const auto tool = drawingShortcutTool(toolId);
    return tool.has_value() && canActivateToolShortcut(*tool);
}

bool ScreenshotToolPalette::activateDrawingShortcut(const QString& toolId) {
    if (toolId == snow_shot::shortcuts::kCycleAnnotationToolOptions) {
        if (!annotationOptionsActive())
            return false;
        if (m_activeTool == Tool::Distance)
            return m_styleControls->cycleDistanceUnit();
        if (auto* option = nextAnnotationOptionButton()) {
            option->click();
            return true;
        }
        return false;
    }
    if (toolId == QStringLiteral("reset_canvas")) {
        if (!canActivateDrawingShortcut(toolId)) {
            return false;
        }
        emit resetCanvasRequested();
        return true;
    }
    const auto tool = drawingShortcutTool(toolId);
    return tool.has_value() && activateToolShortcut(*tool);
}

bool ScreenshotToolPalette::activateToolShortcut(Tool tool) {
    const QString actionId = actionToolItemId(tool);
    // Named shortcuts select the same item as the corresponding toolbar menu option.
    return actionId.isEmpty() ? activateToolFromToolbar(tool, false)
                              : activateActionTool(actionId, false);
}

bool ScreenshotToolPalette::activateRememberedDrawingTool() {
    if (!toolbar_settings::DrawingSettings().rememberLastUsedTool()) {
        return false;
    }
    const QString itemId = toolbar_settings::ScreenshotToolbarSettings().lastDrawingTool();
    const toolbar_layout::Descriptor* descriptor =
        itemId.isEmpty() ? nullptr : toolbar_layout::descriptor(itemId);
    if (descriptor == nullptr) {
        return false;
    }
    const Tool tool = rememberedDrawingMode(drawingToolFromItem(descriptor->item));
    if (!drawingToolCanBeActivated(tool)) {
        return false;
    }
    if (m_activeTool.has_value() && *m_activeTool == tool) {
        return true;
    }
    activateDrawingTool(tool);
    return true;
}

bool ScreenshotToolPalette::canActivateScreenshotShortcut(const QString& actionId) {
    if (actionId == QStringLiteral("recapture")) {
        return m_options.enableMoveOptionsToolbar && m_activeTool == Tool::Move && !m_recaptureBusy;
    }
    if (actionId == QStringLiteral("undo") || actionId == QStringLiteral("redo")) {
        return canActivateHistoryItem(actionId);
    }
    if (actionId == QStringLiteral("move_tool")) {
        return canActivateToolShortcut(Tool::Move);
    }
    const auto* command = snow_shot::presentation::captureCommandForShortcut(actionId);
    return command && canActivateActionTool(command->item);
}

bool ScreenshotToolPalette::activateScreenshotShortcut(const QString& actionId) {
    if (!canActivateScreenshotShortcut(actionId))
        return false;
    if (actionId == QStringLiteral("recapture")) {
        emit recaptureRequested();
        return true;
    }
    if (actionId == QStringLiteral("undo") || actionId == QStringLiteral("redo")) {
        return activateDrawingItem(actionId);
    }
    if (actionId == QStringLiteral("move_tool")) {
        return activateToolShortcut(Tool::Move);
    }
    const auto* command = snow_shot::presentation::captureCommandForShortcut(actionId);
    return command && activateActionTool(command->item, false);
}

void ScreenshotToolPalette::addMainActionButtons(const Options& options, QBoxLayout* layout) {
    if (layout == nullptr) {
        return;
    }

    bool hasButton = false;
    bool separated = false;
    const auto addButton = [this, layout, &hasButton, &separated](adqt::widgets::AdButton* button) {
        if (button == nullptr) {
            return;
        }
        if (hasButton && !separated) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        layout->addWidget(button);
        hasButton = true;
        separated = false;
    };

    if (options.showGlobalCanvasActions) {
        m_globalCanvasLaserPointerButton =
            addToolButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Laser pointer"),
                          custom_outlined_icons::LaserPointer());
        m_globalCanvasLaserPointerButton->setObjectName(
            QStringLiteral("globalCanvasLaserPointerButton"));
        m_globalCanvasLaserPointerButton->setCheckable(true);
        m_globalCanvasLaserPointerButton->setCheckedUsesActiveStyle(false);
        connect(m_globalCanvasLaserPointerButton, &adqt::widgets::AdButton::toggled, this,
                [this](bool enabled) {
                    setScreenshotToolPaletteButtonActive(m_globalCanvasLaserPointerButton, enabled);
                });
        addButton(m_globalCanvasLaserPointerButton);
        connect(m_globalCanvasLaserPointerButton, &adqt::widgets::AdButton::clicked, this,
                &ScreenshotToolPalette::globalCanvasLaserPointerRequested);
        m_globalCanvasClickThroughButton =
            addToolButton("Click-through", custom_outlined_icons::Mouse());
        m_globalCanvasClickThroughButton->setObjectName(
            QStringLiteral("globalCanvasClickThroughButton"));
        m_globalCanvasClickThroughButton->setCheckable(true);
        m_globalCanvasClickThroughButton->setCheckedUsesActiveStyle(false);
        connect(m_globalCanvasClickThroughButton, &adqt::widgets::AdButton::toggled, this,
                [this](bool enabled) {
                    setScreenshotToolPaletteButtonActive(m_globalCanvasClickThroughButton, enabled);
                });
        addButton(m_globalCanvasClickThroughButton);
        connect(m_globalCanvasClickThroughButton, &adqt::widgets::AdButton::clicked, this,
                &ScreenshotToolPalette::globalCanvasClickThroughRequested);
        m_globalCanvasExitButton = addActionButton("Exit", outlined_icons::Close(), true);
        m_globalCanvasExitButton->setObjectName(QStringLiteral("globalCanvasExitButton"));
        addButton(m_globalCanvasExitButton);
        connect(m_globalCanvasExitButton, &adqt::widgets::AdButton::clicked, this,
                &ScreenshotToolPalette::globalCanvasExitRequested);
        refreshShortcutTooltips();
    }

    if ((options.actions & CancelAction) != 0) {
        m_cancelButton = addActionButton("Cancel screenshot", outlined_icons::Close(), true);
        applyScreenshotShortcutTooltip(m_cancelButton, QStringLiteral("Cancel screenshot"),
                                       QStringLiteral("cancel_screenshot"));
        addButton(m_cancelButton);
        connect(m_cancelButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("cancel")); });
    }

    if (options.showSaveButton && options.saveButtonWithResultActions) {
        if (options.showAirDropButton &&
            snow_shot::app::editionActionToolAvailable(QStringLiteral("airdrop"))) {
            m_airDropButton = addActionButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "AirDrop"),
                                              custom_outlined_icons::AirDrop());
            m_airDropButton->setObjectName(QStringLiteral("screenshotAirDropButton"));
            m_airDropButton->hide();
            connect(m_airDropButton, &adqt::widgets::AdButton::clicked, this,
                    [this] { activateActionTool(QStringLiteral("airdrop")); });
        }
        m_printButton = addActionButton("Print", outlined_icons::Printer());
        applyScreenshotShortcutTooltip(m_printButton, QStringLiteral("Print"),
                                       QStringLiteral("print"));
        m_printButton->setObjectName(QStringLiteral("screenshotPrintButton"));
        m_printButton->hide();
        connect(m_printButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("print")); });
        m_quickSaveButton = addActionButton("Quick save", custom_outlined_icons::QuickSave());
        applyScreenshotShortcutTooltip(m_quickSaveButton, QStringLiteral("Quick save"),
                                       QStringLiteral("quick_save"));
        m_quickSaveButton->setObjectName(QStringLiteral("screenshotQuickSaveButton"));
        m_quickSaveButton->hide();
        connect(m_quickSaveButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("quick-save")); });
        m_cloudUploadButton =
            addActionButton(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Upload to cloud"),
                            outlined_icons::CloudUpload());
        m_cloudUploadButton->setObjectName(QStringLiteral("screenshotCloudUploadButton"));
        m_cloudUploadButton->hide();
        applyScreenshotShortcutTooltip(m_cloudUploadButton, QStringLiteral("Upload to cloud"),
                                       QStringLiteral("upload_to_cloud"));
        connect(m_cloudUploadButton, &adqt::widgets::AdButton::clicked, this,
                [this] { activateActionTool(QStringLiteral("upload-to-cloud")); });
        setCloudUploadBusy(m_cloudUploadBusy);
        m_saveButton = addActionButton("Save as file", custom_outlined_icons::Save());
        applyScreenshotShortcutTooltip(m_saveButton, QStringLiteral("Save as file"),
                                       QStringLiteral("save_as_file"));
        m_saveButton->setObjectName(QStringLiteral("screenshotSaveAsFileButton"));
        addButton(m_saveButton);
        connect(m_saveButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("save-as-file")); });
    }

    if ((options.actions & CopyAction) != 0) {
        m_copyButton =
            addActionButton("Copy to clipboard", options.copyButtonWithNeutralIcon
                                                     ? outlined_icons::Copy()
                                                     : primaryIcon(outlined_icons::Copy()));
        applyScreenshotShortcutTooltip(m_copyButton, QStringLiteral("Copy to clipboard"),
                                       QStringLiteral("copy_to_clipboard"));
        addButton(m_copyButton);
        connect(m_copyButton, &adqt::widgets::AdButton::clicked, this,
                [this]() { activateActionTool(QStringLiteral("copy")); });
    }

    if (options.separatorBeforeConfirm && (options.actions & ConfirmAction) != 0 && hasButton) {
        addMainToolbarSeparator();
        separated = true;
    }

    if ((options.actions & ConfirmAction) != 0) {
        m_confirmButton = addActionButton("Confirm edit", primaryIcon(outlined_icons::Check()));
        if (options.showDrawingModeShortcutOnConfirm) {
            applyPinToScreenShortcutTooltip(m_confirmButton, QStringLiteral("Confirm edit"),
                                            QStringLiteral("drawing_mode"));
        }
        addButton(m_confirmButton);
        connect(m_confirmButton, &adqt::widgets::AdButton::clicked, this,
                &ScreenshotToolPalette::confirmRequested);
    }
}

SnowCanvasFilterStyle& ScreenshotToolPalette::filterStyleForEditor(const FilterEditor& editor) {
    return editor.tool == Tool::BrushFilter ? m_styleControls->styleState().brushFilterStyle
                                            : m_styleControls->styleState().rectangleFilterStyle;
}

void ScreenshotToolPalette::synchronizeFilterModeGroups(Tool tool) {
    if (tool != Tool::AutoFilter && tool != Tool::RectangleFilter && tool != Tool::BrushFilter) {
        return;
    }

    for (adqt::widgets::AdRadioButtonGroup* group : m_filterModeGroups) {
        if (group != nullptr) {
            group->setCheckedId(static_cast<int>(tool));
        }
    }
}

void ScreenshotToolPalette::refreshFilterEditorMetrics(FilterEditor& editor) {
    ScreenshotToolPaletteButtonMetrics metrics = styleButtonMetrics(m_physicalScale);
    metrics.scope = editor.controls;
    ScreenshotToolPaletteSelectEditor typeSelectEditor;
    typeSelectEditor.select = editor.typeSelect;
    configureScreenshotToolPaletteSelectEditor(typeSelectEditor, metrics);
    ScreenshotToolPaletteSliderEditor intensityEditor;
    intensityEditor.icon = editor.intensityIcon;
    intensityEditor.slider = editor.intensitySlider;
    intensityEditor.iconRef = custom_outlined_icons::Blur();
    intensityEditor.baseIconSize = COMPACT_SLIDER_ICON_SIZE;
    intensityEditor.baseSliderWidth = COMPACT_SLIDER_WIDTH;
    configureScreenshotToolPaletteSliderEditor(intensityEditor, metrics);
}

void ScreenshotToolPalette::refreshFilterEditorState(FilterEditor& editor, bool refreshWidth) {
    const SnowCanvasFilterStyle& style = filterStyleForEditor(editor);
    const quint32 mixed = m_styleControls->styleState().filterStyleMixed;
    const bool mixedType = (mixed & SnowCanvasFilterStylePropertyType) != 0;
    // Newly materialized controls must reflect the cached style even when the
    // next canvas state update contains no changed properties.
    if (editor.typeSelect != nullptr) {
        const QSignalBlocker blocker(editor.typeSelect);
        if (mixedType) {
            editor.typeSelect->setCurrentIndex(-1);
        } else {
            editor.typeSelect->setCurrentData(static_cast<int>(style.type),
                                              adqt::widgets::AdSelect::DefaultValueRole);
        }
    }
    if (editor.intensitySlider != nullptr) {
        const QSignalBlocker blocker(editor.intensitySlider);
        editor.intensitySlider->setValue(qRound(style.strength * 100.0));
        editor.intensitySlider->setAccessibleDescription(
            QStringLiteral("%1%").arg(editor.intensitySlider->value()));
        editor.intensitySlider->setProperty("mixed",
                                            (mixed & SnowCanvasFilterStylePropertyStrength) != 0);
        editor.intensitySlider->setEnabled((mixed & SnowCanvasFilterStyleMixedContainsSmartErase) ==
                                               0 &&
                                           (mixedType || filterTypeSupportsIntensity(style.type)));
    }
    updateFilterIntensityIcon(editor);
    if (refreshWidth && editor.tool == Tool::BrushFilter) {
        updateBrushFilterStrokeWidthControls();
    }
}

QWidget* ScreenshotToolPalette::createStyleModeSelector(
    QWidget* parent, const QString& objectName, const QVector<StyleModeOption>& options,
    Tool initialTool, QVector<adqt::widgets::AdRadioButtonGroup*>& groups) {
    ScreenshotToolPaletteRadioEditorConfig config;
    config.objectName = objectName;
    config.initialId = static_cast<int>(initialTool);
    config.cycleWithAnnotationShortcut = true;
    for (const StyleModeOption& option : options) {
        config.options.push_back({
            static_cast<int>(option.tool),
            option.tooltip,
            option.icon,
        });
    }
    const ScreenshotToolPaletteRadioEditor editor =
        createScreenshotToolPaletteRadioEditor(parent, config, styleButtonMetrics(m_physicalScale));
    connect(editor.group, &QButtonGroup::idClicked, this, [this](int id) {
        const Tool tool = static_cast<Tool>(id);
        recordUserDrawingToolIntent(tool);
        setActiveTool(tool);
        switch (tool) {
        case Tool::RectangleHighlight:
            emit highlightRequested();
            break;
        case Tool::BrushHighlight:
            emit brushHighlightRequested();
            break;
        case Tool::AutoFilter:
            emit autoFilterRequested();
            break;
        case Tool::RectangleFilter:
            emit rectangleFilterRequested();
            break;
        case Tool::BrushFilter:
            emit brushFilterRequested();
            break;
        case Tool::Eraser:
            emit eraserRequested();
            break;
        case Tool::RectangleEraser:
            emit rectangleEraserRequested();
            break;
        case Tool::BrushEraser:
            emit brushEraserRequested();
            break;
        default:
            break;
        }
    });
    groups.append(editor.group);
    return editor.container;
}

ScreenshotToolPalette::FilterEditor
ScreenshotToolPalette::createFilterEditor(const FilterEditorConfig& config) {
    const Tool tool = config.tool;
    ScreenshotToolPaletteFilterCallbacks callbacks;
    callbacks.setType = [this, tool](int typeValue) {
        FilterEditor& target = tool == Tool::BrushFilter  ? m_brushFilterEditor
                               : tool == Tool::AutoFilter ? m_autoFilterEditor
                                                          : m_filterEditor;
        SnowCanvasFilterStyle& style = filterStyleForEditor(target);
        style.type = static_cast<SnowCanvasFilterType>(typeValue);
        if (target.intensitySlider != nullptr) {
            target.intensitySlider->setEnabled(filterTypeSupportsIntensity(style.type));
        }
        updateFilterIntensityIcon(target);
        notifyFilterStyleChanged(style, SnowCanvasFilterStylePropertyType);
    };
    callbacks.setStrength = [this](double strength) { setFilterStrength(strength); };
    const auto setBrushFilterWidth = [this, tool](double width) {
        if (tool == Tool::BrushFilter)
            setBrushFilterStrokeWidth(width);
    };
    callbacks.setStrokeWidth = setBrushFilterWidth;
    callbacks.cycleStrokeWidth = [this, setBrushFilterWidth]() {
        setBrushFilterWidth(m_styleControls->styleState().brushFilterStyle.strokeWidth + 1.0);
    };

    ScreenshotToolPaletteFilterFamilyConfig familyConfig;
    familyConfig.allowSmartErase = tool != Tool::AutoFilter;
    familyConfig.controlsObjectName = config.controlsObjectName;
    familyConfig.typeSelectObjectName = config.typeSelectObjectName;
    familyConfig.intensityIconObjectName = config.intensityIconObjectName;
    familyConfig.intensitySliderObjectName = config.intensitySliderObjectName;
    familyConfig.includeStrokeWidth = config.includeStrokeWidth;
    familyConfig.initialStrokeWidth =
        config.tool == Tool::BrushFilter
            ? m_styleControls->styleState().brushFilterStyle.strokeWidth
            : m_styleControls->styleState().rectangleFilterStyle.strokeWidth;

    ScreenshotToolPaletteStyleFamilyHost host;
    host.registerRowLayout = [this](QBoxLayout* layout) {
        m_styleControlLayouts.push_back(layout);
    };
    host.addGroupSeparator = [this](QBoxLayout* layout) {
        addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
        layout->addWidget(createStyleToolbarSeparator(layout->parentWidget()));
        addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    };
    host.addGroupSpacing = [this](QBoxLayout* layout) {
        return addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    };
    host.createModeSelector =
        [this, &modeGroups = m_filterModeGroups](
            QWidget* parent, const QString& objectName, int initialId,
            const QVector<ScreenshotToolPaletteStyleModeSelectorOption>& options) {
            QVector<StyleModeOption> modes;
            modes.reserve(options.size());
            for (const ScreenshotToolPaletteStyleModeSelectorOption& option : options) {
                modes.push_back({option.tooltip, option.icon, static_cast<Tool>(option.id)});
            }
            return createStyleModeSelector(parent, objectName, modes, static_cast<Tool>(initialId),
                                           modeGroups);
        };
    host.rowItemSpacing = scaledMetric(STYLE_ITEM_SPACING);
    const ScreenshotToolPaletteFilterFamilyResult familyResult = m_styleControls->buildFilterFamily(
        familyConfig, callbacks, m_rectangleStylePanel, host, styleButtonMetrics(m_physicalScale));

    FilterEditor editor;
    editor.tool = config.tool;
    editor.controls = familyResult.controls;
    editor.typeSelect = familyResult.typeSelect;
    editor.intensityIcon = familyResult.intensityIcon;
    editor.intensitySlider = familyResult.intensitySlider;
    refreshFilterEditorMetrics(editor);
    return editor;
}

void ScreenshotToolPalette::createSecondaryToolbarShell() {
    if (m_selectActionPanel != nullptr) {
        return;
    }
    m_selectActionPanel = createPanel(this, QStringLiteral("screenshotSelectActionPanel"));
    if (auto* frame = qobject_cast<QFrame*>(m_selectActionPanel)) {
        m_panelFrames.push_back(frame);
        updatePanelMetrics(frame);
    }
    m_selectActionLayout = new QHBoxLayout(m_selectActionPanel);
    m_styleControlLayouts.push_back(m_selectActionLayout);
    m_selectActionLayout->setContentsMargins(
        scaledPanelMargins(TOOLBAR_PANEL_HORIZONTAL_MARGIN, TOOLBAR_PANEL_VERTICAL_MARGIN,
                           screenshot_action_toolbar::ControlSize));
    m_selectActionLayout->setSpacing(0);

    m_rectangleStylePanel = createPanel(this, QStringLiteral("screenshotRectangleStylePanel"));
    if (auto* frame = qobject_cast<QFrame*>(m_rectangleStylePanel)) {
        m_panelFrames.push_back(frame);
        updatePanelMetrics(frame);
    }
    m_rectangleStyleLayout = new QVBoxLayout(m_rectangleStylePanel);
    m_rectangleStyleLayout->setContentsMargins(scaledPanelMargins(
        STYLE_PANEL_HORIZONTAL_MARGIN, STYLE_PANEL_VERTICAL_MARGIN, STYLE_BUTTON_SIZE));
    m_rectangleStyleLayout->setSpacing(0);

    if (m_rootLayout != nullptr) {
        m_rootLayout->addWidget(m_selectActionPanel, 0, Qt::AlignRight);
        m_rootLayout->addWidget(m_rectangleStylePanel, 0, Qt::AlignRight);
    }
    m_selectActionPanel->hide();
    m_rectangleStylePanel->hide();
}

void ScreenshotToolPalette::createRecordingExportSettingsToolbar() {
    if (m_recordExportSettingsPanel != nullptr) {
        return;
    }

    m_recordExportSettingsPanel =
        createPanel(this, QStringLiteral("screenRecordingExportSettingsPanel"));
    if (auto* frame = qobject_cast<QFrame*>(m_recordExportSettingsPanel)) {
        m_panelFrames.push_back(frame);
        updatePanelMetrics(frame);
    }
    auto* layout = new QHBoxLayout(m_recordExportSettingsPanel);
    m_recordExportSettingsLayout = layout;
    // This persistent row owns its spacing through applyScaledToolbarMetrics().
    // Drawing layout profiles are discarded on tool eviction, so registering
    // this row there would leave generated gaps behind and add more on reuse.
    layout->setContentsMargins(scaledPanelMargins(STYLE_PANEL_HORIZONTAL_MARGIN,
                                                  STYLE_PANEL_VERTICAL_MARGIN, STYLE_BUTTON_SIZE));
    layout->setSpacing(scaledMetric(STYLE_ITEM_SPACING));

    ScreenshotToolPaletteSelectEditorConfig formatConfig;
    formatConfig.objectName = QStringLiteral("screenRecordingOutputFormat");
    formatConfig.baseWidth = RECORDING_FORMAT_MIN_WIDTH;
    formatConfig.popupMatchSelectWidth = false;
    m_recordOutputFormatSelect =
        createScreenshotToolPaletteSelectEditor(m_recordExportSettingsPanel, formatConfig,
                                                styleButtonMetrics(m_physicalScale))
            .select;
    m_recordOutputFormatSelect->setSizeAdjustPolicy(
        adqt::widgets::AdSelect::SizeAdjustPolicy::AdjustToCurrentText);
    layout->addWidget(m_recordOutputFormatSelect);

    const auto addSeparator = [this, layout](const QString& objectName) {
        addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
        QFrame* separator = createStyleToolbarSeparator(m_recordExportSettingsPanel);
        separator->setObjectName(objectName);
        m_recordExportSettingsSeparators.push_back(separator);
        layout->addWidget(separator);
        addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    };
    addSeparator(QStringLiteral("screenRecordingExportFormatSeparator"));

    const auto addEffectLabel = [this, layout](const QString& objectName) {
        auto* label = new QLabel(m_recordExportSettingsPanel);
        label->setObjectName(objectName);
        label->setAlignment(Qt::AlignCenter);
        layout->addWidget(label);
        return label;
    };

    const auto createPicker = [this, layout](const QString& objectName,
                                             const QString& accessibleName, const QColor& color) {
        auto* picker = snow_shot::presentation::createScreenshotToolPaletteColorPicker(
            m_recordExportSettingsPanel, accessibleName, color, true, false, {});
        picker->setObjectName(objectName);
        picker->setPopupLayerMode(adqt::widgets::AdColorPicker::PopupLayerMode::QtTool);
        picker->setSize(adqt::widgets::AdColorPicker::Size::Middle);
        picker->setFormat(adqt::widgets::AdColorPicker::Format::Hex);
        picker->setFormatSelectorEnabled(true);
        snow_shot::presentation::createScreenshotToolPaletteColorPickerTrigger(
            picker, accessibleName, color, styleButtonMetrics(m_physicalScale));
        layout->addWidget(picker);
        return picker;
    };

    const auto addPresets = [this, layout](adqt::widgets::AdColorPicker* picker, int alpha,
                                           const char* tooltipPattern,
                                           const char* transparentTooltip) {
        auto presets =
            std::make_unique<snow_shot::presentation::ScreenshotToolPaletteColorPresets>();
        QVector<QColor> colors{QColor(QStringLiteral("#f5222d")), QColor(QStringLiteral("#52c41a")),
                               QColor(QStringLiteral("#1677ff")),
                               QColor(QStringLiteral("#fadb14"))};
        for (QColor& color : colors) {
            color.setAlpha(alpha);
        }
        colors.prepend(QColor(0, 0, 0, 0));
        presets->build(
            layout, m_recordExportSettingsPanel, this, colors,
            [tooltipPattern, transparentTooltip](const QColor& color) {
                return color.alpha() == 0
                           ? ScreenshotToolPaletteTranslationText(transparentTooltip)
                           : ScreenshotToolPaletteTranslationText(tooltipPattern).arg(color.name());
            },
            picker->value().solidColor,
            [picker](const QColor& color) {
                picker->commitValue(adqt::widgets::AdColorValue::solid(color));
            },
            styleButtonMetrics(m_physicalScale));
        for (int index = 0; index < presets->buttons().size(); ++index) {
            presets->buttons().at(index)->setObjectName(picker->objectName() +
                                                        QStringLiteral("Preset%1").arg(index));
        }
        return presets;
    };

    m_recordMouseTrailIcon = addEffectLabel(QStringLiteral("screenRecordingMouseTrailIcon"));
    m_recordMouseTrailColorPicker =
        createPicker(QStringLiteral("screenRecordingMouseTrailColor"),
                     QStringLiteral("Mouse trail color"), m_recordingMouseTrailColor);
    m_recordMouseTrailColorPresets =
        addPresets(m_recordMouseTrailColorPicker, 255, "Mouse trail color %1",
                   "Mouse trail color transparent");
    addSeparator(QStringLiteral("screenRecordingExportTrailSeparator"));

    m_recordMouseClickIcon = addEffectLabel(QStringLiteral("screenRecordingMouseClickIcon"));
    refreshRecordingMouseEffectIcons();
    m_recordMouseClickColorPicker =
        createPicker(QStringLiteral("screenRecordingMouseClickColor"),
                     QStringLiteral("Mouse click color"), m_recordingMouseClickColor);
    m_recordMouseClickColorPresets =
        addPresets(m_recordMouseClickColorPicker, 128, "Mouse click color %1",
                   "Mouse click color transparent");
    addSeparator(QStringLiteral("screenRecordingExportClickSeparator"));

    m_recordCursorButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecordingCursor(),
        styleButtonMetrics(m_physicalScale));
    m_recordCursorButton->setObjectName(QStringLiteral("screenRecordingShowCursor"));
    layout->addWidget(m_recordCursorButton);
    m_recordCursorPopover = new adqt::widgets::AdPopover(m_recordCursorButton);
    m_recordCursorPopover->setObjectName(QStringLiteral("screenRecordingCursorPopover"));
    m_recordCursorPopover->setSourceWidget(m_recordCursorButton);
    m_recordCursorPopover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    // Open downward like the color pickers in the same export row; overflow
    // auto-adjustment still flips the popup when the screen edge is nearby.
    m_recordCursorPopover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_recordCursorPopover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_recordCursorPopover->setContentFactory(
        [this]() -> QWidget* {
            auto* content = new QWidget;
            content->setObjectName(QStringLiteral("screenRecordingCursorOptions"));
            auto* options = new QVBoxLayout(content);
            options->setContentsMargins(0, 0, 0, 0);
            options->setSpacing(scaledMetric(8));
            m_recordHighlightCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordClicksCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordScrollingCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordHighlightCheckbox->setObjectName(
                QStringLiteral("screenRecordingMouseHighlight"));
            m_recordClicksCheckbox->setObjectName(
                QStringLiteral("screenRecordingRecordMouseClicks"));
            m_recordScrollingCheckbox->setObjectName(
                QStringLiteral("screenRecordingRecordMouseScrolling"));
            options->addWidget(m_recordHighlightCheckbox);
            options->addWidget(m_recordClicksCheckbox);
            options->addWidget(m_recordScrollingCheckbox);
            refreshRecordingMouseOptions();
            connect(m_recordHighlightCheckbox, &QAbstractButton::toggled, this, [this](bool value) {
                setRecordingMouseHighlightEnabled(value);
                emit recordingMouseHighlightEnabledChanged(value);
            });
            connect(m_recordClicksCheckbox, &QAbstractButton::toggled, this, [this](bool value) {
                setRecordingRecordMouseClicks(value);
                emit recordingRecordMouseClicksChanged(value);
            });
            connect(m_recordScrollingCheckbox, &QAbstractButton::toggled, this, [this](bool value) {
                setRecordingRecordMouseScrolling(value);
                emit recordingRecordMouseScrollingChanged(value);
            });
            return content;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);

    m_recordKeyboardButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecordingKeyboard(),
        styleButtonMetrics(m_physicalScale));
    m_recordKeyboardButton->setObjectName(QStringLiteral("screenRecordingShowKeyboard"));
    layout->addWidget(m_recordKeyboardButton);
    m_recordKeyboardButton->setFocusPolicy(Qt::StrongFocus);
    m_recordKeyboardPopover = new adqt::widgets::AdPopover(m_recordKeyboardButton);
    m_recordKeyboardPopover->setObjectName(QStringLiteral("screenRecordingKeyboardPopover"));
    m_recordKeyboardPopover->setSourceWidget(m_recordKeyboardButton);
    m_recordKeyboardPopover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_recordKeyboardPopover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_recordKeyboardPopover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_recordKeyboardPopover->setContentFactory(
        [this]() -> QWidget* {
            auto* content = new QWidget;
            content->setObjectName(QStringLiteral("screenRecordingKeyboardOptions"));
            auto* options = new QVBoxLayout(content);
            options->setContentsMargins(0, 0, 0, 0);
            options->setSpacing(scaledMetric(8));
            m_recordNumberKeysCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordLettersAndSymbolsCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordControlKeysCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordPreserveKeyboardShortcutsCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordNumberKeysCheckbox->setObjectName(
                QStringLiteral("screenRecordingRecordNumberKeys"));
            m_recordLettersAndSymbolsCheckbox->setObjectName(
                QStringLiteral("screenRecordingRecordLettersAndSymbols"));
            m_recordControlKeysCheckbox->setObjectName(
                QStringLiteral("screenRecordingRecordControlKeys"));
            m_recordPreserveKeyboardShortcutsCheckbox->setObjectName(
                QStringLiteral("screenRecordingPreserveKeyboardShortcuts"));
            options->addWidget(m_recordNumberKeysCheckbox);
            options->addWidget(m_recordLettersAndSymbolsCheckbox);
            options->addWidget(m_recordControlKeysCheckbox);
            options->addWidget(m_recordPreserveKeyboardShortcutsCheckbox);
            refreshRecordingKeyboardOptions();
            connect(m_recordNumberKeysCheckbox, &QAbstractButton::toggled, this,
                    [this](bool value) {
                        setRecordingRecordNumberKeys(value);
                        emit recordingRecordNumberKeysChanged(value);
                    });
            connect(m_recordLettersAndSymbolsCheckbox, &QAbstractButton::toggled, this,
                    [this](bool value) {
                        setRecordingRecordLettersAndSymbols(value);
                        emit recordingRecordLettersAndSymbolsChanged(value);
                    });
            connect(m_recordControlKeysCheckbox, &QAbstractButton::toggled, this,
                    [this](bool value) {
                        setRecordingRecordControlKeys(value);
                        emit recordingRecordControlKeysChanged(value);
                    });
            connect(m_recordPreserveKeyboardShortcutsCheckbox, &QAbstractButton::toggled, this,
                    [this](bool value) {
                        setRecordingPreserveKeyboardShortcuts(value);
                        emit recordingPreserveKeyboardShortcutsChanged(value);
                    });
            installWheelFilters(this, content);
            emit materializedScope(content);
            return content;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);
    m_recordFollowMouseButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecordingFollowMouse(),
        styleButtonMetrics(m_physicalScale));
    m_recordFollowMouseButton->setObjectName(QStringLiteral("screenRecordingFollowMouse"));
    m_recordFollowMouseButton->setCheckable(true);
    m_recordFollowMouseButton->setCheckedUsesActiveStyle(false);
    m_recordFollowMouseButton->setFocusPolicy(Qt::StrongFocus);
    layout->addWidget(m_recordFollowMouseButton);
    connect(m_recordFollowMouseButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        if (m_recordingSession.state() != RecordingState::Idle || recordingBusy())
            return;
        setRecordingFollowMouseEnabled(!m_recordingFollowMouseEnabled);
        emit recordingFollowMouseEnabledChanged(m_recordingFollowMouseEnabled);
    });
    m_recordFollowMousePopover = new adqt::widgets::AdPopover(m_recordFollowMouseButton);
    m_recordFollowMousePopover->setObjectName(QStringLiteral("screenRecordingFollowMousePopover"));
    m_recordFollowMousePopover->setSourceWidget(m_recordFollowMouseButton);
    m_recordFollowMousePopover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_recordFollowMousePopover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_recordFollowMousePopover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_recordFollowMousePopover->setContentFactory(
        [this]() -> QWidget* {
            auto* content = new QWidget;
            content->setObjectName(QStringLiteral("screenRecordingFollowMouseOptions"));
            auto* options = new QVBoxLayout(content);
            options->setContentsMargins(0, 0, 0, 0);
            options->setSpacing(scaledMetric(8));
            m_recordFollowMouseSmoothMovementCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordFollowMouseSmoothMovementCheckbox->setObjectName(
                QStringLiteral("screenRecordingFollowMouseSmoothMovement"));
            m_recordFollowMouseReduceJitterCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordFollowMouseReduceJitterCheckbox->setObjectName(
                QStringLiteral("screenRecordingFollowMouseReduceJitter"));
            m_recordFollowMouseOptimizeFullScreenCheckbox = new adqt::widgets::AdCheckbox(content);
            m_recordFollowMouseOptimizeFullScreenCheckbox->setObjectName(
                QStringLiteral("screenRecordingFollowMouseOptimizeFullScreen"));
            options->addWidget(m_recordFollowMouseSmoothMovementCheckbox);
            options->addWidget(m_recordFollowMouseReduceJitterCheckbox);
            options->addWidget(m_recordFollowMouseOptimizeFullScreenCheckbox);
            refreshRecordingFollowMouseOptions();
            connect(m_recordFollowMouseSmoothMovementCheckbox, &QAbstractButton::toggled, this,
                    [this](bool enabled) {
                        m_recordingFollowMouseSmoothMovement = enabled;
                        emit recordingFollowMouseSmoothMovementChanged(enabled);
                    });
            connect(m_recordFollowMouseReduceJitterCheckbox, &QAbstractButton::toggled, this,
                    [this](bool enabled) {
                        m_recordingFollowMouseReduceJitter = enabled;
                        emit recordingFollowMouseReduceJitterChanged(enabled);
                    });
            connect(m_recordFollowMouseOptimizeFullScreenCheckbox, &QAbstractButton::toggled, this,
                    [this](bool enabled) {
                        m_recordingFollowMouseOptimizeFullScreen = enabled;
                        emit recordingFollowMouseOptimizeFullScreenChanged(enabled);
                    });
            installWheelFilters(this, content);
            emit materializedScope(content);
            return content;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);

    m_recordWebcamButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecordingCamera(),
        styleButtonMetrics(m_physicalScale));
    m_recordWebcamButton->setObjectName(QStringLiteral("screenRecordingWebcam"));
    m_recordWebcamButton->setFocusPolicy(Qt::StrongFocus);
    layout->addWidget(m_recordWebcamButton);
    connect(m_recordWebcamButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setRecordingWebcamEnabled(!m_recordingWebcamEnabled);
        emit recordingWebcamEnabledChanged(m_recordingWebcamEnabled);
    });
    m_recordWebcamPopover = new adqt::widgets::AdPopover(m_recordWebcamButton);
    m_recordWebcamPopover->setObjectName(QStringLiteral("screenRecordingWebcamPopover"));
    m_recordWebcamPopover->setSourceWidget(m_recordWebcamButton);
    m_recordWebcamPopover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_recordWebcamPopover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_recordWebcamPopover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_recordWebcamPopover->setContentFactory(
        [this]() -> QWidget* {
            auto* content = new QWidget;
            auto* options = new QVBoxLayout(content);
            options->setContentsMargins(0, 0, 0, 0);
            m_recordWebcamSquareRadio = new adqt::widgets::AdRadio(content);
            m_recordWebcamSquareRadio->setObjectName(QStringLiteral("screenRecordingWebcamSquare"));
            m_recordWebcamCircleRadio = new adqt::widgets::AdRadio(content);
            m_recordWebcamCircleRadio->setObjectName(QStringLiteral("screenRecordingWebcamCircle"));
            options->addWidget(m_recordWebcamSquareRadio);
            options->addWidget(m_recordWebcamCircleRadio);
            refreshRecordingWebcamOptions();
            setRecordingWebcamShape(m_recordingWebcamShape);
            connect(m_recordWebcamCircleRadio, &QAbstractButton::toggled, this,
                    [this](bool checked) {
                        m_recordingWebcamShape =
                            checked ? QStringLiteral("circle") : QStringLiteral("square");
                        emit recordingWebcamShapeChanged(m_recordingWebcamShape);
                    });
            installWheelFilters(this, content);
            emit materializedScope(content);
            return content;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);
    m_recordPostProcessingButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecordingPostProcessing(),
        styleButtonMetrics(m_physicalScale));
    m_recordPostProcessingButton->setObjectName(QStringLiteral("screenRecordingPostProcessing"));
    m_recordPostProcessingButton->setCheckable(true);
    m_recordPostProcessingButton->setChecked(m_recordPostProcessingEnabled);
    m_recordPostProcessingButton->setCheckedUsesActiveStyle(false);
    layout->addWidget(m_recordPostProcessingButton);
    connect(m_recordPostProcessingButton, &adqt::widgets::AdButton::toggled, this,
            [this](bool checked) {
                m_recordPostProcessingEnabled = checked;
                setScreenshotToolPaletteButtonActive(m_recordPostProcessingButton, checked);
                emit recordingPostProcessingEnabledChanged(checked);
            });
    m_recordPostProcessingPopover = new adqt::widgets::AdPopover(m_recordPostProcessingButton);
    m_recordPostProcessingPopover->setObjectName(
        QStringLiteral("screenRecordingPostProcessingPopover"));
    m_recordPostProcessingPopover->setSourceWidget(m_recordPostProcessingButton);
    m_recordPostProcessingPopover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_recordPostProcessingPopover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_recordPostProcessingPopover->setPopupLayerMode(
        adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_recordPostProcessingPopover->setContentFactory(
        [this]() -> QWidget* {
            auto* content = new QWidget;
            content->setObjectName(QStringLiteral("screenRecordingPostProcessingOptions"));
            auto* options = new QVBoxLayout(content);
            options->setContentsMargins(0, 0, 0, 0);
            options->setSpacing(scaledMetric(8));
            m_recordProgressBarRadio = new adqt::widgets::AdRadio(content);
            m_recordProgressBarRadio->setObjectName(
                QStringLiteral("screenRecordingShowProgressBar"));
            m_recordPlaybackTimeRadio = new adqt::widgets::AdRadio(content);
            m_recordPlaybackTimeRadio->setObjectName(
                QStringLiteral("screenRecordingShowPlaybackTime"));
            options->addWidget(m_recordProgressBarRadio);
            options->addWidget(m_recordPlaybackTimeRadio);
            refreshRecordingPostProcessingOptions();
            connect(m_recordPlaybackTimeRadio, &QAbstractButton::toggled, this,
                    [this](bool checked) {
                        m_recordPlaybackTimeSelected = checked;
                        emit recordingPostProcessingEffectChanged(recordingPostProcessingEffect());
                    });
            return content;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);
    addSeparator(QStringLiteral("screenRecordingExportSettingsSeparator"));
    m_recordDelayButton = createScreenshotToolPaletteRecordingDelayEditor(
        m_recordExportSettingsPanel, nullptr, custom_outlined_icons::RecorderDelay(),
        m_recordingStartDelaySeconds, styleButtonMetrics(m_physicalScale));
    m_recordDelayButton->setObjectName(QStringLiteral("screenRecordingStartDelaySeconds"));
    bindScreenshotToolPaletteNumericSlider(
        m_recordDelayButton,
        numericSliderConfig(QT_TR_NOOP("Recording start delay"), 0, 10, [this](int seconds) {
            setRecordingStartDelaySeconds(seconds);
            emit recordingStartDelaySecondsChanged(m_recordingStartDelaySeconds);
        }));
    layout->addWidget(m_recordDelayButton);
    // Text-style buttons do not derive their height from the shared metrics;
    // pin it so the export row stays a single control height (see the Settings
    // button below).
    m_recordDelayButton->setFixedHeight(scaledMetric(STYLE_BUTTON_SIZE));
    connect(m_recordDelayButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        // Mirror the corner radius editor: clicking restores the default delay.
        if (m_recordingStartDelaySeconds == 0) {
            return;
        }
        setRecordingStartDelaySeconds(0);
        emit recordingStartDelaySecondsChanged(m_recordingStartDelaySeconds);
    });
    m_recordSettingsButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, "Settings", custom_outlined_icons::RecordingRenderSettings(),
        styleButtonMetrics(m_physicalScale));
    m_recordSettingsButton->setObjectName(QStringLiteral("screenRecordingEffectSettings"));
    m_recordSettingsButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    layout->addWidget(m_recordSettingsButton);
    // applyScaledToolbarMetrics() is not reached during construction at scale 1.0,
    // so the button owns its initial height here.
    m_recordSettingsButton->setFixedHeight(scaledMetric(STYLE_BUTTON_SIZE));
    // The settings dialog is only ever shown from this button, and building it
    // dominated the recording window open path. Build it on demand instead.
    connect(m_recordSettingsButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        if (!ensureRecordingEffectSettingsModal()) {
            return;
        }
        m_recordSettingsModal->open();
    });
    m_recordPreferencesButton = createScreenshotToolPaletteStyleActionButton(
        m_recordExportSettingsPanel, "Screen recording settings", outlined_icons::Setting(),
        styleButtonMetrics(m_physicalScale));
    m_recordPreferencesButton->setObjectName(QStringLiteral("screenRecordingSettings"));
    layout->addWidget(m_recordPreferencesButton);
    connect(m_recordPreferencesButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::recordingSettingsRequested);
    connect(m_recordKeyboardButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setRecordingKeyboardVisible(!m_recordingKeyboardVisible);
        emit recordingKeyboardVisibleChanged(m_recordingKeyboardVisible);
    });

    connect(m_recordOutputFormatSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                const QString previous = m_recordingOutputFormat;
                setRecordingOutputFormat(value.toString());
                if (previous != m_recordingOutputFormat) {
                    emit recordingOutputFormatChanged(m_recordingOutputFormat);
                }
            });
    connect(m_recordMouseTrailColorPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid()) {
                    const QColor previous = m_recordingMouseTrailColor;
                    setRecordingMouseTrailColor(value.solidColor);
                    if (previous != m_recordingMouseTrailColor) {
                        emit recordingMouseTrailColorChanged(m_recordingMouseTrailColor);
                    }
                }
            });
    connect(m_recordMouseClickColorPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid()) {
                    const QColor previous = m_recordingMouseClickColor;
                    setRecordingMouseClickColor(value.solidColor);
                    if (previous != m_recordingMouseClickColor) {
                        emit recordingMouseClickColorChanged(m_recordingMouseClickColor);
                    }
                }
            });
    connect(m_recordCursorButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setRecordingCursorVisible(!m_recordingCursorVisible);
        emit recordingCursorVisibleChanged(m_recordingCursorVisible);
    });

    if (m_rootLayout != nullptr) {
        m_rootLayout->addWidget(m_recordExportSettingsPanel, 0, Qt::AlignRight);
    }
    m_recordExportSettingsPanel->hide();
    refreshRecordingExportSettingsText();
    updateRecordingExportSettingsControls();
    installWheelFilters(this, m_recordExportSettingsPanel);
}

bool ScreenshotToolPalette::ensureRecordingEffectSettingsModal() {
    if (m_recordSettingsModal != nullptr) {
        return true;
    }
    if (m_recordSettingsButton == nullptr) {
        return false;
    }
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.hydrate.recording_effect_settings");

    auto* modal = snow_shot::presentation::modal_window::create(
        this, m_recordSettingsOwnerWindow ? m_recordSettingsOwnerWindow.data() : window());
    // Publish the modal before building its content so a re-entrant call takes
    // the early return above instead of building a second dialog.
    m_recordSettingsModal = modal;
    modal->setObjectName(QStringLiteral("screenRecordingEffectSettingsModal"));
    modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok);
    connect(modal, &adqt::widgets::AdModal::finished, this,
            [this, modal](adqt::widgets::AdModal::DialogCode) {
                if (m_recordSettingsModal != modal) {
                    return;
                }
                // The popups are separate native windows; dismiss them before the
                // pickers go away with the modal.
                if (m_recordKeyboardBackgroundPicker != nullptr) {
                    if (m_recordHighlightColorPicker) {
                        m_recordHighlightColorPicker->setPopupVisible(false);
                    }
                    m_recordKeyboardBackgroundPicker->setPopupVisible(false);
                }
                if (m_recordKeyboardForegroundPicker != nullptr) {
                    m_recordKeyboardForegroundPicker->setPopupVisible(false);
                }
                if (m_recordHighlightColorPicker) {
                    m_recordHighlightColorPicker->setPopupVisible(false);
                }
                if (m_recordProgressBarColorPicker) {
                    m_recordProgressBarColorPicker->setPopupVisible(false);
                }
                m_recordProgressBarSizeInput = nullptr;
                m_recordProgressBarColorPicker = nullptr;
                m_recordHighlightColorPicker = nullptr;
                m_recordHighlightRadiusInput = nullptr;
                m_recordHighlightSwatch = nullptr;
                m_recordSettingsModal = nullptr;
                m_recordSettingsForm = nullptr;
                m_recordTrailDurationInput = nullptr;
                m_recordKeyboardSizeInput = nullptr;
                m_recordWebcamSizeInput = nullptr;
                m_recordKeyboardBackgroundPicker = nullptr;
                m_recordKeyboardForegroundPicker = nullptr;
                // finalizeClose() still inspects the modal after emitting finished,
                // so the deletion has to be deferred.
                modal->deleteLater();
            });

    // The form is owned by the modal, which parks it under its own top-level
    // window. It is deliberately outside the palette's materialized-scope wiring:
    // the modal owns its window, focus and wheel handling.
    auto* form = new adqt::widgets::AdForm;
    form->setObjectName(QStringLiteral("screenRecordingEffectSettingsForm"));
    namespace fields = snow_shot::presentation::components::form_fields;
    fields::configureForm(form);
    form->setScrollToFirstError(true);
    const auto addNumber = [form](const QString& name, const QString& label, const QString& key,
                                  int minimum, int maximum, int step, int value) {
        auto* input = new adqt::widgets::AdInputNumber(form);
        input->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        input->setObjectName(name);
        input->setMinimum(minimum);
        input->setMaximum(maximum);
        input->setSingleStep(step);
        input->setDecimals(0);
        input->setStepButtonLayout(adqt::widgets::AdInputNumber::StepButtonLayout::Compact);
        input->setValue(value);
        form->addField(label, input, key);
        return input;
    };
    m_recordTrailDurationInput =
        addNumber(QStringLiteral("screenRecordingMouseTrailDuration"), tr("Mouse trail duration"),
                  QStringLiteral("duration"), 100, 2000, 100, m_recordingMouseTrailDurationMs);
    m_recordTrailDurationInput->setWheelStepEnabled(true);
    m_recordWebcamSizeInput =
        addNumber(QStringLiteral("screenRecordingWebcamSize"), tr("Webcam size"),
                  QStringLiteral("webcamSize"), 50, 500, 1, m_recordingWebcamSize);
    connect(m_recordWebcamSizeInput, &adqt::widgets::AdInputNumber::valueChanged, this,
            [this](double value) {
                const int previous = m_recordingWebcamSize;
                setRecordingWebcamSize(qRound(value));
                if (previous != m_recordingWebcamSize)
                    emit recordingWebcamSizeChanged(m_recordingWebcamSize);
            });
    m_recordKeyboardSizeInput =
        addNumber(QStringLiteral("screenRecordingKeyboardSize"), tr("Keyboard size"),
                  QStringLiteral("keyboardSize"), 32, 128, 8, m_recordingKeyboardSize);
    connect(m_recordKeyboardSizeInput, &adqt::widgets::AdInputNumber::valueChanged, this,
            [this](double value) {
                const int previous = m_recordingKeyboardSize;
                setRecordingKeyboardSize(qRound(value));
                if (previous != m_recordingKeyboardSize) {
                    emit recordingKeyboardSizeChanged(m_recordingKeyboardSize);
                }
            });
    const auto addColorPicker = [form](const QString& name, const QString& label,
                                       const QString& key, const QColor& color) {
        auto* picker = new adqt::widgets::AdColorPicker(form);
        picker->setPopupPrewarmEnabled(false);
        picker->setObjectName(name);
        picker->setPopupLayerMode(adqt::widgets::AdColorPicker::PopupLayerMode::QtTool);
        picker->setAccessibleName(label);
        picker->setSize(adqt::widgets::AdColorPicker::Size::Middle);
        picker->setModeOptions({adqt::widgets::AdColorPicker::Mode::Solid});
        picker->setMode(adqt::widgets::AdColorPicker::Mode::Solid);
        picker->setAlphaChannelEnabled(true);
        picker->setTriggerTextVisible(true);
        picker->setFixedWidth(kRecordingSettingsColorPickerWidth);
        {
            const QSignalBlocker blocker(picker);
            picker->setValue(adqt::widgets::AdColorValue::solid(color));
        }
        form->addField(label, picker, key);
        return picker;
    };
    m_recordKeyboardBackgroundPicker = addColorPicker(
        QStringLiteral("screenRecordingKeyboardBackgroundColor"), tr("Keyboard background color"),
        QStringLiteral("background"), m_recordingKeyboardBackgroundColor);
    m_recordKeyboardForegroundPicker = addColorPicker(
        QStringLiteral("screenRecordingKeyboardForegroundColor"), tr("Keyboard foreground color"),
        QStringLiteral("foreground"), m_recordingKeyboardForegroundColor);
    m_recordHighlightColorPicker = addColorPicker(
        QStringLiteral("screenRecordingMouseHighlightColor"), tr("Mouse highlight color"),
        QStringLiteral("highlightColor"), m_recordingMouseHighlightColor);
    m_recordHighlightRadiusInput = addNumber(
        QStringLiteral("screenRecordingMouseHighlightRadius"), tr("Mouse highlight radius"),
        QStringLiteral("highlightRadius"), 8, 128, 1, m_recordingMouseHighlightRadius);
    connect(m_recordHighlightRadiusInput, &adqt::widgets::AdInputNumber::valueChanged, this,
            [this](double value) {
                const int previous = m_recordingMouseHighlightRadius;
                setRecordingMouseHighlightRadius(qRound(value));
                if (previous != m_recordingMouseHighlightRadius) {
                    emit recordingMouseHighlightRadiusChanged(m_recordingMouseHighlightRadius);
                }
            });
    m_recordHighlightSwatch = new QLabel(form);
    m_recordHighlightSwatch->setObjectName(QStringLiteral("screenRecordingMouseHighlightSwatch"));
    m_recordHighlightSwatch->setAccessibleName(tr("Mouse highlight preview"));
    form->addField(tr("Mouse highlight preview"), m_recordHighlightSwatch,
                   QStringLiteral("highlightPreview"));
    refreshRecordingHighlightSwatch();
    connect(m_recordHighlightColorPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid() &&
                    value.solidColor != m_recordingMouseHighlightColor) {
                    setRecordingMouseHighlightColor(value.solidColor);
                    emit recordingMouseHighlightColorChanged(m_recordingMouseHighlightColor);
                }
            });
    m_recordProgressBarSizeInput =
        addNumber(QStringLiteral("screenRecordingProgressBarSize"), tr("Progress bar size"),
                  QStringLiteral("progressBarSize"), 3, 32, 1, m_recordProgressBarSize);
    connect(m_recordProgressBarSizeInput, &adqt::widgets::AdInputNumber::valueChanged, this,
            [this](double value) {
                const int size = qRound(value);
                if (m_recordProgressBarSize != size) {
                    setRecordingProgressBarSize(size);
                    emit recordingProgressBarSizeChanged(m_recordProgressBarSize);
                }
            });
    m_recordProgressBarColorPicker =
        addColorPicker(QStringLiteral("screenRecordingProgressBarColor"), tr("Progress bar color"),
                       QStringLiteral("progressBarColor"), m_recordProgressBarColor);
    connect(m_recordProgressBarColorPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid()) {
                    setRecordingProgressBarColor(value.solidColor);
                    emit recordingProgressBarColorChanged(m_recordProgressBarColor);
                }
            });
    // AdForm rebuilds its layout on registration. Place the items once all fields exist.
    auto* grid = new QGridLayout;
    fields::configureTwoColumnGrid(grid);
    const auto place = [&](const QString& key, int row, int column) {
        auto* item = form->field(key);
        form->layout()->removeWidget(item);
        grid->addWidget(item, row, column, Qt::AlignTop);
    };
    place(QStringLiteral("duration"), 0, 0);
    place(QStringLiteral("webcamSize"), 1, 0);
    place(QStringLiteral("keyboardSize"), 2, 0);
    place(QStringLiteral("background"), 2, 1);
    place(QStringLiteral("foreground"), 3, 0);
    place(QStringLiteral("highlightColor"), 4, 0);
    place(QStringLiteral("highlightRadius"), 4, 1);
    place(QStringLiteral("highlightPreview"), 5, 0);
    place(QStringLiteral("progressBarSize"), 6, 0);
    place(QStringLiteral("progressBarColor"), 6, 1);
    static_cast<QVBoxLayout*>(form->layout())->addLayout(grid);
    modal->setPreferredWidth(snow_shot::presentation::kScreenRecordingSettingsWidth);
    modal->setContentWidget(new RecordingEffectSettingsScrollArea(form));
    modal->setInitialFocusWidget(m_recordTrailDurationInput);
    m_recordSettingsForm = form;
    connect(m_recordTrailDurationInput, &adqt::widgets::AdInputNumber::valueChanged, this,
            [this](double value) {
                const int previous = m_recordingMouseTrailDurationMs;
                setRecordingMouseTrailDurationMs(qRound(value));
                if (previous != m_recordingMouseTrailDurationMs) {
                    emit recordingMouseTrailDurationMsChanged(m_recordingMouseTrailDurationMs);
                }
            });
    connect(m_recordKeyboardBackgroundPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid() &&
                    value.solidColor != m_recordingKeyboardBackgroundColor) {
                    setRecordingKeyboardBackgroundColor(value.solidColor);
                    emit recordingKeyboardBackgroundColorChanged(
                        m_recordingKeyboardBackgroundColor);
                }
            });
    connect(m_recordKeyboardForegroundPicker, &adqt::widgets::AdColorPicker::valueChanged, this,
            [this](const adqt::widgets::AdColorValue& value) {
                if (value.isSolid() && value.solidColor.isValid() &&
                    value.solidColor != m_recordingKeyboardForegroundColor) {
                    setRecordingKeyboardForegroundColor(value.solidColor);
                    emit recordingKeyboardForegroundColorChanged(
                        m_recordingKeyboardForegroundColor);
                }
            });

    refreshRecordingEffectSettingsModalText();
    // Applies the session's editable state to the fresh form. close() inside is a
    // no-op here because the dialog has not been opened yet.
    updateRecordingExportSettingsControls();
    SNOW_SHOT_TOOLBAR_PERF_COUNTER("hydrate.recording_effect_settings");
    // Also visible to the recording startup benchmark, where this counter must
    // stay absent: opening the recording windows must not build the dialog.
    SNOW_SHOT_RECORDING_PERF_COUNTER("hydrate.recording_effect_settings", 1);
    return true;
}

void ScreenshotToolPalette::refreshRecordingEffectSettingsModalText() {
    if (m_recordSettingsForm == nullptr || m_recordSettingsModal == nullptr) {
        return;
    }
    m_recordHighlightColorPicker->setAccessibleName(tr("Mouse highlight color"));
    m_recordHighlightRadiusInput->setAccessibleName(tr("Mouse highlight radius"));
    m_recordHighlightRadiusInput->setSuffixText(tr("px"));
    m_recordSettingsForm->field(QStringLiteral("highlightRadius"))
        ->setLabel(tr("Mouse highlight radius"));
    m_recordHighlightSwatch->setAccessibleName(tr("Mouse highlight preview"));
    m_recordSettingsForm->field(QStringLiteral("highlightColor"))
        ->setLabel(tr("Mouse highlight color"));
    m_recordSettingsForm->field(QStringLiteral("highlightPreview"))
        ->setLabel(tr("Mouse highlight preview"));
    m_recordSettingsModal->setWindowTitle(tr("Effect settings"));
    m_recordSettingsModal->setAcceptText(
        QCoreApplication::translate("ScreenRecordingSettingsDialog", "Done"));
    m_recordWebcamSizeInput->setAccessibleName(tr("Webcam size"));
    m_recordWebcamSizeInput->setSuffixText(tr("px"));
    m_recordSettingsForm->field(QStringLiteral("webcamSize"))->setLabel(tr("Webcam size"));
    m_recordKeyboardSizeInput->setAccessibleName(tr("Keyboard size"));
    m_recordKeyboardSizeInput->setSuffixText(tr("px"));
    m_recordTrailDurationInput->setSuffixText(tr("ms"));
    m_recordTrailDurationInput->setAccessibleName(tr("Mouse trail duration"));
    m_recordKeyboardBackgroundPicker->setAccessibleName(tr("Keyboard background color"));
    m_recordKeyboardForegroundPicker->setAccessibleName(tr("Keyboard foreground color"));
    m_recordProgressBarSizeInput->setAccessibleName(tr("Progress bar size"));
    m_recordProgressBarSizeInput->setSuffixText(tr("px"));
    m_recordSettingsForm->field(QStringLiteral("progressBarSize"))
        ->setLabel(tr("Progress bar size"));
    m_recordProgressBarColorPicker->setAccessibleName(tr("Progress bar color"));
    m_recordSettingsForm->field(QStringLiteral("progressBarColor"))
        ->setLabel(tr("Progress bar color"));
    m_recordSettingsForm->field(QStringLiteral("keyboardSize"))->setLabel(tr("Keyboard size"));
    m_recordSettingsForm->field(QStringLiteral("duration"))->setLabel(tr("Mouse trail duration"));
    m_recordSettingsForm->field(QStringLiteral("background"))
        ->setLabel(tr("Keyboard background color"));
    m_recordSettingsForm->field(QStringLiteral("foreground"))
        ->setLabel(tr("Keyboard foreground color"));
}

void ScreenshotToolPalette::updateRecordingFormatMetrics() {
    if (m_recordOutputFormatSelect == nullptr) {
        return;
    }
    const int width = qMax(scaledMetric(RECORDING_FORMAT_MIN_WIDTH),
                           m_recordOutputFormatSelect->sizeHint().width());
    if (m_recordOutputFormatSelect->minimumWidth() == width) {
        return;
    }
    m_recordOutputFormatSelect->setFixedWidth(width);
    if (m_recordExportSettingsVisible && !m_scaleCommitActive) {
        updateToolbarGeometry();
        emit visibleContentChanged();
    }
}

void ScreenshotToolPalette::refreshRecordingExportSettingsText() {
    if (m_recordCursorButton != nullptr)
        m_recordCursorButton->setAccessibleName(tr("Show cursor in recording"));
    if (m_recordKeyboardButton != nullptr)
        m_recordKeyboardButton->setAccessibleName(tr("Show keystrokes in recording"));
    if (m_recordFollowMouseButton)
        m_recordFollowMouseButton->setAccessibleName(tr("Follow mouse"));
    if (m_recordWebcamButton)
        m_recordWebcamButton->setAccessibleName(tr("Record webcam"));
    if (m_recordPostProcessingButton != nullptr)
        m_recordPostProcessingButton->setAccessibleName(tr("Post-processing effects"));
    if (m_recordPreferencesButton != nullptr) {
        configureScreenshotToolPaletteTooltip(m_recordPreferencesButton,
                                              "Screen recording settings");
        m_recordPreferencesButton->setAccessibleName(tr("Screen recording settings"));
    }
    refreshRecordingMouseOptions();
    refreshRecordingKeyboardOptions();
    refreshRecordingFollowMouseOptions();
    refreshRecordingWebcamOptions();
    refreshRecordingPostProcessingOptions();
    if (m_recordSettingsButton != nullptr) {
        configureScreenshotToolPaletteTooltip(m_recordSettingsButton, "Settings");
        m_recordSettingsButton->setAccessibleName(tr("Settings"));
    }
    // The dialog is built on demand, so retranslation must not assume it exists.
    refreshRecordingEffectSettingsModalText();

    if (m_recordOutputFormatSelect == nullptr) {
        return;
    }
    const QSignalBlocker blocker(m_recordOutputFormatSelect);
    using namespace snow_shot::presentation;
    QVector<adqt::widgets::AdSelect::Option> formats;
    for (const auto& option : recordingExportFormats)
        formats.append({option.id.toString(), recordingFormatLabel(option.id)});
    formats.append({chooseRecordingFormatAtExport.toString(),
                    recordingFormatLabel(chooseRecordingFormatAtExport)});
    m_recordOutputFormatSelect->setOptions(formats);
    m_recordOutputFormatSelect->setCurrentValue(m_recordingOutputFormat);
    m_recordOutputFormatSelect->setToolTip(tr("Recording format"));
    m_recordOutputFormatSelect->setAccessibleName(tr("Recording format"));

    if (m_recordMouseTrailColorPicker != nullptr) {
        m_recordMouseTrailColorPicker->setAccessibleName(tr("Mouse trail color"));
    }
    if (m_recordMouseClickColorPicker != nullptr) {
        m_recordMouseClickColorPicker->setAccessibleName(tr("Mouse click color"));
    }
    configureScreenshotToolPaletteTooltip(m_recordMouseTrailIcon, "Mouse trail color");
    configureScreenshotToolPaletteTooltip(m_recordMouseClickIcon, "Mouse click color");
    updateRecordingFormatMetrics();
}

void ScreenshotToolPalette::setRecordingExportSettingsVisible(bool visible) {
    if (!visible) {
        for (auto* popover :
             {m_recordPostProcessingPopover, m_recordCursorPopover, m_recordKeyboardPopover,
              m_recordFollowMousePopover, m_recordWebcamPopover}) {
            if (popover)
                popover->hide();
        }
    }
    if (!visible && m_recordSettingsModal != nullptr) {
        m_recordSettingsModal->close();
    }
    if (m_recordExportSettingsVisible == visible) {
        return;
    }
    const bool clearDrawingTool =
        visible && m_options.recordingDrawingMode && m_activeTool.has_value();
    m_recordExportSettingsVisible = visible;
    if (clearDrawingTool) {
        // Retire drawing controls without publishing the temporary collapsed
        // layout. Placement must observe only the completed settings row.
        static_cast<void>(clearActiveToolState());
    }
    setScreenshotToolPaletteButtonActive(m_recordExportSettingsButton, visible);
    if (visible) {
        static_cast<void>(setSecondaryToolbarVisibility(false, false));
    } else {
        static_cast<void>(applyActiveToolSecondaryToolbarVisibility());
    }
    markLayoutDirty(true);
    updateToolbarGeometry();
    emit visibleContentChanged();
    emit recordingExportSettingsVisibleChanged(visible);
    if (clearDrawingTool) {
        emit selectRequested();
    }
}

void ScreenshotToolPalette::updateRecordingExportSettingsControls() {
    const bool editable = m_recordingSession.state() == RecordingState::Idle && !recordingBusy();
    const bool visualEditable =
        editable && snow_shot::presentation::recordingMedia(m_recordingOutputFormat) !=
                        snow_shot::presentation::RecordingMedia::AudioOnly;
    if (m_recordFollowMouseButton) {
        const QSignalBlocker blocker(m_recordFollowMouseButton);
        m_recordFollowMouseButton->setEnabled(visualEditable);
        m_recordFollowMouseButton->setChecked(m_recordingFollowMouseEnabled);
        setScreenshotToolPaletteButtonActive(m_recordFollowMouseButton,
                                             m_recordingFollowMouseEnabled);
    }
    if (m_recordWebcamButton) {
        m_recordWebcamButton->setEnabled(visualEditable);
        setScreenshotToolPaletteButtonActive(m_recordWebcamButton, m_recordingWebcamEnabled);
    }
    for (auto* popover :
         {m_recordPostProcessingPopover, m_recordCursorPopover, m_recordKeyboardPopover,
          m_recordFollowMousePopover, m_recordWebcamPopover}) {
        if (popover) {
            popover->setEnabled(visualEditable);
            if (!visualEditable)
                popover->hide();
        }
    }
    if (m_recordSettingsButton) {
        m_recordSettingsButton->setEnabled(visualEditable);
    }
    if (m_recordSettingsForm != nullptr) {
        m_recordSettingsForm->setDisabled(!visualEditable);
        if (!visualEditable) {
            if (m_recordHighlightColorPicker) {
                m_recordHighlightColorPicker->setPopupVisible(false);
            }
            m_recordKeyboardBackgroundPicker->setPopupVisible(false);
            m_recordKeyboardForegroundPicker->setPopupVisible(false);
            m_recordProgressBarColorPicker->setPopupVisible(false);
            // close() destroys the dialog and nulls every member above, so it has
            // to stay last in this block.
            m_recordSettingsModal->close();
        }
    }
    if (m_recordExportSettingsPanel != nullptr) {
        m_recordExportSettingsPanel->setEnabled(editable);
    }
    if (m_recordOutputFormatSelect != nullptr) {
        m_recordOutputFormatSelect->setDisabled(!editable);
    }
    if (m_recordMouseTrailColorPicker != nullptr) {
        m_recordMouseTrailColorPicker->setDisabled(!visualEditable);
        static_cast<ColorSwatchButton*>(m_recordMouseTrailColorPicker->triggerContent())
            ->setSwatchColor(m_recordingMouseTrailColor);
    }
    if (m_recordMouseClickColorPicker != nullptr) {
        m_recordMouseClickColorPicker->setDisabled(!visualEditable);
        static_cast<ColorSwatchButton*>(m_recordMouseClickColorPicker->triggerContent())
            ->setSwatchColor(m_recordingMouseClickColor);
    }
    if (m_recordMouseTrailColorPresets != nullptr) {
        m_recordMouseTrailColorPresets->update(m_recordingMouseTrailColor, false);
    }
    if (m_recordMouseClickColorPresets != nullptr) {
        m_recordMouseClickColorPresets->update(m_recordingMouseClickColor, false);
    }
    if (m_recordCursorButton != nullptr) {
        m_recordCursorButton->setEnabled(visualEditable);
        setScreenshotToolPaletteButtonActive(m_recordCursorButton, m_recordingCursorVisible);
    }
    if (m_recordKeyboardButton != nullptr) {
        m_recordKeyboardButton->setEnabled(visualEditable);
        setScreenshotToolPaletteButtonActive(m_recordKeyboardButton, m_recordingKeyboardVisible);
    }
    if (m_recordPostProcessingButton != nullptr) {
        m_recordPostProcessingButton->setEnabled(visualEditable);
        setScreenshotToolPaletteButtonActive(m_recordPostProcessingButton,
                                             m_recordPostProcessingButton->isChecked());
    }
}

void ScreenshotToolPalette::clearSecondaryResourceBindings() {
    m_styleEditorBindings.clear();
    m_styleControlLayouts.clear();
    if (m_selectActionLayout != nullptr) {
        m_styleControlLayouts.push_back(m_selectActionLayout);
    }
    m_styleSeparatorFrames.clear();
    for (QFrame* separator : std::as_const(m_recordExportSettingsSeparators)) {
        if (separator != nullptr) {
            m_styleSeparatorFrames.push_back(separator);
        }
    }
    m_panelFrames.clear();
    if (auto* frame = qobject_cast<QFrame*>(m_selectActionPanel)) {
        m_panelFrames.push_back(frame);
    }
    if (auto* frame = qobject_cast<QFrame*>(m_rectangleStylePanel)) {
        m_panelFrames.push_back(frame);
    }
    if (auto* frame = qobject_cast<QFrame*>(m_recordExportSettingsPanel)) {
        m_panelFrames.push_back(frame);
    }
    // Export Settings persists when drawing controls are evicted; retain its scale bindings.
    m_styleSpacingItems.erase(std::remove_if(m_styleSpacingItems.begin(), m_styleSpacingItems.end(),
                                             [this](const SpacingItem& item) {
                                                 return item.owner != m_recordExportSettingsPanel;
                                             }),
                              m_styleSpacingItems.end());
    m_styleLayoutProfiles.clear();
    m_styleMetricRevisions.clear();
    m_selectionActionControls.clear();
    m_selectionAlignControls.clear();
    m_selectionDistributeControls.clear();
    m_selectionActionSpacers.clear();
    m_textActionSpacers.clear();
    m_tableActionSpacers.clear();
    m_highlightModeGroups.clear();
    m_filterModeGroups.clear();
    m_eraserModeGroups.clear();

    m_filterEditor = {};
    m_brushFilterEditor = {};
    m_autoFilterEditor = {};
    m_fillRegionsSelect = nullptr;
    m_activeStyleControlsWidget = nullptr;
    m_activeStyleTool.reset();
    m_shapeStyleGroupSeparator = nullptr;
    m_shapeStyleGroupSeparatorLeadingSpacing = nullptr;
    m_shapeStyleGroupSeparatorTrailingSpacing = nullptr;

    m_selectionOpacityIcon = nullptr;
    m_selectionOpacitySlider = nullptr;
    m_drawTemplateSelect = nullptr;
    m_drawTemplateAddButton = nullptr;
    m_drawTemplateEmptyLabel = nullptr;
    m_drawTemplateRecords = {};
    m_pendingDrawTemplatePayload.clear();
    m_showOriginalImageButton = nullptr;
    m_showOriginalImageSpacing = nullptr;
    m_textEditButton = nullptr;
    m_textTranslateButton = nullptr;
    m_jumpToTranslationPageButton = nullptr;
    m_jumpToTranslationPageLeadingSpacer = nullptr;
    m_textResetButton = nullptr;
    m_textSettingsButton = nullptr;
    m_tableMergeButton = nullptr;
    m_tableSplitButton = nullptr;
    m_tableResetButton = nullptr;
    m_openSpreadsheetFileButton = nullptr;
    m_openSpreadsheetFileSeparator = nullptr;
    m_openDocumentFileButton = nullptr;
    m_openDocumentFileSeparator = nullptr;
    m_documentActionSpacers.clear();
    m_recognitionModelSelect = nullptr;
    m_recognitionModelSpacer = nullptr;
    m_textFormattingSelect = nullptr;
    m_textPunctuationSelect = nullptr;
    m_textRecognitionModelSelect = nullptr;
    m_textTargetLanguageSelect = nullptr;
    m_textTargetLanguageSpacer = nullptr;
    m_textTranslationServiceSelect = nullptr;
    m_textTranslationServiceSpacer = nullptr;
    finishScrollingSelectionMove();
    m_scrollingMoveHorizontalButton = nullptr;
    m_scrollingMoveVerticalButton = nullptr;
    m_scrollingRecognitionControls = nullptr;
    m_scrollingAutoScrollButton = nullptr;
    m_scrollingAutoScrollIntervalEditor = nullptr;
    m_scrollingCaptureInterfaceCheckbox = nullptr;
    m_scrollingVerticalButton = nullptr;
    m_scrollingHorizontalButton = nullptr;
    m_scrollingSplitButton = nullptr;
    m_scrollingEditButton = nullptr;

    m_rectangleStyleControlsWidget = nullptr;
    m_speechBubbleStyleControlsWidget = nullptr;
    m_moveActionControls = nullptr;
    m_layoutCompactionButton = nullptr;
    m_layoutSpacingEditor = nullptr;
    m_backgroundOpacityEditor = nullptr;
    emit selectionBackgroundPreviewVisibleChanged(false);
    m_selectionDisplayUnitGroup = nullptr;
    m_cursorButton = nullptr;
    m_hideSelectionToolbarButton = nullptr;
    m_recaptureButton = nullptr;
    m_showQrCodeButton = nullptr;
    m_addRegionButton = nullptr;
    m_subtractRegionButton = nullptr;
    m_lineStyleControlsWidget = nullptr;
    m_brushStyleControlsWidget = nullptr;
    m_arrowStyleControlsWidget = nullptr;
    m_distanceStyleControlsWidget = nullptr;
    m_angleStyleControlsWidget = nullptr;
    m_bracketStyleControlsWidget = nullptr;
    m_magnifierStyleControlsWidget = nullptr;
    m_highlightStyleControlsWidget = nullptr;
    m_brushHighlightStyleControlsWidget = nullptr;
    m_spotlightStyleControlsWidget = nullptr;
    m_textStyleControlsWidget = nullptr;
    m_sequenceNumberStyleControlsWidget = nullptr;
    m_filterStyleControlsWidget = nullptr;
    m_autoFilterStyleControlsWidget = nullptr;
    m_brushFilterStyleControlsWidget = nullptr;
    m_eraserStyleControlsWidget = nullptr;
    m_brushEraserStyleControlsWidget = nullptr;
    m_watermarkStyleControlsWidget = nullptr;
    m_spotlightOpacityIcon = nullptr;
    m_spotlightOpacitySlider = nullptr;

    m_actionFamilyStates.clear();
    m_styleFamilyStates.clear();
}

bool ScreenshotToolPalette::evictSecondaryToolbarContents(SecondaryToolbarEviction reason) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.evict_secondary_contents");
    if (m_releasingSecondaryResources ||
        (m_selectActionPanel == nullptr && m_rectangleStylePanel == nullptr)) {
        return false;
    }

    const bool hadContents =
        !m_actionFamilyStates.isEmpty() || !m_styleFamilyStates.isEmpty() ||
        (m_selectActionLayout != nullptr && m_selectActionLayout->count() > 0) ||
        (m_rectangleStyleLayout != nullptr && m_rectangleStyleLayout->count() > 0);
    if (!hadContents) {
        return false;
    }

    m_releasingSecondaryResources = true;

    QVector<QWidget*> widgets;
    const auto takeLayoutWidgets = [&widgets](QBoxLayout* layout) {
        if (layout == nullptr) {
            return;
        }
        const auto takeLayoutItems = [&widgets](auto&& self, QLayout* currentLayout) -> void {
            while (QLayoutItem* item = currentLayout->takeAt(0)) {
                if (QWidget* widget = item->widget()) {
                    widgets.push_back(widget);
                    delete item;
                } else if (QLayout* childLayout = item->layout()) {
                    self(self, childLayout);
                    // QLayout is itself the QLayoutItem returned by takeAt().
                    delete childLayout;
                } else {
                    delete item;
                }
            }
        };
        takeLayoutItems(takeLayoutItems, layout);
        layout->invalidate();
    };
    const bool endingCapture = reason == SecondaryToolbarEviction::CaptureEnd;
    // The idle toolbar reuses Move. Keep its row when it is the only materialized family.
    const bool keepMoveRow = endingCapture && m_activeTool == Tool::Move &&
                             m_moveOptionsToolbarVisible && m_moveActionControls != nullptr &&
                             m_actionFamilyStates.size() == 1 && m_styleFamilyStates.isEmpty();
    if (keepMoveRow) {
        widgets.push_back(m_moveActionControls);
    } else {
        m_styleReconcilePending = false;
        m_styleReconcileSource.reset();
        m_actionToolbarTargetVisible = false;
        m_styleToolbarTargetVisible = false;
        takeLayoutWidgets(m_selectActionLayout);
        takeLayoutWidgets(m_rectangleStyleLayout);
    }

    // Close popups while their editor components and callbacks are still valid. This also
    // balances text-edit popup interactions before any owner subtree is detached or destroyed.
    if (endingCapture) {
        // Close editors with deferred commits before dismissing dialogs that can move focus.
        for (QWidget* widget : std::as_const(widgets)) {
            for (auto* picker : widget->findChildren<adqt::widgets::AdColorPicker*>()) {
                picker->closePopupWithoutCommit();
            }
        }
        cancelScreenshotToolPaletteNumericSliders(m_selectActionPanel);
        cancelScreenshotToolPaletteNumericSliders(m_rectangleStylePanel);
        m_styleControls->cancelWatermarkEdits();
        const auto templateDialogs = {m_createDrawTemplateModal, m_deleteDrawTemplateModal};
        for (const auto& dialog : templateDialogs) {
            if (dialog) {
                dialog->reject();
            }
        }
    }
    const auto closeSelect = [endingCapture](adqt::widgets::AdSelect* select) {
        if (endingCapture) {
            select->releasePopupResources();
        } else {
            select->hidePopup();
        }
    };
    for (QWidget* widget : std::as_const(widgets)) {
        if (auto* select = qobject_cast<adqt::widgets::AdSelect*>(widget)) {
            closeSelect(select);
        }
        if (!endingCapture) {
            for (auto* picker : widget->findChildren<adqt::widgets::AdColorPicker*>()) {
                picker->setPopupVisible(false);
            }
        }
        for (auto* select : widget->findChildren<adqt::widgets::AdSelect*>()) {
            closeSelect(select);
        }
        for (auto* popover : widget->findChildren<adqt::widgets::AdPopover*>()) {
            if (endingCapture) {
                popover->releasePopupResources();
            } else {
                popover->hide();
            }
        }
    }
    m_styleControls->clearTextStylePopupInteractions();

    if (keepMoveRow) {
        m_releasingSecondaryResources = false;
        return false;
    }

    // Publish null palette bindings before destroying the child widget subtrees. Destruction can
    // synchronously invoke focus, popup, or layout callbacks. The style-component bindings stay
    // alive until after synchronous destruction so those callbacks cannot reach freed components.
    clearSecondaryResourceBindings();

    const auto releaseWidgets = [this](const QVector<QWidget*>& removedWidgets) {
        // Any of these widgets may be dispatching the very command that triggered
        // this eviction (a secondary-panel action button that ends or resets the
        // capture), so destruction must wait until the event loop; deleting here
        // would free a widget while its own mouseReleaseEvent is on the stack.
        // Detach each widget first: reparenting removes it from the palette's
        // QObject tree and hides it immediately, so child discovery and layout
        // see a consistent state without waiting for the deferred delete.
        for (QWidget* widget : removedWidgets) {
            if (m_destroying) {
                delete widget;
                continue;
            }
            widget->setParent(nullptr);
            // Reparenting only hides implicitly. A pending layout _q_showIfNotHidden call
            // can otherwise reopen this retired row as a top-level window before deletion,
            // stealing macOS focus and leaving the overlay's cursor inactive. Hide explicitly
            // after reparenting, which resets the explicit-show/hide attribute.
            widget->hide();
            widget->deleteLater();
        }
    };
    releaseWidgets(widgets);
    m_styleControls->releaseControlBindings();
    if (m_selectActionPanel != nullptr) {
        m_selectActionPanel->hide();
        m_selectActionPanel->updateGeometry();
    }
    if (m_rectangleStylePanel != nullptr) {
        m_rectangleStylePanel->hide();
        m_rectangleStylePanel->updateGeometry();
    }
    m_releasingSecondaryResources = false;
    markLayoutDirty(true);
    return true;
}

bool ScreenshotToolPalette::evictStyleToolbarContentsExcept(QWidget* retainedControls,
                                                            Tool retainedTool,
                                                            bool finishReconcile) {
    if (m_releasingSecondaryResources || m_rectangleStyleLayout == nullptr) {
        return false;
    }

    QVector<StyleEditorBinding> retainedBindings;
    QVector<QWidget*> removedRows;
    for (const StyleEditorBinding& binding : std::as_const(m_styleEditorBindings)) {
        if (binding.controls == retainedControls) {
            retainedBindings.push_back(binding);
            continue;
        }
        if (binding.controls != nullptr && !removedRows.contains(binding.controls)) {
            removedRows.push_back(binding.controls);
        }
        for (Tool tool : binding.tools) {
            m_styleFamilyStates.remove(static_cast<int>(tool));
        }
    }
    if (removedRows.isEmpty()) {
        if (finishReconcile) {
            m_styleControls->finishStyleReconcile(static_cast<int>(retainedTool));
        }
        return false;
    }
    m_releasingSecondaryResources = true;
    for (QWidget* row : std::as_const(removedRows)) {
        const auto colorPickers = row->findChildren<adqt::widgets::AdColorPicker*>();
        for (adqt::widgets::AdColorPicker* picker : colorPickers) {
            picker->setPopupVisible(false);
        }
        const auto selects = row->findChildren<adqt::widgets::AdSelect*>();
        for (adqt::widgets::AdSelect* select : selects) {
            select->setPopupVisible(false);
        }
        const auto popovers = row->findChildren<adqt::widgets::AdPopover*>();
        for (adqt::widgets::AdPopover* popover : popovers) {
            popover->hide();
        }
    }
    m_styleControls->clearTextStylePopupInteractions();
    const auto belongsToRemovedRow = [&removedRows](const QObject* object) {
        for (const QObject* current = object; current != nullptr; current = current->parent()) {
            if (std::any_of(removedRows.cbegin(), removedRows.cend(),
                            [current](const QWidget* row) { return row == current; })) {
                return true;
            }
        }
        return false;
    };
    m_styleLayoutProfiles.erase(std::remove_if(m_styleLayoutProfiles.begin(),
                                               m_styleLayoutProfiles.end(),
                                               [&removedRows](const StyleLayoutProfile& profile) {
                                                   return removedRows.contains(profile.owner);
                                               }),
                                m_styleLayoutProfiles.end());
    m_styleControlLayouts.erase(
        std::remove_if(m_styleControlLayouts.begin(), m_styleControlLayouts.end(),
                       [&removedRows](QBoxLayout* layout) {
                           return layout == nullptr || removedRows.contains(layout->parentWidget());
                       }),
        m_styleControlLayouts.end());
    m_styleSeparatorFrames.erase(std::remove_if(m_styleSeparatorFrames.begin(),
                                                m_styleSeparatorFrames.end(), belongsToRemovedRow),
                                 m_styleSeparatorFrames.end());
    m_styleSpacingItems.erase(std::remove_if(m_styleSpacingItems.begin(), m_styleSpacingItems.end(),
                                             [&removedRows](const SpacingItem& item) {
                                                 return item.owner == nullptr ||
                                                        removedRows.contains(item.owner);
                                             }),
                              m_styleSpacingItems.end());
    m_highlightModeGroups.erase(
        std::remove_if(m_highlightModeGroups.begin(), m_highlightModeGroups.end(),
                       [&belongsToRemovedRow](adqt::widgets::AdRadioButtonGroup* group) {
                           return belongsToRemovedRow(group);
                       }),
        m_highlightModeGroups.end());
    m_eraserModeGroups.erase(
        std::remove_if(m_eraserModeGroups.begin(), m_eraserModeGroups.end(),
                       [&belongsToRemovedRow](adqt::widgets::AdRadioButtonGroup* group) {
                           return belongsToRemovedRow(group);
                       }),
        m_eraserModeGroups.end());
    m_filterModeGroups.erase(
        std::remove_if(m_filterModeGroups.begin(), m_filterModeGroups.end(),
                       [&belongsToRemovedRow](adqt::widgets::AdRadioButtonGroup* group) {
                           return belongsToRemovedRow(group);
                       }),
        m_filterModeGroups.end());
    // Drop non-destination component bindings and spacing registrations while their owner
    // widgets are still alive. The spacing filter calls QWidget::isAncestorOf(), so deferring
    // this until after row deletion would dereference stale owner pointers.
    m_styleControls->discardBindingsExcept(static_cast<int>(retainedTool), retainedControls);
    for (QWidget* row : std::as_const(removedRows)) {
        m_styleMetricRevisions.remove(row);
        m_rectangleStyleLayout->removeWidget(row);
        delete row;
    }

    const auto clearRemoved = [&removedRows](QWidget*& widget) {
        if (removedRows.contains(widget)) {
            widget = nullptr;
        }
    };
    clearRemoved(m_rectangleStyleControlsWidget);
    clearRemoved(m_speechBubbleStyleControlsWidget);

    clearRemoved(m_lineStyleControlsWidget);
    clearRemoved(m_brushStyleControlsWidget);
    clearRemoved(m_arrowStyleControlsWidget);
    clearRemoved(m_distanceStyleControlsWidget);
    clearRemoved(m_angleStyleControlsWidget);
    clearRemoved(m_bracketStyleControlsWidget);
    clearRemoved(m_magnifierStyleControlsWidget);
    clearRemoved(m_highlightStyleControlsWidget);
    clearRemoved(m_brushHighlightStyleControlsWidget);
    clearRemoved(m_spotlightStyleControlsWidget);
    clearRemoved(m_textStyleControlsWidget);
    clearRemoved(m_sequenceNumberStyleControlsWidget);
    clearRemoved(m_filterStyleControlsWidget);
    clearRemoved(m_brushFilterStyleControlsWidget);
    clearRemoved(m_eraserStyleControlsWidget);
    clearRemoved(m_brushEraserStyleControlsWidget);
    clearRemoved(m_watermarkStyleControlsWidget);
    if (removedRows.contains(m_filterEditor.controls)) {
        m_filterEditor = {};
    }
    if (removedRows.contains(m_brushFilterEditor.controls)) {
        m_brushFilterEditor = {};
    }
    if (removedRows.contains(m_autoFilterEditor.controls)) {
        m_autoFilterEditor = {};
        m_fillRegionsSelect = nullptr;
    }
    clearRemoved(m_autoFilterStyleControlsWidget);
    // The pre-activation eviction retains no row. Both row pointers are then null,
    // which must not be mistaken for retaining Spotlight's controls.
    if (retainedControls == nullptr || retainedControls != m_spotlightStyleControlsWidget) {
        m_spotlightOpacityIcon = nullptr;
        m_spotlightOpacitySlider = nullptr;
    }
    if (m_shapeStyleGroupSeparator != nullptr &&
        retainedControls != m_rectangleStyleControlsWidget &&
        retainedControls != m_speechBubbleStyleControlsWidget) {
        m_shapeStyleGroupSeparator = nullptr;
        m_shapeStyleGroupSeparatorLeadingSpacing = nullptr;
        m_shapeStyleGroupSeparatorTrailingSpacing = nullptr;
    }

    m_styleEditorBindings = std::move(retainedBindings);
    if (finishReconcile) {
        m_styleControls->finishStyleReconcile(static_cast<int>(retainedTool));
    }
    m_releasingSecondaryResources = false;
    initializeStyleLayoutProfiles();
    markLayoutDirty(false);
    return true;
}

void ScreenshotToolPalette::registerStyleFamily(QWidget* controls,
                                                std::initializer_list<Tool> tools) {
    if (controls == nullptr || m_rectangleStyleLayout == nullptr) {
        return;
    }
    StyleEditorBinding binding;
    binding.controls = controls;
    for (Tool tool : tools) {
        binding.tools.push_back(tool);
        m_styleFamilyStates.insert(static_cast<int>(tool), MaterializationState::Ready);
    }
    m_styleEditorBindings.push_back(binding);
    m_rectangleStyleLayout->addWidget(controls);
    controls->hide();
    markLayoutDirty(false);
    initializeStyleLayoutProfiles();
    applyCumulativeStyleLayoutMetrics(controls);
    installWheelFilters(this, controls);
    emit materializedScope(controls);
}

bool ScreenshotToolPalette::ensureActionFamily(ActionFamily family) {
    if (family == ActionFamily::Move && !m_options.enableMoveOptionsToolbar) {
        return false;
    }
#if !SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (family == ActionFamily::TableRecognition)
        return false;
#endif
#if !SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (family == ActionFamily::ImageConversion)
        return false;
#endif
    if (!m_options.enableStyleToolbar || m_releasingSecondaryResources) {
        return false;
    }
    createSecondaryToolbarShell();
    const int key = static_cast<int>(family);
    const MaterializationState state =
        m_actionFamilyStates.value(key, MaterializationState::Uninitialized);
    if (state == MaterializationState::Ready) {
        return true;
    }
    if (state == MaterializationState::Constructing) {
        return false;
    }
    m_actionFamilyStates.insert(key, MaterializationState::Constructing);
    if (family == ActionFamily::TextRecognition || family == ActionFamily::TableRecognition ||
        family == ActionFamily::ImageConversion) {
        createShowOriginalImageButton();
    }
    switch (family) {
    case ActionFamily::Move:
        createMoveActionFamily();
        break;
    case ActionFamily::Selection:
        createSelectionActionFamily();
        break;
    case ActionFamily::TextRecognition:
        createTextRecognitionActionFamily();
        break;
    case ActionFamily::TableRecognition:
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        createTableRecognitionActionFamily();
#else
        return false;
#endif
        break;
    case ActionFamily::ScrollingRecognition:
        createScrollingRecognitionActionFamily();
        break;
    case ActionFamily::ImageConversion:
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        createRecognitionModelSelect();
#else
        return false;
#endif
        break;
    }
    initializeStyleLayoutProfiles();
    applyScaledToolbarMetrics();
    markLayoutDirty(false);
    m_actionFamilyStates.insert(key, MaterializationState::Ready);
    installWheelFilters(this, m_selectActionPanel);
    emit materializedScope(m_selectActionPanel);
    SNOW_SHOT_TOOLBAR_PERF_COUNTER("hydrate.action_family");
    return true;
}

void ScreenshotToolPalette::createSelectionActionFamily() {
    if (m_selectActionLayout == nullptr || !m_selectionActionControls.isEmpty()) {
        return;
    }
    const auto addSelectButton = [this](const char* tooltip, const adqt::icons::IconRef& icon,
                                        auto signal) {
        auto* button = createScreenshotToolPaletteStyleActionButton(
            m_selectActionPanel, tooltip, icon, actionButtonMetrics(m_physicalScale));
        button->setEnabled(false);
        m_selectionActionControls.push_back(button);
        m_selectActionLayout->addWidget(button);
        connect(button, &adqt::widgets::AdButton::clicked, this, signal);
    };
    // Alignment and distribution need a multi-element selection, so their
    // availability is tracked separately from the plain selection controls.
    const auto addAlignButton = [this](const char* tooltip, const adqt::icons::IconRef& icon,
                                       auto signal, bool distributes) {
        auto* button = createScreenshotToolPaletteStyleActionButton(
            m_selectActionPanel, tooltip, icon, actionButtonMetrics(m_physicalScale));
        button->setEnabled(false);
        m_selectionActionControls.push_back(button);
        (distributes ? m_selectionDistributeControls : m_selectionAlignControls).push_back(button);
        m_selectActionLayout->addWidget(button);
        connect(button, &adqt::widgets::AdButton::clicked, this, signal);
    };
    const auto addSpacing = [this](int spacing) {
        m_selectionActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, spacing));
    };
    addSelectButton("Send to back", outlined_icons::VerticalAlignBottom(),
                    &ScreenshotToolPalette::sendSelectionToBackRequested);
    addSpacing(STYLE_ITEM_SPACING);
    addSelectButton("Send backward", outlined_icons::ArrowDown(),
                    &ScreenshotToolPalette::sendSelectionBackwardRequested);
    addSpacing(STYLE_ITEM_SPACING);
    addSelectButton("Bring forward", outlined_icons::ArrowUp(),
                    &ScreenshotToolPalette::bringSelectionForwardRequested);
    addSpacing(STYLE_ITEM_SPACING);
    addSelectButton("Bring to front", outlined_icons::VerticalAlignTop(),
                    &ScreenshotToolPalette::bringSelectionToFrontRequested);
    addSpacing(STYLE_GROUP_SPACING * 2);
    m_selectActionLayout->addWidget(createStyleToolbarSeparator(m_selectActionPanel));
    addSpacing(STYLE_GROUP_SPACING * 2);
    addAlignButton("Align left", custom_outlined_icons::AlignLeft(),
                   &ScreenshotToolPalette::alignSelectionLeftRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Center horizontally", custom_outlined_icons::AlignCenterHorizontal(),
                   &ScreenshotToolPalette::alignSelectionCenterHorizontallyRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Align right", custom_outlined_icons::AlignRight(),
                   &ScreenshotToolPalette::alignSelectionRightRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Distribute horizontally", custom_outlined_icons::DistributeHorizontal(),
                   &ScreenshotToolPalette::distributeSelectionHorizontallyRequested, true);
    addSpacing(STYLE_GROUP_SPACING * 2);
    m_selectActionLayout->addWidget(createStyleToolbarSeparator(m_selectActionPanel));
    addSpacing(STYLE_GROUP_SPACING * 2);
    addAlignButton("Align top", custom_outlined_icons::AlignTop(),
                   &ScreenshotToolPalette::alignSelectionTopRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Center vertically", custom_outlined_icons::AlignCenterVertical(),
                   &ScreenshotToolPalette::alignSelectionCenterVerticallyRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Align bottom", custom_outlined_icons::AlignBottom(),
                   &ScreenshotToolPalette::alignSelectionBottomRequested, false);
    addSpacing(STYLE_ITEM_SPACING);
    addAlignButton("Distribute vertically", custom_outlined_icons::DistributeVertical(),
                   &ScreenshotToolPalette::distributeSelectionVerticallyRequested, true);
    addSpacing(STYLE_GROUP_SPACING * 2);
    m_selectActionLayout->addWidget(createStyleToolbarSeparator(m_selectActionPanel));
    addSpacing(STYLE_GROUP_SPACING * 2);
    createDrawTemplateSelect();
    addSpacing(STYLE_ITEM_SPACING);
    m_selectActionLayout->addWidget(createStyleToolbarSeparator(m_selectActionPanel));
    addSpacing(STYLE_GROUP_SPACING * 2);
    ScreenshotToolPaletteSliderEditorConfig opacityConfig;
    opacityConfig.iconObjectName = QStringLiteral("screenshotSelectionOpacityIcon");
    opacityConfig.sliderObjectName = QStringLiteral("screenshotSelectionOpacitySlider");
    opacityConfig.accessibleName = QStringLiteral("Opacity");
    opacityConfig.sliderTooltip = QStringLiteral("Adjust opacity");
    opacityConfig.iconRef = custom_outlined_icons::Opacity();
    opacityConfig.initialValue = qRound(m_selectionOpacity * 100.0);
    opacityConfig.baseIconSize = STYLE_ICON_SIZE;
    opacityConfig.baseSliderWidth = COMPACT_SLIDER_WIDTH;
    const auto editor = createScreenshotToolPaletteSliderEditor(
        m_selectActionLayout, m_selectActionPanel, opacityConfig,
        actionButtonMetrics(m_physicalScale));
    m_selectionOpacityIcon = editor.icon;
    m_selectionOpacitySlider = editor.slider;
    m_selectionActionControls.push_back(m_selectionOpacityIcon);
    m_selectionActionControls.push_back(m_selectionOpacitySlider);
    connect(m_selectionOpacitySlider, &adqt::widgets::AdSlider::valueChanged, this,
            [this](double value) {
                setSelectionOpacity(value / 100.0);
                if (!m_replayingMaterializedState) {
                    emit selectionOpacityChanged(m_selectionOpacity);
                }
            });
    addSpacing(STYLE_ITEM_SPACING);
    m_selectActionLayout->addWidget(createStyleToolbarSeparator(m_selectActionPanel));
    addSpacing(STYLE_GROUP_SPACING * 2);
    addSelectButton("Copy selected elements", custom_outlined_icons::Duplicate(),
                    &ScreenshotToolPalette::duplicateSelectionRequested);
    addSpacing(STYLE_ITEM_SPACING);
    addSelectButton("Delete selected elements", custom_outlined_icons::Trash(),
                    &ScreenshotToolPalette::deleteSelectionRequested);
    m_selectionActionAvailabilityInitialized = false;
    updateSelectionActionAvailability(m_hasSelectedElements, m_selectedElementCount,
                                      m_selectionOpacityAvailable);
    setSelectionOpacity(m_selectionOpacity, m_selectionOpacityMixed);
}

void ScreenshotToolPalette::createDrawTemplateSelect() {
    ScreenshotToolPaletteSelectEditorConfig config;
    config.objectName = QStringLiteral("screenshotDrawTemplateSelect");
    config.accessibleName = QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Annotation template");
    config.tooltip = QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Annotation template");
    config.placeholder = QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Annotation template");
    config.baseWidth = TEXT_TRANSFORM_SELECT_WIDTH;
    config.compact = false;
    config.searchEnabled = true;
    config.popupMatchSelectWidth = true;
    m_drawTemplateSelect = createScreenshotToolPaletteSelectEditor(
                               m_selectActionPanel, config, actionButtonMetrics(m_physicalScale))
                               .select;
    if (m_drawTemplateSelect == nullptr) {
        return;
    }
    m_drawTemplateSelect->setAutoClearSearchValue(true);
    m_selectionActionControls.push_back(m_drawTemplateSelect);
    m_selectActionLayout->addWidget(m_drawTemplateSelect);

    auto* emptyLabel = new QLabel(m_drawTemplateSelect);
    emptyLabel->setObjectName(QStringLiteral("screenshotDrawTemplateEmptyLabel"));
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLabel->setContentsMargins(12, 8, 12, 8);
    m_drawTemplateEmptyLabel = emptyLabel;
    m_drawTemplateSelect->setNotFoundContentWidget(emptyLabel);
    m_drawTemplateSelect->setPopupExtraContentFactory([this](QWidget* parent) {
        auto* button = new adqt::widgets::AdButton(parent);
        button->setObjectName(QStringLiteral("screenshotDrawTemplateAddButton"));
        button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        button->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
        button->setIconRef(outlined_icons::Plus());
        button->setIconPosition(adqt::widgets::AdButton::IconPosition::Leading);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_drawTemplateAddButton = button;
        button->setEnabled(m_hasSelectedElements);
        button->setText(tr("Add template"));
        button->setToolTip(tr("Add template"));
        button->setAccessibleName(tr("Add template"));
        connect(button, &QAbstractButton::clicked, this, [this]() {
            if (m_drawTemplateSelect != nullptr) {
                m_drawTemplateSelect->hidePopup();
            }
            openCreateDrawTemplateModal();
        });
        return button;
    });
    connect(m_drawTemplateSelect, &adqt::widgets::AdSelect::popupOpening, this, [this]() {
        if (m_drawTemplateSelect == nullptr) {
            return;
        }
        QListView* view = m_drawTemplateSelect->view();
        if (view != nullptr &&
            dynamic_cast<DrawTemplateOptionActionDelegate*>(view->itemDelegate()) == nullptr) {
            auto* delegate = new DrawTemplateOptionActionDelegate(
                m_drawTemplateSelect, view, view->itemDelegate(), [this](int index) {
                    if (m_drawTemplateSelect != nullptr) {
                        m_drawTemplateSelect->hidePopup();
                    }
                    openDeleteDrawTemplateModal(index);
                });
            m_drawTemplateSelect->setItemDelegate(delegate);
        }
        refreshDrawTemplateOptions();
    });
    connect(m_drawTemplateSelect, &adqt::widgets::AdSelect::searchTextChanged, this,
            [this](const QString&) { retranslateDrawTemplateUi(); });
    connect(m_drawTemplateSelect, &adqt::widgets::AdSelect::selected, this,
            [this](const QVariant& value, const QString&) {
                const int index = drawTemplateIndex(value.toString());
                if (index < 0 || index >= m_drawTemplateRecords.size() ||
                    m_drawTemplateSelect == nullptr) {
                    return;
                }
                const QJsonObject record = m_drawTemplateRecords.at(index).toObject();
                {
                    const QSignalBlocker blocker(m_drawTemplateSelect);
                    m_drawTemplateSelect->setCurrentValue(QVariant{});
                }
                m_drawTemplateSelect->setSearchText({});
                if (m_insertDrawTemplatePayload) {
                    const auto payload =
                        snow_shot::storage::DrawTemplateSettings::decodePayload(record);
                    m_insertDrawTemplatePayload(payload);
                }
            });
    refreshDrawTemplateOptions();
}

void ScreenshotToolPalette::refreshDrawTemplateOptions() {
    if (m_drawTemplateSelect == nullptr) {
        return;
    }
    m_drawTemplateRecords = snow_shot::storage::DrawTemplateSettings().encodedTemplates();
    QVector<adqt::widgets::AdSelect::Option> options;
    options.reserve(m_drawTemplateRecords.size());
    for (int index = 0; index < m_drawTemplateRecords.size(); ++index) {
        adqt::widgets::AdSelect::Option option;
        option.value = QStringLiteral("draw-template:") + QString::number(index);
        option.label =
            m_drawTemplateRecords.at(index).toObject().value(QStringLiteral("name")).toString();
        options.push_back(option);
    }
    const QSignalBlocker blocker(m_drawTemplateSelect);
    m_drawTemplateSelect->setOptions(options);
    m_drawTemplateSelect->setCurrentValue(QVariant{});
    retranslateDrawTemplateUi();
}

void ScreenshotToolPalette::openCreateDrawTemplateModal() {
    if (m_drawTemplateSelect == nullptr || m_createDrawTemplateModal != nullptr) {
        return;
    }
    m_pendingDrawTemplatePayload.clear();
    const auto records = snow_shot::storage::DrawTemplateSettings().encodedTemplates();
    QSet<QString> names;
    for (const QJsonValue& record : records) {
        names.insert(record.toObject().value(QStringLiteral("name")).toString().toCaseFolded());
    }
    int suffix = 1;
    while (names.contains(tr("Template %1").arg(suffix).toCaseFolded())) {
        ++suffix;
    }

    auto* form = new adqt::widgets::AdForm();
    form->setObjectName(QStringLiteral("screenshotDrawTemplateCreateForm"));
    form->setFixedWidth(352);
    form->setFormLayout(adqt::widgets::AdForm::FormLayout::Vertical);
    form->setLabelAlign(adqt::widgets::AdForm::LabelAlign::Left);
    form->setRequiredMark(adqt::widgets::AdForm::RequiredMark::Visible);
    form->setControlSize(adqt::widgets::AdForm::ControlSize::Medium);
    form->setVariant(adqt::widgets::AdForm::Variant::Outlined);
    form->setColon(false);

    auto* nameInput = new adqt::widgets::AdLineEdit(form);
    nameInput->setObjectName(QStringLiteral("screenshotDrawTemplateNameInput"));
    nameInput->setAllowClear(true);
    nameInput->setMaxLength(80);
    nameInput->setText(tr("Template %1").arg(suffix));
    auto* nameItem =
        form->addField(tr("Template name"), nameInput, QStringLiteral("drawTemplateName"));
    nameItem->setItemLayout(adqt::widgets::AdFormItem::ItemLayout::Vertical);
    nameItem->setRequired(true);
    nameItem->setRequiredMessage(tr("Please enter a template name"));
    nameItem->setFormValidator([](const QVariant& value, adqt::widgets::AdFormItem*) {
        adqt::widgets::AdFormItem::ValidationResult result;
        if (value.toString().trimmed().isEmpty()) {
            result.status = adqt::widgets::AdFormItem::ValidateStatus::Error;
            result.errors.push_back(tr("Please enter a template name"));
        }
        return result;
    });

    auto* alert = new adqt::widgets::AdAlert(form);
    alert->setObjectName(QStringLiteral("screenshotDrawTemplateCreateAlert"));
    alert->setSeverity(adqt::widgets::AdAlert::Severity::Error);
    alert->setClosable(false);
    if (auto* layout = qobject_cast<QBoxLayout*>(form->layout())) {
        layout->addWidget(alert);
    }
    alert->hide();

    auto* modal = snow_shot::presentation::modal_window::create(
        m_drawTemplateSelect,
        m_watermarkTemplateModalOwnerWindow != nullptr ? m_watermarkTemplateModalOwnerWindow.data()
                                                       : m_drawTemplateSelect->window(),
        {.windowModality = m_options.dialogModality});
    modal->setObjectName(QStringLiteral("screenshotDrawTemplateCreateModal"));
    modal->setPreferredWidth(400);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);
    modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok |
                              adqt::widgets::AdModal::StandardButton::Cancel);
    modal->setContentWidget(form);
    modal->setInitialFocusWidget(nameInput);
    m_createDrawTemplateModal = modal;
    m_drawTemplateNameItem = nameItem;
    m_drawTemplateAlert = alert;
    m_drawTemplateAlertKind = 0;
    retranslateDrawTemplateUi();

    const QPointer<adqt::widgets::AdForm> formGuard(form);
    const QPointer<adqt::widgets::AdLineEdit> nameGuard(nameInput);
    connect(modal, &adqt::widgets::AdModal::closeRequested, modal,
            [this, modal, formGuard, nameGuard](adqt::widgets::AdModal::CloseReason reason) {
                if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                    modal->reject();
                    return;
                }
                if (formGuard == nullptr || nameGuard == nullptr || !formGuard->submit()) {
                    return;
                }
                m_pendingDrawTemplatePayload =
                    m_selectedDrawTemplatePayload ? m_selectedDrawTemplatePayload() : QByteArray();
                if (m_pendingDrawTemplatePayload.isEmpty()) {
                    m_drawTemplateAlertKind = 1;
                    retranslateDrawTemplateUi();
                    return;
                }
                const snow_shot::storage::DrawTemplateSettings settings;
                if (!settings.appendTemplate({nameGuard->text(), m_pendingDrawTemplatePayload})) {
                    m_drawTemplateAlertKind = 2;
                    retranslateDrawTemplateUi();
                    return;
                }
                m_pendingDrawTemplatePayload.clear();
                refreshDrawTemplateOptions();
                modal->accept();
            });
    connect(modal, &adqt::widgets::AdModal::finished, modal,
            [this, modal](adqt::widgets::AdModal::DialogCode) {
                if (m_createDrawTemplateModal == modal) {
                    m_createDrawTemplateModal = nullptr;
                    m_drawTemplateNameItem = nullptr;
                    m_drawTemplateAlert = nullptr;
                    m_pendingDrawTemplatePayload.clear();
                }
                modal->deleteLater();
            });
    modal->open();
    nameInput->focusEditor(adqt::widgets::AdLineEdit::FocusSelection::SelectAll);
}

void ScreenshotToolPalette::openDeleteDrawTemplateModal(int index) {
    if (m_drawTemplateSelect == nullptr || m_deleteDrawTemplateModal != nullptr || index < 0 ||
        index >= m_drawTemplateRecords.size()) {
        return;
    }
    const QJsonObject target = m_drawTemplateRecords.at(index).toObject();
    m_deleteDrawTemplateName = target.value(QStringLiteral("name")).toString();
    auto* modal = snow_shot::presentation::modal_window::createConfirmation(
        m_drawTemplateSelect,
        m_watermarkTemplateModalOwnerWindow != nullptr ? m_watermarkTemplateModalOwnerWindow.data()
                                                       : m_drawTemplateSelect->window(),
        {.windowModality = m_options.dialogModality});
    modal->setObjectName(QStringLiteral("screenshotDrawTemplateDeleteModal"));
    modal->setPreferredWidth(400);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);

    modal->setAcceptAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    m_deleteDrawTemplateModal = modal;
    retranslateDrawTemplateUi();
    connect(modal, &adqt::widgets::AdModal::closeRequested, modal,
            [this, modal, index, target](adqt::widgets::AdModal::CloseReason reason) {
                if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                    modal->reject();
                    return;
                }
                const snow_shot::storage::DrawTemplateSettings settings;
                if (!settings.removeTemplate(index, target)) {
                    modal->setText(tr("Could not delete the annotation template"));
                    return;
                }
                refreshDrawTemplateOptions();
                modal->accept();
            });
    connect(modal, &adqt::widgets::AdModal::finished, modal,
            [this, modal](adqt::widgets::AdModal::DialogCode) {
                if (m_deleteDrawTemplateModal == modal) {
                    m_deleteDrawTemplateModal = nullptr;
                    m_deleteDrawTemplateName.clear();
                }
            });
    modal->open();
}

void ScreenshotToolPalette::retranslateDrawTemplateUi() {
    if (m_drawTemplateAddButton != nullptr) {
        m_drawTemplateAddButton->setText(tr("Add template"));
        m_drawTemplateAddButton->setToolTip(tr("Add template"));
        m_drawTemplateAddButton->setAccessibleName(tr("Add template"));
    }
    if (m_drawTemplateEmptyLabel != nullptr) {
        m_drawTemplateEmptyLabel->setText(m_drawTemplateSelect != nullptr &&
                                                  !m_drawTemplateSelect->searchText().isEmpty()
                                              ? tr("No matching templates")
                                              : tr("No templates yet"));
    }
    if (m_createDrawTemplateModal != nullptr) {
        m_createDrawTemplateModal->setWindowTitle(tr("Add template"));
        m_createDrawTemplateModal->setAcceptText(tr("Add"));
        m_createDrawTemplateModal->setRejectText(tr("Cancel"));
    }
    if (m_drawTemplateNameItem != nullptr) {
        m_drawTemplateNameItem->setLabel(tr("Template name"));
        m_drawTemplateNameItem->setRequiredMessage(tr("Please enter a template name"));
    }
    if (m_drawTemplateAlert != nullptr) {
        m_drawTemplateAlert->setText(m_drawTemplateAlertKind == 1
                                         ? tr("Could not capture selected elements")
                                         : tr("Could not save the annotation template"));
        m_drawTemplateAlert->setVisible(m_drawTemplateAlertKind != 0);
    }
    if (m_deleteDrawTemplateModal != nullptr) {
        m_deleteDrawTemplateModal->setWindowTitle(tr("Delete annotation template"));
        m_deleteDrawTemplateModal->setText(
            tr("Delete annotation template \"%1\"? This action cannot be undone")
                .arg(m_deleteDrawTemplateName));
        m_deleteDrawTemplateModal->setAcceptText(tr("Delete"));
        m_deleteDrawTemplateModal->setRejectText(tr("Cancel"));
    }
}

void ScreenshotToolPalette::setShowOriginalImage(bool show) {
    m_showOriginalImage = show;
    if (m_showOriginalImageButton != nullptr) {
        setScreenshotToolPaletteButtonActive(m_showOriginalImageButton, show);
    }
}

void ScreenshotToolPalette::createShowOriginalImageButton() {
    if (m_showOriginalImageButton != nullptr) {
        return;
    }
    m_showOriginalImageButton = createScreenshotToolPaletteStyleActionButton(
        m_selectActionPanel, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Show original image"),
        adqt::icons::antd::outlined::Eye(), actionButtonMetrics(m_physicalScale));
    m_showOriginalImageButton->setEnabled(m_originalImageToggleEnabled);
    m_showOriginalImageButton->setObjectName(QStringLiteral("screenshotShowOriginalImageButton"));
    m_showOriginalImageSpacing = addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING);
    m_selectActionLayout->removeItem(m_showOriginalImageSpacing);
    m_selectActionLayout->insertWidget(0, m_showOriginalImageButton);
    m_selectActionLayout->insertSpacerItem(1, m_showOriginalImageSpacing);
    connect(m_showOriginalImageButton, &adqt::widgets::AdButton::clicked, this,
            [this]() { emit showOriginalImageRequested(!m_showOriginalImage); });
    setShowOriginalImage(m_showOriginalImage);
}

void ScreenshotToolPalette::createTextRecognitionActionFamily() {
    if (m_selectActionLayout == nullptr || m_textEditButton != nullptr) {
        return;
    }
    const auto addButton = [this](const char* tooltip, const adqt::icons::IconRef& icon,
                                  const QString& objectName) {
        auto* button = createScreenshotToolPaletteStyleActionButton(
            m_selectActionPanel, tooltip, icon, actionButtonMetrics(m_physicalScale));
        button->setObjectName(objectName);
        m_selectActionLayout->addWidget(button);
        return button;
    };
    m_textEditButton =
        addButton("Edit", outlined_icons::Edit(), QStringLiteral("screenshotOcrTextEditButton"));
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    m_textTranslateButton = addButton("Text translation", outlined_icons::Translation(),
                                      QStringLiteral("screenshotOcrTextTranslateButton"));
    m_jumpToTranslationPageLeadingSpacer =
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING);
    m_jumpToTranslationPageButton =
        addButton("Jump to translation page", custom_outlined_icons::JumpTranslate(),
                  QStringLiteral("screenshotOcrJumpToTranslationPageButton"));
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
#endif

    ScreenshotToolPaletteSelectEditorConfig formattingConfig;
    formattingConfig.objectName = QStringLiteral("screenshotOcrTextFormattingSelect");
    formattingConfig.placeholder = QStringLiteral("Formatting");
    formattingConfig.baseWidth = TEXT_TRANSFORM_SELECT_WIDTH;
    formattingConfig.compact = false;
    formattingConfig.popupMatchSelectWidth = true;
    m_textFormattingSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, formattingConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    const auto setTransformOptions = [](adqt::widgets::AdSelect* select,
                                        const QVector<snow_shot::OcrTextOption>& options) {
        auto* model = new QStandardItemModel(select);
        for (const auto& option : options) {
            auto* item = new QStandardItem;
            setScreenshotToolPaletteItemTranslationSource(
                item, option.label, snow_shot::kOcrTextOptionsTranslationContext);
            item->setData(option.value, adqt::widgets::AdSelect::DefaultValueRole);
            model->appendRow(item);
        }
        select->setModel(model);
    };
    setTransformOptions(m_textFormattingSelect, snow_shot::ocrFormattingOptions());
    m_textFormattingSelect->setAllowClear(true);
    m_selectActionLayout->addWidget(m_textFormattingSelect);
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    ScreenshotToolPaletteSelectEditorConfig punctuationConfig;
    punctuationConfig.objectName = QStringLiteral("screenshotOcrTextPunctuationSelect");
    punctuationConfig.placeholder = QStringLiteral("Punctuation");
    punctuationConfig.baseWidth = TEXT_TRANSFORM_SELECT_WIDTH;
    punctuationConfig.compact = false;
    punctuationConfig.popupMatchSelectWidth = true;
    m_textPunctuationSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, punctuationConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    setTransformOptions(m_textPunctuationSelect, snow_shot::ocrPunctuationOptions());
    m_textPunctuationSelect->setAllowClear(true);
    m_selectActionLayout->addWidget(m_textPunctuationSelect);
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    ScreenshotToolPaletteSelectEditorConfig recognitionConfig;
    recognitionConfig.objectName = QStringLiteral("screenshotOcrTextRecognitionModelSelect");
    recognitionConfig.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Recognition model"));
    recognitionConfig.baseWidth = punctuationConfig.baseWidth;
    recognitionConfig.compact = false;
    recognitionConfig.popupMatchSelectWidth = false;
    m_textRecognitionModelSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, recognitionConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    auto* recognitionModels = new QStandardItemModel(m_textRecognitionModelSelect);
    const QVector<snow_shot::OcrTextOption> recognitionOptions = {
        {QStringLiteral("extra_small"),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Multilingual (Fast)")},
        {QStringLiteral("small"), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Multilingual")},
        {QStringLiteral("medium"),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Multilingual (Accurate)")},
        {QStringLiteral("russian_v5"), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Russian")},
        {QStringLiteral("korean_v5"), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Korean")},
    };
    for (const auto& option : recognitionOptions) {
        auto* item = new QStandardItem;
        setScreenshotToolPaletteItemTranslationSource(item, option.label);
        item->setData(option.value, adqt::widgets::AdSelect::DefaultValueRole);
        recognitionModels->appendRow(item);
    }
    m_textRecognitionModelSelect->setModel(recognitionModels);
    m_textRecognitionModelSelect->setAllowClear(false);
    m_textRecognitionModelSelect->setLabelFormatter(
        [](const adqt::widgets::AdSelect::Option& option) {
            return tr("Recognition: %1").arg(option.label);
        });
    syncTextRecognitionModelSelection();
    setTextRecognitionModelAvailable(m_textRecognitionModelAvailable);
    m_selectActionLayout->addWidget(m_textRecognitionModelSelect);
    connect(m_textRecognitionModelSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (m_replayingMaterializedState || !value.isValid())
                    return;
                const QPointer<ScreenshotToolPalette> lifetime(this);
                emit textRecognitionModelRequested(value.toString(),
                                                   m_activeTool == Tool::TextTranslation);
                if (lifetime)
                    syncTextRecognitionModelSelection();
            });
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    m_textTargetLanguageSpacer = addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING);
    ScreenshotToolPaletteSelectEditorConfig targetConfig;
    targetConfig.objectName = QStringLiteral("screenshotTranslationQuickTargetLanguageSelect");
    targetConfig.placeholder = QStringLiteral("Target language");
    targetConfig.baseWidth = TEXT_TRANSFORM_SELECT_WIDTH;
    targetConfig.compact = false;
    targetConfig.popupMatchSelectWidth = false;
    m_textTargetLanguageSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, targetConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    m_textTargetLanguageSelect->setSearchEnabled(true);
    m_textTargetLanguageSelect->setSearchFilterFields({QStringLiteral("label")});
    auto* languageModel = new QStandardItemModel(m_textTargetLanguageSelect);
    for (const auto& language : snow_shot::translation::translationLanguages()) {
        auto* item = new QStandardItem;
        setScreenshotToolPaletteItemTranslationSource(item, language.name, "TranslationLanguages");
        item->setData(QString::fromLatin1(language.code),
                      adqt::widgets::AdSelect::DefaultValueRole);
        item->setData(QString::fromLatin1(language.code).left(1).toUpper(),
                      adqt::widgets::AdSelect::DefaultGroupRole);
        languageModel->appendRow(item);
    }
    m_textTargetLanguageSelect->setModel(languageModel);
    m_textTargetLanguageSelect->setAllowClear(false);
    m_selectActionLayout->addWidget(m_textTargetLanguageSelect);
    connect(m_textTargetLanguageSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (!m_replayingMaterializedState)
                    emit textTargetLanguageRequested(value.toString());
            });
    setTextTargetLanguage(m_textTargetLanguageSelection);
    m_textTranslationServiceSpacer =
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING);
    ScreenshotToolPaletteSelectEditorConfig serviceConfig;
    serviceConfig.objectName = QStringLiteral("screenshotTranslationQuickServiceSelect");
    serviceConfig.placeholder = QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Translation service");
    serviceConfig.baseWidth = TEXT_TRANSFORM_SELECT_WIDTH;
    serviceConfig.compact = false;
    serviceConfig.popupMatchSelectWidth = false;
    m_textTranslationServiceSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, serviceConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    m_textTranslationServiceSelect->setSearchEnabled(true);
    m_textTranslationServiceSelect->setSearchFilterFields({QStringLiteral("label")});
    m_textTranslationServiceSelect->setAllowClear(false);
    m_selectActionLayout->addWidget(m_textTranslationServiceSelect);
    connect(m_textTranslationServiceSelect, &adqt::widgets::AdSelect::popupOpening, this,
            &ScreenshotToolPalette::textTranslationServicesRequested);
    connect(m_textTranslationServiceSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (!m_replayingMaterializedState && value.isValid())
                    emit textTranslationServiceRequested(value.toString());
            });
    refreshTextTranslationServiceSelect();
#endif
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    m_textResetButton = addButton("Reset", outlined_icons::Reload(),
                                  QStringLiteral("screenshotOcrTextResetButton"));
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    m_textActionSpacers.push_back(addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    m_textSettingsButton = addButton("Translation settings", outlined_icons::Setting(),
                                     QStringLiteral("screenshotOcrTextSettingsButton"));
#endif

    connect(m_textEditButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::textEditRequested);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(m_textTranslateButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::textTranslateRequested);
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(m_jumpToTranslationPageButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::jumpToTranslationPageRequested);
#endif

    connect(m_textResetButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::textResetRequested);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(m_textSettingsButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::textSettingsRequested);
#endif

    connect(m_textFormattingSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (!m_replayingMaterializedState) {
                    emit textFormattingRequested(value.toString());
                }
            });
    connect(m_textPunctuationSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (!m_replayingMaterializedState) {
                    emit textPunctuationRequested(value.toString());
                }
            });
    setTextEditingState(m_textResultAvailable, m_textEditing, m_textCanUndo, m_textCanRedo);
    setTextTranslationState(m_textResultAvailable, m_textTranslating, m_textTranslationStreaming,
                            m_textCanUndo, m_textCanRedo, m_textCanReset, m_textTranslationInImage);
    setTextTransformSelections(m_textFormattingSelection, m_textPunctuationSelection);
    static_cast<void>(applyActiveToolSecondaryToolbarVisibility());
}

void ScreenshotToolPalette::setTextTranslationServices(const QVector<SnowShotChatModel>& models,
                                                       const QString& selection, bool loading) {
    if (m_textTranslationServices == models && m_textTranslationServiceSelection == selection &&
        m_textTranslationServicesLoading == loading)
        return;
    m_textTranslationServices = models;
    m_textTranslationServiceSelection = selection;
    m_textTranslationServicesLoading = loading;
    refreshTextTranslationServiceSelect();
}

void ScreenshotToolPalette::refreshTextTranslationServiceSelect() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_textTranslationServiceSelect == nullptr)
        return;
    const QSignalBlocker blocker(m_textTranslationServiceSelect);
    const auto options =
        snow_shot::presentation::translationServiceOptions(m_textTranslationServices);
    m_textTranslationServiceSelect->setOptions(options);
    m_textTranslationServiceSelect->setCurrentValue(m_textTranslationServiceSelection);
    m_textTranslationServiceSelect->setLoading(options.isEmpty() &&
                                               m_textTranslationServicesLoading);
    m_textTranslationServiceSelect->setEnabled(!options.isEmpty());
    m_textTranslationServiceSelect->setAccessibleName(tr("Translation service"));
#endif
}

void ScreenshotToolPalette::setTextTargetLanguage(const QString& language) {
    m_textTargetLanguageSelection = language;
    if (m_textTargetLanguageSelect != nullptr) {
        const QSignalBlocker blocker(m_textTargetLanguageSelect);
        m_textTargetLanguageSelect->setCurrentValue(language);
    }
}

void ScreenshotToolPalette::setTextRecognitionModelAvailable(bool available) {
    m_textRecognitionModelAvailable = available;
    if (m_textRecognitionModelSelect != nullptr)
        m_textRecognitionModelSelect->setEnabled(available);
}

void ScreenshotToolPalette::syncTextRecognitionModelSelection() {
    if (m_textRecognitionModelSelect == nullptr)
        return;
    const auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const QString value = storage.isInitialized()
                              ? snow_shot::storage::TextRecognitionSettings().modelType()
                              : QStringLiteral("small");
    const QSignalBlocker blocker(m_textRecognitionModelSelect);
    m_textRecognitionModelSelect->setCurrentValue(value);
}

void ScreenshotToolPalette::setImageConversionEnabled(bool enabled) {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    for (auto* button : {m_markdownButton, m_htmlButton}) {
        if (button != nullptr) {
            button->setEnabled(enabled);
        }
    }
    refreshActionToolGroups();
#else
    Q_UNUSED(enabled);
#endif
}

void ScreenshotToolPalette::setImageConversionBusy(bool markdownBusy, bool htmlBusy) {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (m_markdownButton != nullptr) {
        m_markdownButton->setBusy(markdownBusy);
    }
    if (m_htmlButton != nullptr) {
        m_htmlButton->setBusy(htmlBusy);
    }
    refreshActionToolGroups();
#else
    Q_UNUSED(markdownBusy);
    Q_UNUSED(htmlBusy);
#endif
}

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
void ScreenshotToolPalette::createTableRecognitionActionFamily() {
    if (m_selectActionLayout == nullptr || m_tableMergeButton != nullptr) {
        return;
    }
    const auto add = [this](const char* text, const adqt::icons::IconRef& icon,
                            const QString& name) {
        auto* button = createScreenshotToolPaletteStyleActionButton(
            m_selectActionPanel, text, icon, actionButtonMetrics(m_physicalScale));
        button->setObjectName(name);
        m_selectActionLayout->addWidget(button);
        return button;
    };
    m_tableMergeButton = add("Merge cells", outlined_icons::MergeCells(),
                             QStringLiteral("screenshotTableMergeButton"));
    m_tableActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    m_tableSplitButton = add("Split cells", outlined_icons::SplitCells(),
                             QStringLiteral("screenshotTableSplitButton"));
    m_tableActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING));
    m_tableResetButton =
        add("Reset", outlined_icons::Reload(), QStringLiteral("screenshotTableResetButton"));
    m_recognitionModelSpacer = addStyleToolbarSpacing(m_selectActionLayout, STYLE_ITEM_SPACING);
    createRecognitionModelSelect();
    m_tableActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_GROUP_SPACING * 2));
    m_openSpreadsheetFileSeparator = createStyleToolbarSeparator(m_selectActionPanel);
    m_openSpreadsheetFileSeparator->setObjectName(
        QStringLiteral("screenshotOpenSpreadsheetFileSeparator"));
    m_selectActionLayout->addWidget(m_openSpreadsheetFileSeparator);
    m_tableActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_GROUP_SPACING * 2));
    m_openSpreadsheetFileButton =
        add("Open spreadsheet file", custom_outlined_icons::OpenSpreadsheetFile(),
            QStringLiteral("screenshotOpenSpreadsheetFileButton"));
    m_documentActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_GROUP_SPACING * 2));
    m_openDocumentFileSeparator = createStyleToolbarSeparator(m_selectActionPanel);
    m_openDocumentFileSeparator->setObjectName(
        QStringLiteral("screenshotOpenDocumentFileSeparator"));
    m_selectActionLayout->addWidget(m_openDocumentFileSeparator);
    m_documentActionSpacers.push_back(
        addStyleToolbarSpacing(m_selectActionLayout, STYLE_GROUP_SPACING * 2));
    m_openDocumentFileButton = add(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Open document file"),
                                   custom_outlined_icons::OpenDocumentFile(),
                                   QStringLiteral("screenshotOpenDocumentFileButton"));
    connect(m_openDocumentFileButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::openDocumentFileRequested);
    connect(m_openSpreadsheetFileButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::openSpreadsheetFileRequested);
    connect(m_tableMergeButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::tableMergeRequested);
    connect(m_tableSplitButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::tableSplitRequested);
    connect(m_tableResetButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::tableResetRequested);
    setTableEditingState(m_tableEditingAvailable, m_tableCanUndo, m_tableCanRedo, m_tableCanMerge,
                         m_tableCanSplit, m_tableCanReset);
}
#endif

void ScreenshotToolPalette::createRecognitionModelSelect() {
    if (m_recognitionModelSelect != nullptr)
        return;
    ScreenshotToolPaletteSelectEditorConfig modelConfig;
    modelConfig.objectName = QStringLiteral("screenshotRecognitionModelSelect");
    modelConfig.accessibleName =
        QString::fromUtf8(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Recognition model"));
    modelConfig.tooltip = modelConfig.accessibleName;
    modelConfig.placeholder = modelConfig.accessibleName;
    modelConfig.baseWidth = RECOGNITION_MODEL_SELECT_WIDTH;
    modelConfig.compact = false;
    modelConfig.searchEnabled = true;
    m_recognitionModelSelect =
        createScreenshotToolPaletteSelectEditor(m_selectActionPanel, modelConfig,
                                                actionButtonMetrics(m_physicalScale))
            .select;
    m_recognitionModelSelect->setSearchFilterFields({QStringLiteral("label")});
    m_selectActionLayout->addWidget(m_recognitionModelSelect);
    connect(m_recognitionModelSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant& value) {
                if (m_replayingMaterializedState || !m_activeTool) {
                    return;
                }
                auto* state = recognitionModelStateForTool(*m_activeTool);
                const QString selection = value.toString();
                if (state == nullptr || selection.isEmpty() || state->selection == selection) {
                    return;
                }
                state->selection = selection;
                refreshRecognitionModelSelect();
                emit recognitionModelChanged(selection);
            });
}

ScreenshotRecognitionModelState* ScreenshotToolPalette::recognitionModelStateForTool(Tool tool) {
    switch (tool) {
    case Tool::Document:
        return &m_documentRecognitionModelState;
    case Tool::Table:
        return &m_tableRecognitionModelState;
    case Tool::Latex:
        return &m_latexRecognitionModelState;
    case Tool::Markdown:
    case Tool::Html:
        return &m_conversionModelState;
    default:
        return nullptr;
    }
}

void ScreenshotToolPalette::setRecognitionModelState(Tool tool,
                                                     const ScreenshotRecognitionModelState& state) {
    auto* stored = recognitionModelStateForTool(tool);
    if (stored == nullptr) {
        return;
    }
    auto normalized = state;
    if (normalized.selection.isEmpty() && stored != &m_conversionModelState) {
        normalized.selection = tool == Tool::Document ? screenshotDedicatedRecognitionModelId()
                                                      : screenshotDefaultVisionRecognitionModelId();
    }
    if (*stored == normalized)
        return;
    *stored = std::move(normalized);
    if (tool == Tool::Document) {
        if (m_documentButton)
            m_documentButton->setBusy(stored->loading);
        if (m_openDocumentFileButton)
            m_openDocumentFileButton->setEnabled(!stored->loading &&
                                                 !stored->effectiveModel.isEmpty());
        refreshActionToolGroups();
    }
    if (m_activeTool && recognitionModelStateForTool(*m_activeTool) == stored) {
        refreshRecognitionModelSelect();
    }
}

void ScreenshotToolPalette::refreshRecognitionModelSelect() {
    using adqt::widgets::AdSelect;
    const auto* modelState = m_activeTool ? recognitionModelStateForTool(*m_activeTool) : nullptr;
    if (m_recognitionModelSelect == nullptr || modelState == nullptr) {
        return;
    }
    const auto& state = *modelState;
    QVector<AdSelect::Option> options;
    options.reserve(state.models.size() + 1);
    QSet<QString> modelIds{screenshotDedicatedRecognitionModelId(),
                           screenshotDefaultVisionRecognitionModelId()};
    modelIds.reserve(state.models.size() + 2);
    QString builtInDefault;
    for (const auto& model : state.models) {
        if (m_activeTool == Tool::Document)
            break;
        if (!model.supportsVision || model.id.isEmpty()) {
            continue;
        }
        if (modelIds.contains(model.id)) {
            continue;
        }
        modelIds.insert(model.id);
        if (builtInDefault.isEmpty() && !snowShotExpertModelId(model.id) &&
            !model.id.startsWith(QStringLiteral("custom:"))) {
            builtInDefault = model.id;
        }
        options.push_back(
            {model.id, model.name.isEmpty() ? model.id : model.name, false, tr("Vision model")});
    }
    const bool hasDedicatedModel = modelState != &m_conversionModelState;
    if (hasDedicatedModel) {
        options.push_back(
            {screenshotDedicatedRecognitionModelId(),
             m_activeTool == Tool::Document ? tr("Document Recognition Model")
             : m_activeTool == Tool::Table  ? tr("Table-specific model")
                                            : tr("LaTeX-specific model"),
             false,
             m_activeTool == Tool::Document ? tr("Dedicated Models") : tr("Dedicated model")});
    }
    // Keep the semantic default in preferences while displaying its catalog name and identity.
    // Explicit catalog choices remain distinct from that default as the server order changes.
    const QString defaultModel =
        state.effectiveModel.isEmpty() ? builtInDefault : state.effectiveModel;
    const QString selection =
        state.selection == screenshotDefaultVisionRecognitionModelId() && !defaultModel.isEmpty()
            ? defaultModel
            : snowShotResolvedBuiltInModelId(state.models, state.selection);
    auto selected =
        std::find_if(options.cbegin(), options.cend(), [&selection](const auto& option) {
            return option.value.toString() == selection;
        });
    const bool unavailable = selected == options.cend();
    QString selectedLabel;
    if (!selection.isEmpty() && unavailable) {
        selectedLabel = selection == screenshotDefaultVisionRecognitionModelId()
                            ? tr("Snow Shot visual understanding")
                            : tr("Selected model (%1)").arg(selection);
        options.insert(options.size() - int(hasDedicatedModel),
                       {selection, selectedLabel, true, tr("Vision model")});
    } else if (!unavailable) {
        selectedLabel = selected->label;
    }
    const QSignalBlocker blocker(m_recognitionModelSelect);
    const auto previousOptions = m_recognitionModelSelect->options();
    if (!std::equal(previousOptions.cbegin(), previousOptions.cend(), options.cbegin(),
                    options.cend(), [](const auto& previous, const auto& next) {
                        return previous.value == next.value && previous.label == next.label &&
                               previous.disabled == next.disabled && previous.group == next.group;
                    })) {
        m_recognitionModelSelect->setOptions(options);
    }
    // Disabled options cannot be selected by AdSelect's item selection model. Keep the chosen
    // identity in the recognition state and show its label while leaving usable choices enabled.
    const QVariant selectedValue = unavailable ? QVariant{} : QVariant(selection);
    const QString placeholder = tr("Recognition model");
    m_recognitionModelSelect->setPlaceholder(unavailable && !selectedLabel.isEmpty() ? selectedLabel
                                                                                     : placeholder);
    if (m_recognitionModelSelect->currentValue() != selectedValue) {
        m_recognitionModelSelect->setCurrentValue(selectedValue);
    }
    m_recognitionModelSelect->setLoading(state.loading);
    m_recognitionModelSelect->setStatus(state.error.isEmpty() ? AdSelect::Status::None
                                                              : AdSelect::Status::Warning);
    const QString label = selectedLabel.isEmpty() ? placeholder : selectedLabel;
    const QString description =
        state.error.isEmpty() ? label : QStringLiteral("%1\n%2").arg(label, state.error);
    m_recognitionModelSelect->setToolTip(description);
    m_recognitionModelSelect->setAccessibleDescription(description);
}

void ScreenshotToolPalette::createMoveActionFamily() {
    if (m_selectActionLayout == nullptr || m_moveActionControls != nullptr) {
        return;
    }
    m_moveActionControls = new QWidget(m_selectActionPanel);
    m_moveActionControls->setObjectName(QStringLiteral("screenshotMoveActionControls"));
    m_moveActionControls->hide();
    auto* layout = new QHBoxLayout(m_moveActionControls);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_styleControlLayouts.push_back(layout);

    m_addRegionButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, QT_TR_NOOP("Add screenshot region"),
        custom_outlined_icons::ScreenshotRegionAdd(), actionButtonMetrics(m_physicalScale));
    m_addRegionButton->setObjectName(QStringLiteral("screenshotAddRegionButton"));
    applyScreenshotShortcutTooltip(m_addRegionButton, QStringLiteral("Add screenshot region"),
                                   QStringLiteral("add_screenshot_region"));
    layout->addWidget(m_addRegionButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_subtractRegionButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, QT_TR_NOOP("Subtract screenshot region"),
        custom_outlined_icons::ScreenshotRegionReduce(), actionButtonMetrics(m_physicalScale));
    m_subtractRegionButton->setObjectName(QStringLiteral("screenshotSubtractRegionButton"));
    applyScreenshotShortcutTooltip(m_subtractRegionButton,
                                   QStringLiteral("Subtract screenshot region"),
                                   QStringLiteral("subtract_screenshot_region"));
    layout->addWidget(m_subtractRegionButton);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    ScreenshotToolPaletteRadioEditorConfig regionTypeConfig;
    regionTypeConfig.objectName = QStringLiteral("screenshotMoveRegionTypeButtonGroup");
    regionTypeConfig.options = {
        {0, QT_TR_NOOP("Rectangle region"), custom_outlined_icons::ScreenshotRegionRectangle()},
        {1, QT_TR_NOOP("Polyline region"), custom_outlined_icons::ScreenshotRegionPolyline()},
        {2, QT_TR_NOOP("Curve region"), custom_outlined_icons::ScreenshotRegionCurved()},
        {3, QT_TR_NOOP("Freehand region"), custom_outlined_icons::ScreenshotRegionFreehand()},
    };
    regionTypeConfig.initialId = int(m_screenshotRegionType);
    regionTypeConfig.useButtonMetrics = true;
    const auto regionTypes = createScreenshotToolPaletteRadioEditor(
        m_moveActionControls, regionTypeConfig, actionButtonMetrics(m_physicalScale));
    regionTypes.group->setObjectName(QStringLiteral("screenshotMoveRegionTypeButtonGroup"));
    layout->addWidget(regionTypes.container);
    connect(regionTypes.group, &QButtonGroup::idClicked, this,
            [this](int type) { emit screenshotRegionTypeRequested(type); });
    connect(m_addRegionButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::addScreenshotRegionRequested);
    connect(m_subtractRegionButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::subtractScreenshotRegionRequested);
    m_layoutCompactionButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, QT_TR_NOOP("Compact layout"),
        custom_outlined_icons::LayoutCompaction(), actionButtonMetrics(m_physicalScale));
    m_layoutCompactionButton->setObjectName(QStringLiteral("screenshotLayoutCompactionButton"));
    layout->addWidget(m_layoutCompactionButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_layoutSpacingEditor = createScreenshotToolPaletteIconNumericValueButton(
        m_moveActionControls, nullptr, custom_outlined_icons::LayoutSpacing(),
        m_layoutCompaction.spacing, QStringLiteral("100dp"), actionButtonMetrics(m_physicalScale));
    m_layoutSpacingEditor->setObjectName(QStringLiteral("screenshotLayoutSpacingEditor"));
    bindScreenshotToolPaletteNumericSlider(
        m_layoutSpacingEditor,
        numericSliderConfig(QT_TR_NOOP("Layout spacing"), 0,
                            ScreenshotLayoutCompaction::maximumSpacing, [this](int spacing) {
                                auto options = m_layoutCompaction;
                                options.spacing = spacing;
                                setLayoutCompactionState(options, m_layoutCompactionAvailable,
                                                         m_layoutCompactionCanvasUsesPoints);
                                emit layoutCompactionChanged(options.enabled, options.spacing);
                            }));
    configureScreenshotToolPaletteScrollingIntervalEditor(m_layoutSpacingEditor,
                                                          actionButtonMetrics(m_physicalScale));
    layout->addWidget(m_layoutSpacingEditor);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_backgroundOpacityEditor = createScreenshotToolPaletteIconNumericValueButton(
        m_moveActionControls, nullptr, custom_outlined_icons::SelectionBackgroundOpacity(),
        m_backgroundOpacityPercent, QStringLiteral("100%"), actionButtonMetrics(m_physicalScale));
    m_backgroundOpacityEditor->setObjectName(
        QStringLiteral("screenshotSelectionBackgroundOpacityEditor"));
    auto opacitySlider = numericSliderConfig(
        QT_TR_NOOP("Selection background opacity"), 0, 100, [this](int percent) {
            setSelectionBackgroundOpacityState(percent, m_backgroundOpacityAvailable);
            emit selectionBackgroundOpacityChanged(percent);
        });
    opacitySlider.preview = [this](double value) {
        setSelectionBackgroundOpacityPreview(qRound(value));
        return true;
    };
    opacitySlider.finishPreview = [this] {
        setSelectionBackgroundOpacityPreview(std::nullopt);
        return true;
    };
    opacitySlider.cancelPreview = [this] { setSelectionBackgroundOpacityPreview(std::nullopt); };
    opacitySlider.hoverChanged = [this](bool visible) {
        emit selectionBackgroundPreviewVisibleChanged(visible);
    };
    auto& blurSlider = opacitySlider.bottomRow.emplace();
    blurSlider.label = QT_TR_NOOP("Background Blur");
    blurSlider.maximum = 100;
    blurSlider.objectName = QStringLiteral("screenshotSelectionBackgroundBlurSlider");
    blurSlider.readValue = [this] { return m_backgroundBlurPercent; };
    blurSlider.tooltipFormatter = [](double value) {
        return QStringLiteral("%1%").arg(qRound(value));
    };
    blurSlider.preview = [this](double value) {
        emit selectionBackgroundBlurPreviewChanged(qRound(value));
        return true;
    };
    blurSlider.cancelPreview = [this] { emit selectionBackgroundBlurPreviewChanged(std::nullopt); };
    blurSlider.finishPreview = [this] {
        emit selectionBackgroundBlurPreviewChanged(std::nullopt);
        return true;
    };
    blurSlider.commit = [this](double value) {
        setSelectionBackgroundBlurPercent(qRound(value));
        emit selectionBackgroundBlurChanged(m_backgroundBlurPercent);
    };
    bindScreenshotToolPaletteNumericSlider(m_backgroundOpacityEditor, opacitySlider);
    configureScreenshotToolPaletteScrollingIntervalEditor(m_backgroundOpacityEditor,
                                                          actionButtonMetrics(m_physicalScale));
    layout->addWidget(m_backgroundOpacityEditor);
    connect(m_backgroundOpacityEditor, &adqt::widgets::AdButton::clicked, this, [this] {
        if (m_backgroundOpacityPercent == 0)
            return;
        setSelectionBackgroundOpacityState(0, m_backgroundOpacityAvailable);
        emit selectionBackgroundOpacityChanged(0);
    });
    connect(m_layoutCompactionButton, &adqt::widgets::AdButton::clicked, this, [this] {
        auto options = m_layoutCompaction;
        options.enabled = !options.enabled;
        setLayoutCompactionState(options, m_layoutCompactionAvailable,
                                 m_layoutCompactionCanvasUsesPoints);
        emit layoutCompactionChanged(options.enabled, options.spacing);
    });
    connect(m_layoutSpacingEditor, &adqt::widgets::AdButton::clicked, this, [this] {
        if (m_layoutCompaction.spacing == 0)
            return;
        auto options = m_layoutCompaction;
        options.spacing = 0;
        setLayoutCompactionState(options, m_layoutCompactionAvailable,
                                 m_layoutCompactionCanvasUsesPoints);
        emit layoutCompactionChanged(options.enabled, options.spacing);
    });
    setSelectionBackgroundOpacityState(m_backgroundOpacityPercent, m_backgroundOpacityAvailable);
    setLayoutCompactionState(m_layoutCompaction, m_layoutCompactionAvailable,
                             m_layoutCompactionCanvasUsesPoints);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    auto* regionActionsSeparator = createStyleToolbarSeparator(m_moveActionControls);
    regionActionsSeparator->setObjectName(QStringLiteral("screenshotRegionActionsSeparator"));
    layout->addWidget(regionActionsSeparator);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);

    m_cursorButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, "Show cursor", custom_outlined_icons::RecordingCursor(),
        actionButtonMetrics(m_physicalScale));
    m_cursorButton->setObjectName(QStringLiteral("screenshotCaptureCursorButton"));
    layout->addWidget(m_cursorButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_recaptureButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, "Recapture", custom_outlined_icons::RefreshCapture(),
        actionButtonMetrics(m_physicalScale));
    m_recaptureButton->setObjectName(QStringLiteral("screenshotRecaptureButton"));
    applyScreenshotShortcutTooltip(m_recaptureButton, QStringLiteral("Recapture"),
                                   QStringLiteral("recapture"));
    layout->addWidget(m_recaptureButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_showQrCodeButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, "Show QR code", outlined_icons::Qrcode(),
        actionButtonMetrics(m_physicalScale));
    m_showQrCodeButton->setObjectName(QStringLiteral("screenshotShowQrCodeButton"));
    layout->addWidget(m_showQrCodeButton);
    connect(m_showQrCodeButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setQrCodeState(m_qrCodeAvailable, !m_qrCodeVisible, m_qrCodeError);
        emit qrCodeVisibilityRequested(m_qrCodeVisible);
    });
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    layout->addWidget(createStyleToolbarSeparator(m_moveActionControls));
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    ScreenshotToolPaletteRadioEditorConfig unitConfig;
    unitConfig.objectName = QStringLiteral("screenshotSelectionDisplayUnitButtonGroup");
    unitConfig.options = {
        {int(ScreenshotSelectionDisplayUnit::PhysicalPixels),
         QT_TR_NOOP("Physical pixel selection"), custom_outlined_icons::PhysicalPixels()},
        {int(ScreenshotSelectionDisplayUnit::LogicalPixels), QT_TR_NOOP("Logical pixel selection"),
         custom_outlined_icons::LogicalPixels()},
    };
    unitConfig.initialId = int(m_selectionDisplayUnit);
    unitConfig.useButtonMetrics = true;
    const auto units = createScreenshotToolPaletteRadioEditor(m_moveActionControls, unitConfig,
                                                              actionButtonMetrics(m_physicalScale));
    units.group->setObjectName(unitConfig.objectName);
    m_selectionDisplayUnitGroup = units.group;
    layout->addWidget(units.container);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    connect(units.group, &QButtonGroup::idClicked, this, [this](int id) {
        const auto unit = static_cast<ScreenshotSelectionDisplayUnit>(id);
        setSelectionDisplayUnit(unit);
        emit selectionDisplayUnitChanged(unit);
    });
    auto* hideSelectionToolbarButton = createScreenshotToolPaletteStyleActionButton(
        m_moveActionControls, "Hide selection toolbar", outlined_icons::EyeInvisible(),
        actionButtonMetrics(m_physicalScale));
    hideSelectionToolbarButton->setObjectName(
        QStringLiteral("screenshotHideSelectionToolbarButton"));
    layout->addWidget(hideSelectionToolbarButton);
    m_hideSelectionToolbarButton = hideSelectionToolbarButton;

    connect(m_cursorButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setCursorVisible(!m_cursorVisible);
        emit cursorVisibilityToggled(m_cursorVisible);
    });
    connect(m_recaptureButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::recaptureRequested);
    connect(hideSelectionToolbarButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setSelectionToolbarHidden(!m_selectionToolbarHidden);
        emit selectionToolbarHiddenChanged(m_selectionToolbarHidden);
    });
    m_selectActionLayout->addWidget(m_moveActionControls);
    stampScreenshotToolbarReferenceWidth(
        m_moveActionControls,
        actionButtonMetrics(1.0).buttonSize * 7 +
            screenshotToolbarReferenceWidth(m_layoutSpacingEditor) +
            screenshotToolbarReferenceWidth(m_backgroundOpacityEditor) + STYLE_ITEM_SPACING +
            screenshotToolbarReferenceWidth(regionTypes.container) +
            screenshotToolbarReferenceWidth(units.container) + STYLE_ITEM_SPACING * 4 +
            STYLE_GROUP_SPACING * 10 + 6 + TOOLBAR_SEPARATOR_WIDTH * 2);
    setCursorVisible(m_cursorVisible);
    setCursorAvailable(m_cursorAvailable);
    setSelectionToolbarHidden(m_selectionToolbarHidden);
    setRecaptureBusy(m_recaptureBusy);
}

void ScreenshotToolPalette::createScrollingRecognitionActionFamily() {
    if (m_selectActionLayout == nullptr || m_scrollingRecognitionControls != nullptr) {
        return;
    }
    m_scrollingRecognitionControls = new QWidget(m_selectActionPanel);
    m_scrollingRecognitionControls->setObjectName(
        QStringLiteral("screenshotScrollingRecognitionMode"));
    auto* layout = new QHBoxLayout(m_scrollingRecognitionControls);
    m_styleControlLayouts.push_back(layout);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_scrollingVerticalButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls, "Vertical scrolling",
        custom_outlined_icons::ScrollingVertical(), actionButtonMetrics(m_physicalScale));
    m_scrollingHorizontalButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls, "Horizontal scrolling",
        custom_outlined_icons::ScrollingHorizontal(), actionButtonMetrics(m_physicalScale));
    m_scrollingVerticalButton->setObjectName(QStringLiteral("screenshotScrollingVerticalButton"));
    m_scrollingHorizontalButton->setObjectName(
        QStringLiteral("screenshotScrollingHorizontalButton"));
    m_scrollingAutoScrollButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls, QT_TR_NOOP("Auto-scroll"),
        custom_outlined_icons::AutoScroll(), actionButtonMetrics(m_physicalScale));
    m_scrollingAutoScrollButton->setObjectName(
        QStringLiteral("screenshotScrollingAutoScrollButton"));
    layout->addWidget(m_scrollingAutoScrollButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    m_scrollingAutoScrollIntervalEditor = createScreenshotToolPaletteIconNumericValueButton(
        m_scrollingRecognitionControls, nullptr, custom_outlined_icons::AutoScrollInterval(),
        m_scrollingAutoScrollIntervalMs, QStringLiteral("1000ms"),
        actionButtonMetrics(m_physicalScale));
    m_scrollingAutoScrollIntervalEditor->setObjectName(
        QStringLiteral("screenshotScrollingAutoScrollIntervalEditor"));
    bindScreenshotToolPaletteNumericSlider(
        m_scrollingAutoScrollIntervalEditor,
        numericSliderConfig(
            QT_TR_NOOP("Auto-scroll interval"), kScreenshotScrollingAutoScrollIntervalMinimum,
            kScreenshotScrollingAutoScrollIntervalMaximum, [this](int milliseconds) {
                setScrollingAutoScrollIntervalMs(milliseconds);
                emit scrollingAutoScrollIntervalMsChanged(m_scrollingAutoScrollIntervalMs);
            }));
    m_scrollingAutoScrollIntervalEditor->setValueSuffix(tr("ms", "Auto-scroll interval unit"));
    configureScreenshotToolPaletteScrollingIntervalEditor(m_scrollingAutoScrollIntervalEditor,
                                                          actionButtonMetrics(m_physicalScale));
    layout->addWidget(m_scrollingAutoScrollIntervalEditor);
    connect(m_scrollingAutoScrollIntervalEditor, &adqt::widgets::AdButton::clicked, this, [this]() {
        if (m_scrollingAutoScrollIntervalMs != kScreenshotScrollingAutoScrollIntervalDefault) {
            setScrollingAutoScrollIntervalMs(kScreenshotScrollingAutoScrollIntervalDefault);
            emit scrollingAutoScrollIntervalMsChanged(m_scrollingAutoScrollIntervalMs);
        }
    });
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
    m_scrollingCaptureInterfaceCheckbox =
        new adqt::widgets::AdCheckbox(m_scrollingRecognitionControls);
    m_scrollingCaptureInterfaceCheckbox->setObjectName(
        QStringLiteral("screenshotScrollingCaptureInterface"));
    m_scrollingCaptureInterfaceCheckbox->setFocusPolicy(Qt::NoFocus);
    m_scrollingCaptureInterfaceCheckbox->setChecked(m_scrollingCaptureInterface);
    layout->addWidget(m_scrollingCaptureInterfaceCheckbox);
    connect(m_scrollingCaptureInterfaceCheckbox, &adqt::widgets::AdCheckbox::clicked, this,
            [this](bool checked) {
                m_scrollingCaptureInterface = checked;
                emit scrollingCaptureInterfaceChanged(checked);
            });
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    auto* separator = createStyleToolbarSeparator(m_scrollingRecognitionControls);
    separator->setObjectName(QStringLiteral("screenshotScrollingAutoScrollSeparator"));
    layout->addWidget(separator);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    layout->addWidget(m_scrollingVerticalButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    layout->addWidget(m_scrollingHorizontalButton);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    auto* movementSeparator = createStyleToolbarSeparator(m_scrollingRecognitionControls);
    movementSeparator->setObjectName(QStringLiteral("screenshotScrollingMovementSeparator"));
    layout->addWidget(movementSeparator);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    m_scrollingMoveHorizontalButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls,
        QT_TR_NOOP("Move selection horizontally (press and hold to drag)"),
        custom_outlined_icons::MoveSelectionHorizontal(), actionButtonMetrics(m_physicalScale));
    m_scrollingMoveVerticalButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls,
        QT_TR_NOOP("Move selection vertically (press and hold to drag)"),
        custom_outlined_icons::MoveSelectionVertical(), actionButtonMetrics(m_physicalScale));
    m_scrollingMoveHorizontalButton->setObjectName(
        QStringLiteral("screenshotScrollingMoveHorizontalButton"));
    m_scrollingMoveVerticalButton->setObjectName(
        QStringLiteral("screenshotScrollingMoveVerticalButton"));
    for (auto* button : {m_scrollingMoveHorizontalButton, m_scrollingMoveVerticalButton}) {
        button->installEventFilter(this);
        button->setCursor(button == m_scrollingMoveHorizontalButton ? Qt::SizeHorCursor
                                                                    : Qt::SizeVerCursor);
    }
    layout->addWidget(m_scrollingMoveHorizontalButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    layout->addWidget(m_scrollingMoveVerticalButton);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    auto* imageActionsSeparator = createStyleToolbarSeparator(m_scrollingRecognitionControls);
    imageActionsSeparator->setObjectName(
        QStringLiteral("screenshotScrollingImageActionsSeparator"));
    layout->addWidget(imageActionsSeparator);
    addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING * 2);
    m_scrollingSplitButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls, QT_TR_NOOP("Image splitting"),
        custom_outlined_icons::ImageSplitting(), actionButtonMetrics(m_physicalScale));
    m_scrollingSplitButton->setObjectName(
        QStringLiteral("screenshotScrollingImageSplittingButton"));
    layout->addWidget(m_scrollingSplitButton);
    addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
    connect(m_scrollingSplitButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::scrollingImageSplittingRequested);
    m_scrollingEditButton = createScreenshotToolPaletteStyleActionButton(
        m_scrollingRecognitionControls, QT_TR_NOOP("Image editing"),
        custom_outlined_icons::ImageEditing(), actionButtonMetrics(m_physicalScale));
    m_scrollingEditButton->setObjectName(QStringLiteral("screenshotScrollingImageEditingButton"));
    layout->addWidget(m_scrollingEditButton);
    connect(m_scrollingEditButton, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotToolPalette::scrollingImageEditingRequested);
    m_selectActionLayout->addWidget(m_scrollingRecognitionControls);
    updateScrollingCaptureInterfaceMetrics();
    connect(m_scrollingAutoScrollButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        m_scrollingAutoScroll = !m_scrollingAutoScroll;
        updateScrollingRecognitionButtons();
        emit scrollingAutoScrollChanged(m_scrollingAutoScroll);
    });
    connect(m_scrollingVerticalButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setScrollingRecognitionMode(ScreenshotScrollingRecognitionMode::Vertical);
    });
    connect(m_scrollingHorizontalButton, &adqt::widgets::AdButton::clicked, this, [this]() {
        setScrollingRecognitionMode(ScreenshotScrollingRecognitionMode::Horizontal);
    });
    updateScrollingRecognitionButtons();
}

void ScreenshotToolPalette::updateScrollingCaptureInterfaceMetrics() {
    auto* checkbox = m_scrollingCaptureInterfaceCheckbox;
    if (!checkbox)
        return;

    constexpr int indicatorSize = 16;
    constexpr int labelGap = 7;
    constexpr int endPadding = 4;
    const QString label = tr("Capture interface");
    const QString description =
        tr("When enabled, scrolling screenshots may include the screenshot toolbar and the "
           "scrolling screenshot thumbnail preview");
    checkbox->setText(label);
    checkbox->setAccessibleName(label);
    checkbox->setToolTip(description);
    checkbox->setAccessibleDescription(description);

    auto tokens = adqt::widgets::AdCheckbox::ComponentTokens{};
    tokens.metrics.checkboxSize = scaledMetric(indicatorSize);
    tokens.metrics.labelPaddingInlineStart = scaledMetric(labelGap);
    tokens.metrics.labelPaddingInlineEnd = scaledMetric(endPadding);
    checkbox->setComponentTokens(tokens);
    checkbox->setFixedHeight(actionButtonMetrics(m_physicalScale).buttonSize);

    // Measure the themed font and the scaled indicator together. Leave one logical
    // pixel for rounding when the row distributes its cumulative widths.
    const int referenceWidth = qCeil((checkbox->sizeHint().width() + 1) / m_physicalScale);
    const int rowWidth = actionButtonMetrics(1.0).buttonSize * 7 + referenceWidth +
                         screenshotToolbarReferenceWidth(m_scrollingAutoScrollIntervalEditor) +
                         STYLE_GROUP_SPACING * 13 + STYLE_ITEM_SPACING * 4 +
                         TOOLBAR_SEPARATOR_WIDTH * 3;
    stampScreenshotToolbarReferenceWidth(checkbox, referenceWidth);
    stampScreenshotToolbarReferenceWidth(m_scrollingRecognitionControls, rowWidth);
    for (StyleLayoutProfile& profile : m_styleLayoutProfiles) {
        if (profile.owner != m_scrollingRecognitionControls && profile.owner != m_selectActionPanel)
            continue;
        for (StyleLayoutSegment& segment : profile.segments) {
            if (segment.widget == checkbox || segment.widget == m_scrollingRecognitionControls)
                segment.referenceWidth = screenshotToolbarReferenceWidth(segment.widget);
        }
    }
}

bool ScreenshotToolPalette::ensureStyleFamily(Tool tool) {
    if (!m_options.enableStyleToolbar || m_releasingSecondaryResources ||
        !toolUsesStyleToolbar(tool)) {
        return false;
    }
    createSecondaryToolbarShell();
    const int key = static_cast<int>(tool);
    const MaterializationState state =
        m_styleFamilyStates.value(key, MaterializationState::Uninitialized);
    if (state == MaterializationState::Ready) {
        return true;
    }
    if (state == MaterializationState::Constructing) {
        return false;
    }

    const QVector<Tool> constructing{tool};
    for (Tool member : constructing) {
        m_styleFamilyStates.insert(static_cast<int>(member), MaterializationState::Constructing);
    }
    const bool parkDormantEditors =
        !m_styleReconcilePending && (!m_activeStyleTool.has_value() || *m_activeStyleTool != tool);
    if (parkDormantEditors) {
        for (const StyleEditorBinding& binding : std::as_const(m_styleEditorBindings)) {
            for (Tool boundTool : binding.tools) {
                m_styleControls->parkStyleEditors(static_cast<int>(boundTool), binding.controls);
            }
        }
    }
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family");
        createStyleFamily(tool);
    }
    initializeStyleLayoutProfiles();
    // The destination builder receives current-scale metrics, and activation applies its
    // scope-specific cumulative sizing. Avoid committing the intermediate two-row layout;
    // source eviction will publish the reconciled composition in one geometry commit.
    if (!m_styleReconcilePending) {
        applyScaledToolbarMetrics();
    }
    const bool ready = styleControlsForTool(tool) != nullptr;
    for (Tool member : constructing) {
        m_styleFamilyStates.insert(static_cast<int>(member),
                                   ready ? MaterializationState::Ready
                                         : MaterializationState::Uninitialized);
    }
    if (!ready) {
        return false;
    }
    {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.replay_materialized_state");
        replayMaterializedState(tool);
    }
    if (parkDormantEditors) {
        m_styleControls->parkStyleEditors(static_cast<int>(tool), styleControlsForTool(tool));
        if (m_activeStyleTool.has_value()) {
            m_styleControls->restoreStyleEditors(static_cast<int>(*m_activeStyleTool),
                                                 styleControlsForTool(*m_activeStyleTool));
        }
    }
    SNOW_SHOT_TOOLBAR_PERF_COUNTER("hydrate.style_family");
    return true;
}

void ScreenshotToolPalette::createStyleFamily(Tool tool) {
    if (m_rectangleStylePanel == nullptr || m_rectangleStyleLayout == nullptr) {
        return;
    }
    const auto makeHost = [this](QVector<adqt::widgets::AdRadioButtonGroup*>& modeGroups) {
        ScreenshotToolPaletteStyleFamilyHost host;
        host.registerRowLayout = [this](QBoxLayout* layout) {
            m_styleControlLayouts.push_back(layout);
        };
        host.addGroupSeparator = [this](QBoxLayout* layout) {
            addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
            layout->addWidget(createStyleToolbarSeparator(layout->parentWidget()));
            addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
        };
        host.addItemSpacing = [this](QBoxLayout* layout) {
            addStyleToolbarSpacing(layout, STYLE_ITEM_SPACING);
        };
        host.addGroupSpacing = [this](QBoxLayout* layout) {
            return addStyleToolbarSpacing(layout, STYLE_GROUP_SPACING);
        };
        host.insertGroupSpacing = [this](QBoxLayout* layout, int index) {
            insertStyleToolbarSpacing(layout, index, STYLE_GROUP_SPACING);
        };
        host.createSeparator = [this](QWidget* parent, const QString& objectName) {
            QFrame* separator = createStyleToolbarSeparator(parent);
            separator->setObjectName(objectName);
            return separator;
        };
        host.createModeSelector =
            [this,
             &modeGroups](QWidget* parent, const QString& objectName, int initialId,
                          const QVector<ScreenshotToolPaletteStyleModeSelectorOption>& options) {
                QVector<StyleModeOption> modes;
                modes.reserve(options.size());
                for (const ScreenshotToolPaletteStyleModeSelectorOption& option : options) {
                    modes.push_back({option.tooltip, option.icon, static_cast<Tool>(option.id)});
                }
                return createStyleModeSelector(parent, objectName, modes,
                                               static_cast<Tool>(initialId), modeGroups);
            };
        host.rowItemSpacing = scaledMetric(STYLE_ITEM_SPACING);
        return host;
    };

    if ((tool == Tool::Eraser || tool == Tool::RectangleEraser || tool == Tool::BrushEraser) &&
        styleControlsForTool(tool) == nullptr) {
        const auto host = makeHost(m_eraserModeGroups);
        QWidget* controls = m_styleControls->buildEraserFamily(
            static_cast<int>(tool), m_rectangleStylePanel, host,
            [this](double width) { setBrushEraserStrokeWidth(width); },
            [this]() { static_cast<void>(stepBrushEraserStrokeWidth(1)); },
            styleButtonMetrics(m_physicalScale));
        auto* layout = static_cast<QBoxLayout*>(controls->layout());
        host.addGroupSeparator(layout);
        auto* reset = createScreenshotToolPaletteActionButton(controls, "Reset",
                                                              outlined_icons::Reload(), true, false,
                                                              styleButtonMetrics(m_physicalScale));
        reset->setObjectName(QStringLiteral("screenshotResetCanvasButton"));
        applyDrawingShortcutTooltip(reset, QStringLiteral("Reset"));
        layout->addWidget(reset);
        connect(reset, &adqt::widgets::AdButton::clicked, this,
                &ScreenshotToolPalette::resetCanvasRequested);
        if (tool == Tool::BrushEraser) {
            m_brushEraserStyleControlsWidget = controls;
            registerStyleFamily(controls, {Tool::BrushEraser});
        } else {
            m_eraserStyleControlsWidget = controls;
            registerStyleFamily(controls, {Tool::Eraser, Tool::RectangleEraser});
        }
        return;
    }

    QWidget** shapeControlsSlot = tool == Tool::SpeechBubble ? &m_speechBubbleStyleControlsWidget
                                  : tool == Tool::Line       ? &m_lineStyleControlsWidget
                                  : tool == Tool::Brush      ? &m_brushStyleControlsWidget
                                                             : &m_rectangleStyleControlsWidget;
    if ((tool == Tool::Shape || tool == Tool::SpeechBubble || tool == Tool::Line ||
         tool == Tool::Brush) &&
        *shapeControlsSlot == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.shape");
        const ScreenshotToolPaletteShapeFamilyResult result = m_styleControls->buildShapeFamily(
            static_cast<int>(tool), m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        *shapeControlsSlot = result.controls;
        if (tool == Tool::Shape || tool == Tool::SpeechBubble) {
            m_shapeStyleGroupSeparator = result.shapeGroupSeparator;
            m_shapeStyleGroupSeparatorLeadingSpacing = result.shapeGroupSeparatorLeadingSpacing;
            m_shapeStyleGroupSeparatorTrailingSpacing = result.shapeGroupSeparatorTrailingSpacing;
        }
        registerStyleFamily(*shapeControlsSlot, {tool});
        return;
    }
    if (tool == Tool::Magnifier && m_magnifierStyleControlsWidget == nullptr) {
        m_magnifierStyleControlsWidget = m_styleControls->buildMagnifierFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_magnifierStyleControlsWidget, {Tool::Magnifier});
    }
    if (tool == Tool::Angle && m_angleStyleControlsWidget == nullptr) {
        m_angleStyleControlsWidget = m_styleControls->buildAngleFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_angleStyleControlsWidget, {Tool::Angle});
        return;
    }
    if (tool == Tool::Bracket && m_bracketStyleControlsWidget == nullptr) {
        m_bracketStyleControlsWidget = m_styleControls->buildBracketFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_bracketStyleControlsWidget, {Tool::Bracket});
        return;
    }
    if (tool == Tool::Distance && m_distanceStyleControlsWidget == nullptr) {
        m_distanceStyleControlsWidget = m_styleControls->buildDistanceFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_distanceStyleControlsWidget, {Tool::Distance});
        return;
    }
    if (tool == Tool::Arrow && m_arrowStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.arrow");
        m_arrowStyleControlsWidget = m_styleControls->buildArrowFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_arrowStyleControlsWidget, {Tool::Arrow});
        return;
    }
    if ((tool == Tool::RectangleHighlight && m_highlightStyleControlsWidget == nullptr) ||
        (tool == Tool::BrushHighlight && m_brushHighlightStyleControlsWidget == nullptr)) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.highlight");
        const ScreenshotToolPaletteHighlightFamilyResult result =
            m_styleControls->buildHighlightFamily(static_cast<int>(tool), m_rectangleStylePanel,
                                                  makeHost(m_highlightModeGroups),
                                                  styleButtonMetrics(m_physicalScale));
        if (result.rectangleControls != nullptr) {
            m_highlightStyleControlsWidget = result.rectangleControls;
            registerStyleFamily(m_highlightStyleControlsWidget, {Tool::RectangleHighlight});
        }
        if (result.penControls != nullptr) {
            m_brushHighlightStyleControlsWidget = result.penControls;
            registerStyleFamily(m_brushHighlightStyleControlsWidget, {Tool::BrushHighlight});
        }
        return;
    }
    if (tool == Tool::Spotlight && m_spotlightStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.spotlight");
        ScreenshotToolPaletteSpotlightCallbacks spotlightCallbacks;
        spotlightCallbacks.commitColor = [this](const QColor& color) {
            m_styleControls->styleState().spotlightConfig.color = color;
            m_styleControls->updateSpotlightColorControls(color);
            if (!m_replayingMaterializedState) {
                if (!submitStyleEdit(SnowCanvasSpotlightEdit{
                        m_styleControls->styleState().spotlightConfig, SnowCanvasSpotlightColor}))
                    return;
            }
        };
        spotlightCallbacks.previewColor = [this](const QColor& color) {
            m_styleControls->styleState().spotlightConfig.color = color;
            if (!m_replayingMaterializedState) {
                emit spotlightPreviewChanged(m_styleControls->styleState().spotlightConfig);
            }
        };
        spotlightCallbacks.setOpacity = [this](double opacity) {
            m_styleControls->styleState().spotlightConfig.opacity = std::clamp(opacity, 0.0, 1.0);
            if (!m_replayingMaterializedState) {
                if (!submitStyleEdit(SnowCanvasSpotlightEdit{
                        m_styleControls->styleState().spotlightConfig, SnowCanvasSpotlightOpacity}))
                    return;
            }
        };
        m_spotlightStyleControlsWidget = m_styleControls->buildSpotlightFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups), spotlightCallbacks,
            styleButtonMetrics(m_physicalScale));
        m_spotlightOpacityIcon = m_styleControls->spotlightOpacityIcon();
        m_spotlightOpacitySlider = m_styleControls->spotlightOpacitySlider();
        registerStyleFamily(m_spotlightStyleControlsWidget, {Tool::Spotlight});
        return;
    }
    if (tool == Tool::Text && m_textStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.text");
        m_textStyleControlsWidget =
            m_styleControls->buildTextFamily(m_rectangleStylePanel, makeHost(m_highlightModeGroups),
                                             styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_textStyleControlsWidget, {Tool::Text});
        return;
    }
    if (tool == Tool::SequenceNumber && m_sequenceNumberStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.serial_number");
        m_sequenceNumberStyleControlsWidget = m_styleControls->buildSequenceNumberFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_sequenceNumberStyleControlsWidget, {Tool::SequenceNumber});
        return;
    }
    if (tool == Tool::AutoFilter && m_autoFilterStyleControlsWidget == nullptr) {
        m_autoFilterEditor = createFilterEditor(
            {Tool::AutoFilter, QStringLiteral("screenshotAutoFilterStyleControls"),
             QStringLiteral("screenshotAutoFilterTypeSelect"),
             QStringLiteral("screenshotAutoFilterIntensityIcon"),
             QStringLiteral("screenshotAutoFilterIntensitySlider"), false});
        m_autoFilterStyleControlsWidget = m_autoFilterEditor.controls;
        auto* layout = static_cast<QHBoxLayout*>(m_autoFilterStyleControlsWidget->layout());
        layout->addWidget(createStyleToolbarSeparator(m_autoFilterStyleControlsWidget));
        ScreenshotToolPaletteSelectEditorConfig config;
        config.objectName = QStringLiteral("screenshotFillRegionsSelect");
        config.placeholder = QStringLiteral("Fill regions");
        config.accessibleName = QStringLiteral("Fill regions");
        config.tooltip = QStringLiteral("Fill regions");
        m_fillRegionsSelect =
            createScreenshotToolPaletteSelectEditor(m_autoFilterStyleControlsWidget, config,
                                                    styleButtonMetrics(m_physicalScale))
                .select;
        auto* model = new QStandardItemModel(m_fillRegionsSelect);
        const char* keys[] = {"text", "text_in_box", "image",     "avatar",
                              "icon", "message_box", "text_block"};
        const char* labels[] = {QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text in box"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Image"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Avatar"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Icon"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Message box"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text block")};
        for (int i = 0; i < 7; ++i) {
            const ScreenshotToolPaletteTranslationText text(labels[i]);
            auto* item = new QStandardItem(text.translated());
            setScreenshotToolPaletteItemTranslationSource(item, text);
            item->setData(QString::fromLatin1(keys[i]), adqt::widgets::AdSelect::DefaultValueRole);
            model->appendRow(item);
        }
        m_fillRegionsSelect->setModel(model);
        m_fillRegionsSelect->setEnabled(m_autoFilterAvailable);
        layout->addWidget(m_fillRegionsSelect);
        connect(m_fillRegionsSelect, &adqt::widgets::AdSelect::currentValueChanged,
                m_autoFilterStyleControlsWidget, [this](const QVariant& value) {
                    if (!value.isValid()) {
                        return;
                    }
                    if (m_autoFilterAvailable) {
                        emit autoFilterCategoryRequested(value.toString());
                    }
                    if (m_fillRegionsSelect) {
                        const QSignalBlocker blocker(m_fillRegionsSelect);
                        m_fillRegionsSelect->setCurrentValue(QVariant());
                    }
                });
        refreshFilterEditorState(m_autoFilterEditor, false);
        registerStyleFamily(m_autoFilterStyleControlsWidget, {Tool::AutoFilter});
        return;
    }
    if (tool == Tool::RectangleFilter && m_filterStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.filter");
        m_filterEditor = createFilterEditor(
            {Tool::RectangleFilter, QStringLiteral("screenshotFilterStyleControls"),
             QStringLiteral("screenshotFilterTypeSelect"),
             QStringLiteral("screenshotFilterIntensityIcon"),
             QStringLiteral("screenshotFilterIntensitySlider"), false});
        m_filterStyleControlsWidget = m_filterEditor.controls;
        refreshFilterEditorState(m_filterEditor, false);
        registerStyleFamily(m_filterStyleControlsWidget, {Tool::RectangleFilter});
        return;
    }
    if (tool == Tool::BrushFilter && m_brushFilterStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.filter");
        m_brushFilterEditor = createFilterEditor(
            {Tool::BrushFilter, QStringLiteral("screenshotPenFilterStyleControls"),
             QStringLiteral("screenshotPenFilterTypeSelect"),
             QStringLiteral("screenshotPenFilterIntensityIcon"),
             QStringLiteral("screenshotPenFilterIntensitySlider"), true});
        m_brushFilterStyleControlsWidget = m_brushFilterEditor.controls;
        refreshFilterEditorState(m_brushFilterEditor, true);
        registerStyleFamily(m_brushFilterStyleControlsWidget, {Tool::BrushFilter});
        return;
    }
    if (tool == Tool::Watermark && m_watermarkStyleControlsWidget == nullptr) {
        SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.watermark");
        m_watermarkStyleControlsWidget = m_styleControls->buildWatermarkFamily(
            m_rectangleStylePanel, makeHost(m_highlightModeGroups),
            styleButtonMetrics(m_physicalScale));
        registerStyleFamily(m_watermarkStyleControlsWidget, {Tool::Watermark});
    }
}

void ScreenshotToolPalette::replayMaterializedState(Tool tool) {
    m_replayingMaterializedState = true;
    m_styleControls->refreshThemeIcons(styleButtonMetrics(m_physicalScale));
    if (tool == Tool::Spotlight) {
        setSpotlightConfig(m_styleControls->styleState().spotlightConfig);
    }
    if (tool == Tool::Watermark) {
        m_styleControls->setWatermarkConfig(m_styleControls->styleState().m_watermarkConfig);
    }
    m_replayingMaterializedState = false;
}

void ScreenshotToolPalette::addRecordingControls(QBoxLayout* layout) {
    if (layout == nullptr) {
        return;
    }
    if (m_recordStartButton == nullptr) {
        m_recordStartButton = addActionButton("Start recording",
                                              primaryIcon(custom_outlined_icons::RecordingStart()));
        m_recordStopButton =
            addActionButton("Stop recording", custom_outlined_icons::RecordingStop(), true);
        m_recordPauseButton = addActionButton("Pause recording", outlined_icons::Pause());
        m_recordResumeButton = addActionButton(
            "Resume recording", primaryIcon(custom_outlined_icons::RecordingResume()));
        // Long-running start, stop, and copy operations report through
        // setRecordingSession(); use the isolated spinner surface like the
        // other toolbar busy indicators.
        for (auto* button : {m_recordStartButton, m_recordStopButton}) {
            button->setBusyIndicatorPresentation(
                adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);
        }

        m_recordDurationLabel = new QLabel(QStringLiteral("00:00:00"), m_mainPanel);
        m_recordDurationLabel->setObjectName(QStringLiteral("screenRecordingDuration"));
        m_recordDurationLabel->setAlignment(Qt::AlignCenter);
        m_recordDurationLabel->setAccessibleName(tr("Recording duration"));
        m_recordDurationLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

        m_recordMicrophoneButton =
            addActionButton("Record microphone", custom_outlined_icons::RecordingMicrophone());
        m_recordSystemAudioButton = addActionButton("Record system audio", outlined_icons::Sound());

        m_recordOpenFolderButton =
            addActionButton("Open recording folder", custom_outlined_icons::RecordingFolder());
        m_recordCloseButton = addActionButton("Close recording", outlined_icons::Close(), true);
        m_recordTrimButton = addActionButton("Trim video", custom_outlined_icons::RecordingTrim());
        m_recordSaveButton = addActionButton("Save to file", custom_outlined_icons::Save());
        m_recordTrimButton->setObjectName(QStringLiteral("screenRecordingTrim"));
        m_recordSaveButton->setObjectName(QStringLiteral("screenRecordingSave"));
        connect(m_recordTrimButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Trim); });
        connect(m_recordSaveButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Save); });
        m_recordCopyButton = addActionButton("Copy recording", outlined_icons::Copy());
        m_recordCopyButton->setBusyIndicatorPresentation(
            adqt::widgets::AdButton::BusyIndicatorPresentation::IsolatedSurface);

        connect(m_recordStartButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Start); });
        connect(m_recordStopButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Stop); });
        connect(m_recordPauseButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Pause); });
        connect(m_recordResumeButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Resume); });
        m_recordMicrophoneGainPopover = new RecordingAudioGainPopover(
            m_recordMicrophoneButton, RecordingAudioGainPopover::Source::Microphone, this);
        m_recordSystemAudioGainPopover = new RecordingAudioGainPopover(
            m_recordSystemAudioButton, RecordingAudioGainPopover::Source::SystemAudio, this);
        m_recordMicrophoneGainPopover->setGainDb(m_recordingMicrophoneGainDb);
        m_recordSystemAudioGainPopover->setGainDb(m_recordingSystemAudioGainDb);
        connect(m_recordMicrophoneGainPopover, &RecordingAudioGainPopover::gainChanged, this,
                [this](int gainDb) {
                    m_recordingMicrophoneGainDb = gainDb;
                    emit recordingMicrophoneGainChanged(gainDb);
                });
        connect(m_recordSystemAudioGainPopover, &RecordingAudioGainPopover::gainChanged, this,
                [this](int gainDb) {
                    m_recordingSystemAudioGainDb = gainDb;
                    emit recordingSystemAudioGainChanged(gainDb);
                });
        connect(m_recordMicrophoneGainPopover, &RecordingAudioGainPopover::visibleChanged, this,
                [this](bool visible) {
                    if (visible)
                        m_recordSystemAudioGainPopover->close();
                });
        connect(m_recordSystemAudioGainPopover, &RecordingAudioGainPopover::visibleChanged, this,
                [this](bool visible) {
                    if (visible)
                        m_recordMicrophoneGainPopover->close();
                });
        connect(m_recordMicrophoneButton, &adqt::widgets::AdButton::clicked, this,
                [this] { activateRecordingAudio(RecordingAudioControl::Microphone); });
        connect(m_recordSystemAudioButton, &adqt::widgets::AdButton::clicked, this,
                [this] { activateRecordingAudio(RecordingAudioControl::SystemAudio); });
        connect(m_recordOpenFolderButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::OpenFolder); });
        connect(m_recordCloseButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Close); });
        connect(m_recordCopyButton, &adqt::widgets::AdButton::clicked, this,
                [this] { invokeRecordingCommand(RecordingCommand::Copy); });
        for (const auto& item : toolbar_layout::recordingDescriptors()) {
            const QString itemId = QString::fromLatin1(item.id);
            if (auto* source = recordingActionSourceButton(itemId)) {
                source->setProperty("screenshotToolbarItemId", itemId);
                source->hide();
            }
        }
        m_recordStopButton->hide();
        m_recordResumeButton->hide();
        m_recordDurationLabel->hide();
        m_recordStartButton->setObjectName(QStringLiteral("screenRecordingStart"));
        m_recordStopButton->setObjectName(QStringLiteral("screenRecordingStop"));
        m_recordPauseButton->setObjectName(QStringLiteral("screenRecordingPause"));
        m_recordResumeButton->setObjectName(QStringLiteral("screenRecordingResume"));
        m_recordMicrophoneButton->setObjectName(QStringLiteral("screenRecordingMicrophone"));
        m_recordSystemAudioButton->setObjectName(QStringLiteral("screenRecordingSystemAudio"));
        m_recordOpenFolderButton->setObjectName(QStringLiteral("screenRecordingOpenFolder"));
        m_recordCloseButton->setObjectName(QStringLiteral("screenRecordingClose"));
        m_recordCopyButton->setObjectName(QStringLiteral("screenRecordingCopy"));
        m_recordDurationLabel->setProperty("screenshotToolbarItemId", QStringLiteral("duration"));
        updateRecordingControls();
        refreshRecordingShortcutTooltips();
    }

    bool hasContent = false;
    bool separatorPending = false;
    for (const QStringList& position : std::as_const(m_actionToolsLayout.positions)) {
        if (std::any_of(position.cbegin(), position.cend(), toolbar_layout::isSeparator)) {
            separatorPending = hasContent;
            continue;
        }
        QWidget* widget = nullptr;
        if (position == QStringList{QStringLiteral("duration")}) {
            widget = m_recordDurationLabel;
        } else {
            widget = createActionToolGroup(position);
        }
        if (widget == nullptr) {
            continue;
        }
        if (separatorPending) {
            addMainToolbarSeparator();
        } else if (hasContent) {
            addMainToolbarSpacing(TOOLBAR_ITEM_SPACING);
        }
        separatorPending = false;
        layout->addWidget(widget);
        widget->show();
        if (position == QStringList{QStringLiteral("start-stop")}) {
            layout->addWidget(widget == m_recordStartButton ? m_recordStopButton
                                                            : m_recordStartButton);
        } else if (position == QStringList{QStringLiteral("pause-resume")}) {
            layout->addWidget(widget == m_recordPauseButton ? m_recordResumeButton
                                                            : m_recordPauseButton);
        }
        hasContent = true;
    }
    updateRecordingControls();
    updateRecordingControlMetrics();
}

adqt::widgets::AdButton*
ScreenshotToolPalette::recordingActionSourceButton(const QString& itemId) const {
    if (itemId == QStringLiteral("start-stop")) {
        return m_recordingSession.state() == RecordingState::Idle ? m_recordStartButton
                                                                  : m_recordStopButton;
    }
    if (itemId == QStringLiteral("pause-resume")) {
        return m_recordingSession.state() == RecordingState::Paused ? m_recordResumeButton
                                                                    : m_recordPauseButton;
    }
    if (itemId == QStringLiteral("microphone"))
        return m_recordMicrophoneButton;
    if (itemId == QStringLiteral("system-audio"))
        return m_recordSystemAudioButton;
    if (itemId == QStringLiteral("open-folder"))
        return m_recordOpenFolderButton;
    if (itemId == QStringLiteral("close"))
        return m_recordCloseButton;
    if (itemId == QStringLiteral("trim"))
        return m_recordTrimButton;
    if (itemId == QStringLiteral("save"))
        return m_recordSaveButton;
    if (itemId == QStringLiteral("copy"))
        return m_recordCopyButton;
    return nullptr;
}

void ScreenshotToolPalette::activateRecordingAudio(RecordingAudioControl control) {
    const bool microphone = control == RecordingAudioControl::Microphone;
    if (m_recordingSession.state() != RecordingState::Idle) {
        auto* popover = microphone ? m_recordMicrophoneGainPopover : m_recordSystemAudioGainPopover;
        popover->openFromTrigger();
    } else if (microphone) {
        setRecordingMicrophoneEnabled(!m_recordingMicrophoneEnabled);
        emit recordingMicrophoneToggled(m_recordingMicrophoneEnabled);
    } else {
        setRecordingSystemAudioEnabled(!m_recordingSystemAudioEnabled);
        emit recordingSystemAudioToggled(m_recordingSystemAudioEnabled);
    }
}

void ScreenshotToolPalette::refreshRecordingAudioGainTriggers() {
    const auto refresh = [this](RecordingAudioGainPopover* popover, const QString& itemId) {
        if (popover == nullptr) {
            return;
        }
        for (const ActionToolGroup& group : std::as_const(m_actionToolGroups)) {
            if (group.entryItemId == itemId) {
                popover->setTrigger(group.trigger, !group.ownsTrigger);
                return;
            }
        }
        popover->setTrigger(recordingActionSourceButton(itemId));
    };
    refresh(m_recordMicrophoneGainPopover, QStringLiteral("microphone"));
    refresh(m_recordSystemAudioGainPopover, QStringLiteral("system-audio"));
}

void ScreenshotToolPalette::updateToolbarRowGeometry(bool styleToolbarVisible) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.update_row_geometry");
    if (m_rootLayout == nullptr || m_mainPanel == nullptr) {
        return;
    }

    if (m_rowOrderDirty) {
        m_rootLayout->removeWidget(m_mainPanel);
        if (m_recordTrimPanel)
            m_rootLayout->removeWidget(m_recordTrimPanel);
        if (m_selectActionPanel != nullptr) {
            m_rootLayout->removeWidget(m_selectActionPanel);
        }
        if (m_rectangleStylePanel != nullptr) {
            m_rootLayout->removeWidget(m_rectangleStylePanel);
        }
        if (m_recordExportSettingsPanel != nullptr) {
            m_rootLayout->removeWidget(m_recordExportSettingsPanel);
        }
        if (m_styleToolbarAboveMain) {
            if (m_recordTrimPanel)
                m_rootLayout->addWidget(m_recordTrimPanel, 0, Qt::AlignRight);
            if (m_selectActionPanel != nullptr) {
                m_rootLayout->addWidget(m_selectActionPanel, 0, Qt::AlignRight);
            }
            if (m_rectangleStylePanel != nullptr) {
                m_rootLayout->addWidget(m_rectangleStylePanel, 0, Qt::AlignRight);
            }
            if (m_recordExportSettingsPanel != nullptr) {
                m_rootLayout->addWidget(m_recordExportSettingsPanel, 0, Qt::AlignRight);
            }
            m_rootLayout->addWidget(m_mainPanel, 0, Qt::AlignRight);
        } else {
            m_rootLayout->addWidget(m_mainPanel, 0, Qt::AlignRight);
            if (m_recordTrimPanel)
                m_rootLayout->addWidget(m_recordTrimPanel, 0, Qt::AlignRight);
            if (m_selectActionPanel != nullptr) {
                m_rootLayout->addWidget(m_selectActionPanel, 0, Qt::AlignRight);
            }
            if (m_rectangleStylePanel != nullptr) {
                m_rootLayout->addWidget(m_rectangleStylePanel, 0, Qt::AlignRight);
            }
            if (m_recordExportSettingsPanel != nullptr) {
                m_rootLayout->addWidget(m_recordExportSettingsPanel, 0, Qt::AlignRight);
            }
        }
        m_rowOrderDirty = false;
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("layout.row_reorder");
#if defined(SNOW_SHOT_TEST_HOOKS)
        ++m_rootRowReorderCount;
#endif
    }
    // `isVisible()` is false while the palette's parent is hidden, even when
    // the child has never been explicitly hidden. Use the child visibility
    // state so a new palette hides its secondary rows before first display.
    if (m_selectActionPanel != nullptr &&
        m_selectActionPanel->isHidden() == m_actionToolbarTargetVisible) {
        m_selectActionPanel->setVisible(m_actionToolbarTargetVisible);
    }
    if (m_rectangleStylePanel != nullptr &&
        m_rectangleStylePanel->isHidden() == styleToolbarVisible) {
        m_rectangleStylePanel->setVisible(styleToolbarVisible);
    }
    if (m_recordExportSettingsPanel != nullptr &&
        m_recordExportSettingsPanel->isHidden() == m_recordExportSettingsVisible) {
        m_recordExportSettingsPanel->setVisible(m_recordExportSettingsVisible);
    }
}

void ScreenshotToolPalette::setActiveToolButton(adqt::widgets::AdButton* activeButton) {
    m_activeToolButton = activeButton;
    adqt::widgets::AdButton* buttons[] = {
        m_moveButton,        m_selectButton,
        m_shapeButton,       m_speechBubbleButton,
        m_arrowButton,       m_distanceButton,
        m_angleButton,       m_bracketButton,
        m_lineButton,        m_brushButton,
        m_highlighterButton, m_spotlightButton,
        m_magnifierButton,   m_eraserButton,
        m_filterButton,      m_watermarkButton,
        m_textButton,        m_sequenceNumberButton,
        m_ocrButton,         m_textTranslationButton,
        m_tableButton,       m_scrollingScreenshotButton,
    };

    for (adqt::widgets::AdButton* button : buttons) {
        if (button == nullptr) {
            continue;
        }

        setScreenshotToolPaletteButtonActive(button, button == activeButton);
    }
    for (const DrawingToolGroup& group : std::as_const(m_drawingToolGroups)) {
        if (group.trigger != nullptr) {
            setScreenshotToolPaletteButtonActive(group.trigger, group.trigger == activeButton);
        }
    }
    const auto& definitions = toolbar_layout::drawingEditorDescriptors();
    const QString activeId = m_activeTool.has_value()
                                 ? drawingToolItemId(toolbarFacingDrawingTool(*m_activeTool))
                                 : QString();
    const auto activeDescriptor =
        std::find_if(definitions.cbegin(), definitions.cend(), [&activeId](const auto& candidate) {
            return activeId == QLatin1String(candidate.id);
        });
    const int activeValue = activeDescriptor == definitions.cend()
                                ? -1
                                : static_cast<int>(activeDescriptor - definitions.cbegin());
    const bool groupButtonsFollowActiveTool =
        toolbar_settings::DrawingSettings().alwaysShowFirstToolbarGroupButton();
    for (int index = 0; index < m_drawingToolGroups.size(); ++index) {
        const DrawingToolGroup& group = m_drawingToolGroups.at(index);
        if (groupButtonsFollowActiveTool && group.ownsTrigger &&
            group.trigger->property("screenshotToolbarItemId").toString() !=
                toolbarGroupEntryItemId(group, activeId)) {
            refreshDrawingToolGroup(index);
        } else {
            updateScreenshotToolPaletteOptionPopoverEditor(group.optionButtons, group.optionValues,
                                                           activeValue);
        }
    }
    refreshActionToolGroups();
    const int activeToolValue =
        m_activeTool.has_value() ? static_cast<int>(toolbarFacingDrawingTool(*m_activeTool)) : -1;
    updateScreenshotToolPaletteOptionPopoverEditor(m_tableQrOptionButtons, m_tableQrOptionValues,
                                                   activeToolValue);
}

#if defined(SNOW_SHOT_TEST_HOOKS)
std::optional<ScreenshotToolPalette::Tool> ScreenshotToolPalette::activeToolForTests() const {
    return m_activeTool;
}

quint64 ScreenshotToolPalette::styleStateNoopCountForTests() const {
    return m_styleStateNoopCount +
           (m_styleControls != nullptr ? m_styleControls->styleStateNoopCount() : 0);
}

quint64 ScreenshotToolPalette::propertyGroupRefreshCountForTests() const {
    return m_propertyGroupRefreshCount +
           (m_styleControls != nullptr ? m_styleControls->propertyGroupRefreshCount() : 0);
}

quint64 ScreenshotToolPalette::layoutCommitCountForTests() const {
    return m_layoutCommitCount;
}

SnowCanvasStyleDefaults ScreenshotToolPalette::styleStateForTests() const {
    return m_styleControls->creationStyleDefaults();
}

ScreenshotToolPalette::MaterializationState
ScreenshotToolPalette::actionFamilyStateForTests(ActionFamily family) const {
    return m_actionFamilyStates.value(static_cast<int>(family),
                                      MaterializationState::Uninitialized);
}

ScreenshotToolPalette::MaterializationState
ScreenshotToolPalette::styleFamilyStateForTests(Tool tool) const {
    return m_styleFamilyStates.value(static_cast<int>(tool), MaterializationState::Uninitialized);
}

ScreenshotToolPalette::StyleReconcileStats
ScreenshotToolPalette::lastStyleReconcileStatsForTests() const {
    const ScreenshotToolPaletteStyleReconcileStats stats = m_styleControls->lastReconcileStats();
    return {stats.retained, stats.created, stats.destroyed};
}

qsizetype ScreenshotToolPalette::loadedDrawTemplateCountForTests() const {
    return m_drawTemplateRecords.size();
}

adqt::widgets::AdModal* ScreenshotToolPalette::recordingEffectSettingsModalForTests() const {
    return m_recordSettingsModal;
}
#endif

QWidget* ScreenshotToolPalette::styleControlsForTool(Tool tool) const {
    for (const StyleEditorBinding& binding : m_styleEditorBindings) {
        if (binding.tools.contains(tool)) {
            return binding.controls;
        }
    }
    return nullptr;
}

bool ScreenshotToolPalette::setStyleControlsActive(Tool tool) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.set_style_controls_active");
    synchronizeFilterModeGroups(tool);
    if (tool == Tool::Eraser || tool == Tool::RectangleEraser || tool == Tool::BrushEraser) {
        for (auto* group : m_eraserModeGroups)
            if (group != nullptr)
                group->setCheckedId(static_cast<int>(tool));
    }
    if (tool == Tool::RectangleHighlight || tool == Tool::BrushHighlight) {
        for (adqt::widgets::AdRadioButtonGroup* group : m_highlightModeGroups) {
            if (group != nullptr) {
                group->setCheckedId(static_cast<int>(tool));
            }
        }
    }
    if (m_activeStyleTool.has_value() && *m_activeStyleTool == tool) {
        return false;
    }
    m_activeStyleTool = tool;

    m_activeStyleControlsWidget = styleControlsForTool(tool);
    if (m_styleControls != nullptr) {
        m_styleControls->setLineControlsActive(tool == Tool::Line);
        m_styleControls->setBrushControlsActive(tool == Tool::Brush);
        m_styleControls->setHighlightControlsActive(tool == Tool::RectangleHighlight);
        m_styleControls->setBrushHighlightControlsActive(tool == Tool::BrushHighlight);
        m_styleControls->setArrowControlsActive(tool == Tool::Arrow);
        m_styleControls->setDistanceControlsActive(tool == Tool::Distance);
        m_styleControls->setAngleControlsActive(tool == Tool::Angle);
        m_styleControls->setBracketControlsActive(tool == Tool::Bracket);
        m_styleControls->setTextControlsActive(tool == Tool::Text);
        m_styleControls->setSpeechBubbleControlsActive(tool == Tool::SpeechBubble);
    }
    applyStyleMetricsForScope(m_activeStyleControlsWidget);
    for (const StyleEditorBinding& binding : std::as_const(m_styleEditorBindings)) {
        if (binding.controls != nullptr) {
            const bool active = binding.controls == m_activeStyleControlsWidget;
            if (m_scaleScope != nullptr) {
                m_scaleScope->setSubtreeDeferred(binding.controls, !active);
                if (active)
                    m_scaleScope->applyCurrentScaleToSubtree(binding.controls);
            }
            binding.controls->setVisible(active);
        }
    }
    if (m_rectangleStyleLayout != nullptr) {
        m_rectangleStyleLayout->invalidate();
    }
    applyCumulativeStyleLayoutMetrics(m_activeStyleControlsWidget);
    // The cumulative row sizing pass may round nested slider widths up or down
    // to fit the row. Reapply the compact editor metrics so filter and
    // spotlight sliders retain their explicit, shared width at every scale.
    if (m_activeStyleControlsWidget == m_filterStyleControlsWidget) {
        refreshFilterEditorMetrics(m_filterEditor);
    } else if (m_activeStyleControlsWidget == m_brushFilterStyleControlsWidget) {
        refreshFilterEditorMetrics(m_brushFilterEditor);
    } else if (m_activeStyleControlsWidget == m_spotlightStyleControlsWidget) {
        ScreenshotToolPaletteSliderEditor spotlightEditor;
        spotlightEditor.icon = m_spotlightOpacityIcon;
        spotlightEditor.slider = m_spotlightOpacitySlider;
        spotlightEditor.iconRef = custom_outlined_icons::Opacity();
        spotlightEditor.baseIconSize = COMPACT_SLIDER_ICON_SIZE;
        spotlightEditor.baseSliderWidth = COMPACT_SLIDER_WIDTH;
        configureScreenshotToolPaletteSliderEditor(spotlightEditor,
                                                   styleButtonMetrics(m_physicalScale));
    }
    return true;
}

bool ScreenshotToolPalette::applyActiveToolSecondaryToolbarVisibility() {
    if (m_recordTrimPanel || m_recordExportSettingsVisible) {
        return setSecondaryToolbarVisibility(false, false);
    }
    if (!m_activeTool.has_value()) {
        return setSecondaryToolbarVisibility(false, false);
    }
    return setSecondaryToolbarVisibility(
        toolUsesActionToolbar(*m_activeTool, m_moveOptionsToolbarVisible),
        toolUsesStyleToolbar(*m_activeTool));
}

bool ScreenshotToolPalette::activeToolUsesStyleToolbar() const {
    return m_activeTool.has_value() && toolUsesStyleToolbar(*m_activeTool);
}

std::optional<ScreenshotToolPalette::RecordingCommand>
ScreenshotToolPalette::recordingShortcutCommand(const QString& id) const {
    if (id == QStringLiteral("export"))
        return RecordingCommand::Stop;
    if (id == QStringLiteral("toggle_recording")) {
        if (m_recordingSession.state() == RecordingState::Idle)
            return RecordingCommand::Start;
        return recordingItemCommand(QStringLiteral("pause-resume"));
    }
    if (id == QStringLiteral("copy_to_clipboard"))
        return RecordingCommand::Copy;
    if (id == QStringLiteral("end_recording"))
        return RecordingCommand::Close;
    return std::nullopt;
}

std::optional<ScreenshotToolPalette::RecordingCommand>
ScreenshotToolPalette::recordingItemCommand(const QString& id) const {
    if (id == QStringLiteral("start-stop"))
        return m_recordingSession.state() == RecordingState::Idle ? RecordingCommand::Start
                                                                  : RecordingCommand::Stop;
    if (id == QStringLiteral("pause-resume"))
        return m_recordingSession.state() == RecordingState::Paused ? RecordingCommand::Resume
                                                                    : RecordingCommand::Pause;
    if (id == QStringLiteral("copy"))
        return RecordingCommand::Copy;
    if (id == QStringLiteral("trim"))
        return RecordingCommand::Trim;
    if (id == QStringLiteral("save"))
        return RecordingCommand::Save;
    if (id == QStringLiteral("close"))
        return RecordingCommand::Close;
    if (id == QStringLiteral("open-folder"))
        return RecordingCommand::OpenFolder;
    return std::nullopt;
}

bool ScreenshotToolPalette::invokeRecordingCommand(RecordingCommand command) {
    if (!m_options.showRecordingControls || !isEnabled() ||
        !m_recordingSession.allows(command, m_recordTrimPanel != nullptr, m_recordTrimBusy))
        return false;
    switch (command) {
    case RecordingCommand::Start:
        emit recordingStartRequested();
        break;
    case RecordingCommand::Stop:
        emit recordingStopRequested();
        break;
    case RecordingCommand::Pause:
        emit recordingPauseRequested();
        break;
    case RecordingCommand::Resume:
        emit recordingResumeRequested();
        break;
    case RecordingCommand::Copy:
        emit recordingCopyRequested();
        break;
    case RecordingCommand::Save:
        emit recordingSaveRequested();
        break;
    case RecordingCommand::Trim:
        emit recordingTrimRequested();
        break;
    case RecordingCommand::Close:
        emit recordingCloseRequested();
        break;
    case RecordingCommand::OpenFolder:
        emit recordingOpenFolderRequested();
        break;
    }
    return true;
}

bool ScreenshotToolPalette::canActivateRecordingShortcut(const QString& id) const {
    const auto command = recordingShortcutCommand(id);
    return command && m_options.showRecordingControls && isEnabled() &&
           m_recordingSession.allows(*command, m_recordTrimPanel != nullptr, m_recordTrimBusy);
}

bool ScreenshotToolPalette::activateRecordingShortcut(const QString& id) {
    const auto command = recordingShortcutCommand(id);
    return command && invokeRecordingCommand(*command);
}

void ScreenshotToolPalette::refreshRecordingShortcutTooltips() {
    applyScreenRecordingShortcutTooltip(m_recordStopButton, QStringLiteral("Stop recording"),
                                        QStringLiteral("export"));
    applyScreenRecordingShortcutTooltip(m_recordStartButton, QStringLiteral("Start recording"),
                                        QStringLiteral("toggle_recording"));
    applyScreenRecordingShortcutTooltip(m_recordPauseButton, QStringLiteral("Pause recording"),
                                        QStringLiteral("toggle_recording"));
    applyScreenRecordingShortcutTooltip(m_recordResumeButton, QStringLiteral("Resume recording"),
                                        QStringLiteral("toggle_recording"));
    applyScreenRecordingShortcutTooltip(m_recordCopyButton, QStringLiteral("Copy recording"),
                                        QStringLiteral("copy_to_clipboard"));
    applyScreenRecordingShortcutTooltip(m_recordCloseButton, QStringLiteral("Close recording"),
                                        QStringLiteral("end_recording"));
    if (m_options.showRecordingControls) {
        refreshActionToolGroups();
    }
}

void ScreenshotToolPalette::updateRecordingControls() {
    const bool idle = m_recordingSession.state() == RecordingState::Idle;
    const bool recording = m_recordingSession.state() == RecordingState::Recording;
    const bool paused = m_recordingSession.state() == RecordingState::Paused;
    const bool active = recording || paused;
    const bool busy = recordingBusy();
    const auto allowed = [this](RecordingCommand command) {
        return m_recordingSession.allows(command, m_recordTrimPanel != nullptr, m_recordTrimBusy);
    };
    const bool animatedFormat = snow_shot::presentation::recordingMedia(m_recordingOutputFormat) ==
                                snow_shot::presentation::RecordingMedia::Animation;
    updateRecordingExportSettingsControls();
    const auto directlyVisible = [this](const adqt::widgets::AdButton* button, bool phaseVisible) {
        return button != nullptr && phaseVisible && m_mainPanel != nullptr &&
               m_mainPanel->contentLayout()->indexOf(button) >= 0;
    };
    const bool startVisible = directlyVisible(m_recordStartButton, idle);
    const bool stopVisible = directlyVisible(m_recordStopButton, active);
    const bool pauseVisible = directlyVisible(m_recordPauseButton, !paused);
    const bool resumeVisible = directlyVisible(m_recordResumeButton, paused);
    const bool visibilityChanged =
        (m_recordStartButton != nullptr && m_recordStartButton->isHidden() == startVisible) ||
        (m_recordStopButton != nullptr && m_recordStopButton->isHidden() == stopVisible) ||
        (m_recordPauseButton != nullptr && m_recordPauseButton->isHidden() == pauseVisible) ||
        (m_recordResumeButton != nullptr && m_recordResumeButton->isHidden() == resumeVisible);

    if (m_recordStartButton != nullptr) {
        m_recordStartButton->setVisible(startVisible);
        m_recordStartButton->setEnabled(allowed(RecordingCommand::Start));
        // Both the delayed-start countdown and the backend start itself keep
        // Start disabled; both report progress through its loading spinner.
        const auto operation = m_recordingSession.busyOperation();
        m_recordStartButton->setBusy(operation == RecordingBusyOperation::Starting ||
                                     operation == RecordingBusyOperation::CountingDown);
    }
    if (m_recordStopButton != nullptr) {
        m_recordStopButton->setVisible(stopVisible);
        m_recordStopButton->setEnabled(allowed(RecordingCommand::Stop));
        m_recordStopButton->setBusy(m_recordingSession.busyOperation() ==
                                    RecordingBusyOperation::Stopping);
    }
    if (m_recordPauseButton != nullptr) {
        const bool pauseEnabled = allowed(RecordingCommand::Pause);
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();

        // Mirror the original recording toolbar: pause is a text action whose
        // glyph becomes warning-yellow only while a recording is in progress.
        // With no explicit tint in every other state, the disabled palette
        // supplies the normal gray visual.
        setScreenshotToolPaletteButtonActive(m_recordPauseButton, false);
        m_recordPauseButton->setIconRef(pauseEnabled
                                            ? snow_shot::presentation::icons::withPrimaryColor(
                                                  outlined_icons::Pause(), scheme.map.colorWarning)
                                            : outlined_icons::Pause());
        m_recordPauseButton->setVisible(pauseVisible);
        m_recordPauseButton->setEnabled(pauseEnabled);
    }
    if (m_recordResumeButton != nullptr) {
        m_recordResumeButton->setVisible(resumeVisible);
        m_recordResumeButton->setEnabled(allowed(RecordingCommand::Resume));
    }
    if (m_recordMicrophoneButton != nullptr) {
        const bool microphoneControlEnabled = !m_recordTrimPanel && !busy && !animatedFormat &&
                                              (idle || m_recordingMicrophoneEnabled);
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
        const QColor microphoneIconColor =
            m_recordingMicrophoneEnabled ? scheme.map.colorSuccess : scheme.map.colorTextQuaternary;

        // The audio setting controls both glyph and tint. Temporarily disabling
        // interaction while recording must not imply that audio is muted.
        setScreenshotToolPaletteButtonActive(m_recordMicrophoneButton, false);
        m_recordMicrophoneButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            m_recordingMicrophoneEnabled ? custom_outlined_icons::RecordingMicrophone()
                                         : custom_outlined_icons::RecordingMicrophoneOff(),
            microphoneIconColor));
        m_recordMicrophoneButton->setEnabled(microphoneControlEnabled);
        if (m_recordMicrophoneGainPopover) {
            m_recordMicrophoneGainPopover->setAudioEnabled(m_recordingMicrophoneEnabled);
            m_recordMicrophoneGainPopover->setAvailable(microphoneControlEnabled);
        }
        m_recordMicrophoneButton->setToolTip(
            animatedFormat ? tr("Animated recording formats do not contain audio")
                           : tr("Record microphone"));
        m_recordMicrophoneButton->setAccessibleName(tr("Record microphone"));
        m_recordMicrophoneButton->setAccessibleDescription(
            animatedFormat ? tr("Animated recording formats do not contain audio") : QString());
    }
    if (m_recordSystemAudioButton != nullptr) {
        const bool systemAudioControlEnabled = !m_recordTrimPanel && !busy && !animatedFormat &&
                                               (idle || m_recordingSystemAudioEnabled);
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
        const QColor systemAudioIconColor = m_recordingSystemAudioEnabled
                                                ? scheme.map.colorSuccess
                                                : scheme.map.colorTextQuaternary;

        // Keep the speaker glyph and tint consistent with its audio setting.
        setScreenshotToolPaletteButtonActive(m_recordSystemAudioButton, false);
        m_recordSystemAudioButton->setIconRef(snow_shot::presentation::icons::withPrimaryColor(
            m_recordingSystemAudioEnabled ? outlined_icons::Sound()
                                          : custom_outlined_icons::RecordingSpeakerOff(),
            systemAudioIconColor));
        m_recordSystemAudioButton->setEnabled(systemAudioControlEnabled);
        if (m_recordSystemAudioGainPopover) {
            m_recordSystemAudioGainPopover->setAudioEnabled(m_recordingSystemAudioEnabled);
            m_recordSystemAudioGainPopover->setAvailable(systemAudioControlEnabled);
        }
        m_recordSystemAudioButton->setToolTip(
            animatedFormat ? tr("Animated recording formats do not contain audio")
                           : tr("Record system audio"));
        m_recordSystemAudioButton->setAccessibleName(tr("Record system audio"));
        m_recordSystemAudioButton->setAccessibleDescription(
            animatedFormat ? tr("Animated recording formats do not contain audio") : QString());
    }
    if (m_recordCloseButton != nullptr) {
        // Close retires the recording UI while pending backend work finishes independently.
        m_recordCloseButton->setEnabled(true);
    }
    if (m_recordCopyButton != nullptr) {
        const bool copyEnabled = allowed(RecordingCommand::Copy);
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
        setScreenshotToolPaletteButtonActive(m_recordCopyButton, false);
        m_recordCopyButton->setIconRef(copyEnabled
                                           ? snow_shot::presentation::icons::withPrimaryColor(
                                                 outlined_icons::Copy(), scheme.map.colorPrimary)
                                           : outlined_icons::Copy());
        m_recordCopyButton->setEnabled(copyEnabled);
        m_recordCopyButton->setBusy(m_recordingSession.busyOperation() ==
                                    RecordingBusyOperation::Copying);
    }

    if (m_recordTrimButton) {
        m_recordTrimButton->setEnabled(allowed(RecordingCommand::Trim));
        setScreenshotToolPaletteButtonActive(m_recordTrimButton, m_recordTrimPanel != nullptr);
        m_recordSaveButton->setEnabled(allowed(RecordingCommand::Save));
    }
    if (m_recordTrimPanel) {
        m_recordTrimPanel->setEnabled(!m_recordTrimBusy);
        for (auto* button : m_mainPanel->findChildren<adqt::widgets::AdButton*>()) {
            const bool groupTrigger =
                std::any_of(m_actionToolGroups.cbegin(), m_actionToolGroups.cend(),
                            [button](const ActionToolGroup& group) {
                                return group.ownsTrigger && group.trigger == button;
                            });
            if (button != m_recordTrimButton && button != m_recordSaveButton &&
                button != m_recordStartButton && button != m_recordCopyButton &&
                button != m_recordCloseButton && button != m_recordOpenFolderButton &&
                !groupTrigger)
                button->setEnabled(false);
        }
    }
    refreshActionToolGroups();
    if (visibilityChanged) {
        updateToolbarGeometry();
        emit visibleContentChanged();
    }
}

void ScreenshotToolPalette::updateRecordingControlMetrics() {
    if (m_recordDurationLabel == nullptr) {
        return;
    }
    QFont font = m_recordDurationLabel->font();
    font.setPixelSize(scaledMetric(RECORDING_DURATION_FONT_SIZE));
    font.setWeight(QFont::Normal);
    m_recordDurationLabel->setFont(font);
    const QFontMetricsF metrics(font);
    qreal digitWidth = 0;
    for (char digit = '0'; digit <= '9'; ++digit) {
        digitWidth = qMax(digitWidth, metrics.horizontalAdvance(QLatin1Char(digit)));
    }
    // Reserve the widest digit in every slot so timer ticks cannot resize the toolbar.
    const qsizetype digitCount = m_recordDurationLabel->text().size() - 2;
    const int textWidth = qCeil(digitWidth * static_cast<qreal>(digitCount) +
                                2 * metrics.horizontalAdvance(QLatin1Char(':')));
    m_recordDurationLabel->setFixedSize(textWidth +
                                            2 * scaledMetric(RECORDING_DURATION_HORIZONTAL_PADDING),
                                        scaledMetric(screenshot_action_toolbar::ControlSize));
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    m_recordDurationLabel->setStyleSheet(
        QStringLiteral("color: %1;").arg(scheme.map.colorTextSecondary.name(QColor::HexArgb)));
}

QPoint ScreenshotToolPalette::contentOffset() const {
    return QPoint(m_shadowMargins.left(), m_shadowMargins.top());
}

QSize ScreenshotToolPalette::contentSizeForVisibleRows() const {
    int width = 0;
    int height = 0;
    int visibleRows = 0;
    const auto appendPanel = [&](const QWidget* panel, bool visible) {
        if (panel == nullptr || !visible) {
            return;
        }

        QSize panelSize = panel->size();
        if (panelSize.isEmpty()) {
            panelSize = panel->sizeHint();
        }
        if (panelSize.isEmpty()) {
            return;
        }

        width = std::max(width, panelSize.width());
        height += panelSize.height();
        ++visibleRows;
    };

    appendPanel(m_mainPanel, m_mainPanel != nullptr);
    const QWidget* secondaryPanel = m_recordTrimPanel               ? m_recordTrimPanel.data()
                                    : m_recordExportSettingsVisible ? m_recordExportSettingsPanel
                                    : m_actionToolbarTargetVisible  ? m_selectActionPanel
                                    : m_styleToolbarTargetVisible   ? m_rectangleStylePanel
                                                                    : nullptr;
    appendPanel(secondaryPanel, secondaryPanel != nullptr);

    if (visibleRows > 1) {
        height += scaledMetric(TOOLBAR_ROW_SPACING) * (visibleRows - 1);
    }

    return QSize(width, height);
}

QSize ScreenshotToolPalette::fullContentSize() const {
    const auto panelSize = [](const QWidget* panel) {
        if (panel == nullptr) {
            return QSize();
        }
        QSize size = panel->size();
        if (size.isEmpty()) {
            size = panel->sizeHint();
        }
        return size;
    };

    const QSize mainSize = panelSize(m_mainPanel);
    QSize maximumSecondarySize = panelSize(m_selectActionPanel);
    maximumSecondarySize = maximumSecondarySize.expandedTo(maximumSecondaryToolbarSizeHint());
    maximumSecondarySize = maximumSecondarySize.expandedTo(panelSize(m_recordExportSettingsPanel));
    maximumSecondarySize = maximumSecondarySize.expandedTo(panelSize(m_recordTrimPanel));
    if (maximumSecondarySize.isEmpty()) {
        return mainSize;
    }

    return QSize(std::max(mainSize.width(), maximumSecondarySize.width()),
                 mainSize.height() + scaledMetric(TOOLBAR_ROW_SPACING) +
                     maximumSecondarySize.height());
}

QRect ScreenshotToolPalette::panelContentRect(const QWidget* panel) const {
    if (panel == nullptr) {
        return QRect();
    }
    return panel->geometry().translated(-contentOffset());
}

ScreenshotToolbarPlacementSnapshot ScreenshotToolPalette::buildPlacementSnapshot() const {
    ScreenshotToolbarPlacementSnapshot snapshot;
    snapshot.contentOffset = m_layoutResult.contentOffset;
    snapshot.contentSize = m_layoutResult.contentSize;

    if (m_mainPanel == nullptr) {
        return snapshot;
    }

    QSize mainSize = m_mainPanel->size();
    if (mainSize.isEmpty()) {
        mainSize = m_mainPanel->sizeHint();
    }
    if (mainSize.isEmpty()) {
        return snapshot;
    }

    const QWidget* secondaryPanel = nullptr;
    if (m_recordTrimPanel) {
        secondaryPanel = m_recordTrimPanel;
    } else if (m_recordExportSettingsVisible) {
        secondaryPanel = m_recordExportSettingsPanel;
    } else if (m_actionToolbarTargetVisible) {
        secondaryPanel = m_selectActionPanel;
    } else if (m_styleToolbarTargetVisible) {
        secondaryPanel = m_rectangleStylePanel;
    }

    QSize secondarySize;
    if (secondaryPanel != nullptr) {
        secondarySize = secondaryPanel->size();
        if (secondarySize.isEmpty()) {
            secondarySize = secondaryPanel->sizeHint();
        }
    }

    const bool hasSecondary = !secondarySize.isEmpty();
    const int visibleWidth = std::max(mainSize.width(), hasSecondary ? secondarySize.width() : 0);
    const int rowSpacing = hasSecondary ? scaledMetric(TOOLBAR_ROW_SPACING) : 0;
    const int visibleHeight =
        mainSize.height() + rowSpacing + (hasSecondary ? secondarySize.height() : 0);
    snapshot.visibleContentSize = QSize(visibleWidth, visibleHeight);

    // Both rows share the content area's right edge.  Derive it from the
    // visible extent rather than a child geometry that may still be pending a
    // parent-layout activation during a first display.
    const int right = visibleWidth - 1;
    const QRect bottomMain(QPoint(right - mainSize.width() + 1, 0), mainSize);
    const int topMainY = hasSecondary ? secondarySize.height() + rowSpacing : 0;
    const QRect topMain(QPoint(right - mainSize.width() + 1, topMainY), mainSize);
    QRect bottomSecondary;
    QRect topSecondary;
    if (hasSecondary) {
        const int secondaryX = right - secondarySize.width() + 1;
        bottomSecondary = QRect(QPoint(secondaryX, mainSize.height() + rowSpacing), secondarySize);
        topSecondary = QRect(
            QPoint(secondaryX, topMain.top() - rowSpacing - secondarySize.height()), secondarySize);
    }

    const auto occupied = [](const QRect& mainRect, const QRect& secondaryRect) {
        return secondaryRect.isEmpty() ? mainRect : mainRect.united(secondaryRect);
    };
    snapshot.bottom = ScreenshotToolbarPlacementGeometry{bottomMain, bottomSecondary,
                                                         occupied(bottomMain, bottomSecondary)};
    snapshot.top =
        ScreenshotToolbarPlacementGeometry{topMain, topSecondary, occupied(topMain, topSecondary)};
    return snapshot;
}

void ScreenshotToolPalette::setAutoFilterAvailable(bool available) {
    m_autoFilterAvailable = available;
    if (m_fillRegionsSelect) {
        m_fillRegionsSelect->setEnabled(available);
    }
}

void ScreenshotToolPalette::setLatexState(bool enabled, bool busy) {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_latexButton) {
        m_latexButton->setEnabled(enabled);
        m_latexButton->setBusy(busy);
    }
    refreshActionToolGroups();
#else
    Q_UNUSED(enabled);
    Q_UNUSED(busy);
#endif
}

void ScreenshotToolPalette::setRecordingMicrophoneGainDb(int gainDb) {
    m_recordingMicrophoneGainDb = std::clamp(gainDb, -24, 24);
    if (m_recordMicrophoneGainPopover)
        m_recordMicrophoneGainPopover->setGainDb(m_recordingMicrophoneGainDb);
}

void ScreenshotToolPalette::setRecordingSystemAudioGainDb(int gainDb) {
    m_recordingSystemAudioGainDb = std::clamp(gainDb, -24, 24);
    if (m_recordSystemAudioGainPopover)
        m_recordSystemAudioGainPopover->setGainDb(m_recordingSystemAudioGainDb);
}

RecordingAudioGainPopover* ScreenshotToolPalette::recordingAudioGainPopover(bool microphone) const {
    return microphone ? m_recordMicrophoneGainPopover : m_recordSystemAudioGainPopover;
}

void ScreenshotToolPalette::closeRecordingAudioGainPopovers() {
    if (m_recordMicrophoneGainPopover)
        m_recordMicrophoneGainPopover->close();
    if (m_recordSystemAudioGainPopover)
        m_recordSystemAudioGainPopover->close();
}

void ScreenshotToolPalette::setCloudUploadBusy(bool busy) {
    m_cloudUploadBusy = busy;
    const auto settings = snow_shot::storage::CloudUploadConfigurationSettings().settings();
    const auto* config = settings.selected();
    if (m_cloudUploadButton) {
        m_cloudUploadButton->setEnabled(!m_scrollingFileOnly && !busy && config &&
                                        snow_shot::cloudUploadConfigurationUsable(*config));
        m_cloudUploadButton->setBusy(busy);
    }
    for (int i = 0; i < m_actionToolGroups.size(); ++i)
        if (m_actionToolGroups[i].itemIds.contains(QStringLiteral("upload-to-cloud")))
            refreshActionToolGroup(i);
}

void ScreenshotToolPalette::setOriginalImageToggleEnabled(bool enabled) {
    m_originalImageToggleEnabled = enabled;
    if (m_showOriginalImageButton)
        m_showOriginalImageButton->setEnabled(enabled);
}
