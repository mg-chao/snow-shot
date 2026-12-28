#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARLAYOUTMODEL_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARLAYOUTMODEL_H

#include "snow_shot/app/editionfeatures.h"

#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"
#include "snow_shot/storage/screenshottoolbarlayout.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include "antd_icons.h"

#include <QAnyStringView>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <optional>

namespace snow_shot::presentation::toolbar_layout {

struct StackPresentation {
    QStringList itemIds;
    QStringList popoverItemIds;

    [[nodiscard]] QString entryItemId() const {
        return popoverItemIds.value(0);
    }
};

template <typename IsAvailable>
[[nodiscard]] StackPresentation stackPresentation(const QStringList& position,
                                                  IsAvailable isAvailable) {
    StackPresentation result;
    for (const QString& itemId : position) {
        if (isAvailable(itemId)) {
            result.itemIds.push_back(itemId);
        }
    }
    // Settings store a vertical stack from top to bottom. The bottom available tool is
    // the initial trigger and the leftmost option in the horizontal popover.
    result.popoverItemIds = result.itemIds;
    std::reverse(result.popoverItemIds.begin(), result.popoverItemIds.end());
    return result;
}

enum class Item {
    Select,
    Shape,
    Arrow,
    Line,
    Brush,
    Highlighter,
    Spotlight,
    Magnifier,
    Text,
    SequenceNumber,
    Filter,
    Eraser,
    Watermark,
    Distance,
    Angle,
    SpeechBubble,
    Bracket,
};

enum class Icon {
    Screenshot,
    ScreenshotDelay,
    ScreenshotHistory,
    FullScreenCanvas,
    ImageStitching,
    ImageSplitting,
    ImageEditing,
    CropRows,
    CropColumns,
    ExpandRows,
    ExpandColumns,
    Select,
    Shape,
    Arrow,
    Line,
    Brush,
    Highlight,
    Spotlight,
    Magnifier,
    Text,
    SequenceNumber,
    Filter,
    Eraser,
    Watermark,
    Undo,
    Redo,
    Separator,
    BarcodeRecognition,
    TableRecognition,
    DocumentRecognition,
    RecordScreen,
    PinToScreen,
    PinWindowToScreen,
    TextRecognition,
    TextTranslation,
    ScrollingScreenshot,
    Print,
    AirDrop,
    OpenInAnotherApp,
    SaveAsFile,
    UploadToCloud,
    QuickSave,
    Cancel,
    Copy,
    Confirm,
    Latex,
    Markdown,
    Html,
    RecordingStart,
    RecordingPause,
    RecordingDuration,
    RecordingMicrophone,
    RecordingSystemAudio,
    RecordingFolder,
    RecordingTrim,
    Distance,
    Angle,
    SpeechBubble,
    Bracket,
};

struct Descriptor {
    Item item = Item::Shape;
    const char* id = nullptr;
    const char* label = nullptr;
    Icon icon = Icon::Shape;
};

struct EditorDescriptor {
    const char* id = nullptr;
    const char* translationContext = nullptr;
    const char* label = nullptr;
    Icon icon = Icon::Shape;
    adqt::icons::IconRef iconOverride = {};
};

[[nodiscard]] inline const QVector<Descriptor>& descriptors() {
    static const QVector<Descriptor> value{
        {Item::Select, "select",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Select elements"), Icon::Select},
        {Item::Shape, "shape", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Shape"),
         Icon::Shape},
        {Item::SpeechBubble, "speech-bubble",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Speech bubble"),
         Icon::SpeechBubble},
        {Item::Arrow, "arrow", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Arrow"),
         Icon::Arrow},
        {Item::Distance, "distance",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Distance annotation"),
         Icon::Distance},
        {Item::Angle, "angle",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Angle annotation"), Icon::Angle},
        {Item::Bracket, "bracket",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Symbol annotation"),
         Icon::Bracket},
        {Item::Line, "line", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Line"),
         Icon::Line},
        {Item::Brush, "free-draw", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Brush"),
         Icon::Brush},
        {Item::Highlighter, "highlighter",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Highlight"), Icon::Highlight},
        {Item::Spotlight, "spotlight",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Spotlight"), Icon::Spotlight},
        {Item::Magnifier, "magnifier",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Magnifier"), Icon::Magnifier},
        {Item::Text, "text", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Text"),
         Icon::Text},
        {Item::SequenceNumber, "serial-number",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Sequence number"),
         Icon::SequenceNumber},
        {Item::Filter, "filter", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Mosaic"),
         Icon::Filter},
        {Item::Eraser, "eraser", QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Eraser"),
         Icon::Eraser},
        {Item::Watermark, "watermark",
         QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Watermark"), Icon::Watermark},
    };
    return value;
}

[[nodiscard]] inline const Descriptor& descriptor(Item item) {
    for (const Descriptor& candidate : descriptors()) {
        if (candidate.item == item) {
            return candidate;
        }
    }
    return descriptors().constFirst();
}

[[nodiscard]] inline const Descriptor* descriptor(const QString& id) {
    for (const Descriptor& candidate : descriptors()) {
        if (id == QLatin1String(candidate.id)) {
            return &candidate;
        }
    }
    return nullptr;
}

[[nodiscard]] inline QStringList defaultOrder() {
    QStringList result;
    result.reserve(descriptors().size());
    for (const Descriptor& candidate : descriptors()) {
        result.push_back(QString::fromLatin1(candidate.id));
    }
    result.append({QStringLiteral("separator"), QStringLiteral("undo"), QStringLiteral("redo")});
    result.insert(1, QStringLiteral("select-separator"));
    return result;
}

struct ImageEditingStripTool {
    ImageEditingMode mode;
    const char* id;
    const char* objectName;
    const char* label;
    Icon icon;
};

inline constexpr ImageEditingStripTool imageEditingStripTools[]{
    {ImageEditingMode::CropRows, "crop-rows", "imageEditingCropRows",
     QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Vertical crop"), Icon::CropRows},
    {ImageEditingMode::CropColumns, "crop-columns", "imageEditingCropColumns",
     QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Horizontal crop"), Icon::CropColumns},
    {ImageEditingMode::ExpandRows, "expand-rows", "imageEditingExpandRows",
     QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Vertical expansion"), Icon::ExpandRows},
    {ImageEditingMode::ExpandColumns, "expand-columns", "imageEditingExpandColumns",
     QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Horizontal expansion"), Icon::ExpandColumns},
};

[[nodiscard]] inline std::optional<std::size_t> imageEditingStripIndex(QAnyStringView id) {
    for (std::size_t i = 0; i < std::size(imageEditingStripTools); ++i) {
        if (id == QLatin1String(imageEditingStripTools[i].id))
            return i;
    }
    return std::nullopt;
}

[[nodiscard]] inline const QVector<EditorDescriptor>& actionDescriptors() {
    static const QVector<EditorDescriptor> value = [] {
        QVector<EditorDescriptor> result{
            {"barcode-recognition", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Barcode recognition"),
             Icon::BarcodeRecognition},
            {"document-recognition", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Document recognition"),
             Icon::DocumentRecognition},
            {"table-recognition", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Table recognition"),
             Icon::TableRecognition},
            {"convert-to-markdown", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Convert to Markdown"),
             Icon::Markdown},
            {"latex-recognition", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget",
                               "LaTeX formula recognition"),
             Icon::Latex},
            {"convert-to-html", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Convert to HTML"),
             Icon::Html},
            {"record-screen", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Record screen"),
             Icon::RecordScreen},
            {"pin-to-screen", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Pin to screen"),
             Icon::PinToScreen},
            {"pin-window-to-screen", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Pin window to screen"),
             Icon::PinWindowToScreen},
            {"text-recognition", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Text recognition"),
             Icon::TextRecognition},
            {"text-translation", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Text translation"),
             Icon::TextTranslation},
            {"scrolling-screenshot", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Scrolling screenshot"),
             Icon::ScrollingScreenshot},
            {"print", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Print"), Icon::Print},
            {"airdrop", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "AirDrop"), Icon::AirDrop},
            {"quick-save", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Quick save"),
             Icon::QuickSave},
            {"upload-to-cloud", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Upload to cloud"),
             Icon::UploadToCloud},
            {"save-as-file", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Save as file"),
             Icon::SaveAsFile},
            {"open-in-another-app", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Open in another app"),
             Icon::OpenInAnotherApp},
            {"image-editing", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Image editing"),
             Icon::ImageEditing},
            {"copy", "PinnedToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("PinnedToolbarEditorSettingsWidget", "Copy to clipboard"),
             Icon::Copy},
            {"confirm", "PinnedToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("PinnedToolbarEditorSettingsWidget", "Confirm edit"), Icon::Confirm},
            {"cancel", "ScreenshotToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("ScreenshotToolbarEditorSettingsWidget", "Cancel screenshot"),
             Icon::Cancel},
        };
        for (const auto& strip : imageEditingStripTools)
            result.push_back({strip.id, "ScreenshotToolPalette", strip.label, strip.icon});
        result.removeIf([](const EditorDescriptor& descriptor) {
            return !app::editionActionToolAvailable(QString::fromLatin1(descriptor.id));
        });
        return result;
    }();
    return value;
}

[[nodiscard]] inline const QVector<EditorDescriptor>& drawingEditorDescriptors() {
    static const QVector<EditorDescriptor> value = [] {
        QVector<EditorDescriptor> result;
        result.reserve(descriptors().size() + 4);
        for (const Descriptor& descriptor : descriptors()) {
            result.push_back({descriptor.id, "DrawingToolbarEditorSettingsWidget", descriptor.label,
                              descriptor.icon});
            if (descriptor.item == Item::Select) {
                result.push_back(
                    {"select-separator", "DrawingToolbarEditorSettingsWidget",
                     QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Separator component"),
                     Icon::Separator});
            }
        }
        result.push_back(
            {"separator", "DrawingToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Separator component"),
             Icon::Separator});
        result.push_back({"undo", "DrawingToolbarEditorSettingsWidget",
                          QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Undo"),
                          Icon::Undo});
        result.push_back({"redo", "DrawingToolbarEditorSettingsWidget",
                          QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Redo"),
                          Icon::Redo});
        return result;
    }();
    return value;
}

[[nodiscard]] inline const QVector<EditorDescriptor>& recordingDescriptors() {
    static const QVector<EditorDescriptor> value{
        {"start-stop", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Start / stop recording"),
         Icon::RecordingStart},
        {"pause-resume", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Pause / resume recording"),
         Icon::RecordingPause},
        {"duration", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Recording duration"),
         Icon::RecordingDuration},
        {"microphone", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Microphone"),
         Icon::RecordingMicrophone},
        {"system-audio", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "System audio"),
         Icon::RecordingSystemAudio},
        {"separator", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Separator component"),
         Icon::Separator},
        {"open-folder", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Open recording folder"),
         Icon::RecordingFolder},
        {"close", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Close recording"),
         Icon::Cancel},
        {"trim", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Trim recording"),
         Icon::RecordingTrim},
        {"save", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Save recording"),
         Icon::SaveAsFile},
        {"copy", "RecordingToolbarEditorSettingsWidget",
         QT_TRANSLATE_NOOP("RecordingToolbarEditorSettingsWidget", "Copy recording"), Icon::Copy},
    };
    return value;
}

[[nodiscard]] inline const EditorDescriptor* recordingDescriptor(const QString& id) {
    for (const EditorDescriptor& candidate : recordingDescriptors()) {
        if (id == QLatin1String(candidate.id)) {
            return &candidate;
        }
    }
    return nullptr;
}

[[nodiscard]] inline QVector<EditorDescriptor>
editorDescriptors(storage::ScreenshotToolbarLayoutKind kind) {
    if (kind == storage::ScreenshotToolbarLayoutKind::RecordingActionTools) {
        return recordingDescriptors();
    }
    if (kind == storage::ScreenshotToolbarLayoutKind::ActionTools ||
        kind == storage::ScreenshotToolbarLayoutKind::PinnedActionTools ||
        kind == storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools) {
        const auto ids = storage::toolbar::itemIds(kind);
        auto result = actionDescriptors();
        result.removeIf([&ids](const EditorDescriptor& descriptor) {
            return !ids.contains(QLatin1String(descriptor.id));
        });
        if (kind == storage::ScreenshotToolbarLayoutKind::PinnedActionTools) {
            result.push_back(
                {"confirm-separator", "DrawingToolbarEditorSettingsWidget",
                 QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Separator component"),
                 Icon::Separator});
        }
        result.push_back(
            {"separator", "DrawingToolbarEditorSettingsWidget",
             QT_TRANSLATE_NOOP("DrawingToolbarEditorSettingsWidget", "Separator component"),
             Icon::Separator});
        return result;
    }
    return drawingEditorDescriptors();
}

[[nodiscard]] inline const EditorDescriptor* actionDescriptor(const QString& id) {
    for (const EditorDescriptor& candidate : actionDescriptors()) {
        if (id == QLatin1String(candidate.id)) {
            return &candidate;
        }
    }
    return nullptr;
}

[[nodiscard]] inline const QVector<QStringList>&
defaultPositions(storage::ScreenshotToolbarLayoutKind kind =
                     storage::ScreenshotToolbarLayoutKind::DrawingTools) {
    return storage::toolbar::defaultLayout(kind).positions;
}

[[nodiscard]] inline QStringList defaultOrder(storage::ScreenshotToolbarLayoutKind kind) {
    if (kind == storage::ScreenshotToolbarLayoutKind::FloatingTools)
        return storage::floatingToolbarItemIds();
    QStringList result;
    const QVector<EditorDescriptor> definitions = editorDescriptors(kind);
    result.reserve(definitions.size());
    for (const EditorDescriptor& descriptor : definitions) {
        result.push_back(QString::fromLatin1(descriptor.id));
    }
    return result;
}

using storage::toolbar::isSeparator;
using storage::toolbar::normalizedLayout;
using storage::toolbar::requiresOwnPosition;

namespace detail {
struct ItemLocation {
    int positionIndex = -1;
    int itemIndex = -1;
    int hiddenIndex = -1;
};

[[nodiscard]] inline ItemLocation itemLocation(const storage::ScreenshotToolbarLayout& layout,
                                               const QString& itemId) {
    ItemLocation result;
    for (int positionIndex = 0; positionIndex < layout.positions.size(); ++positionIndex) {
        const int itemIndex = static_cast<int>(layout.positions.at(positionIndex).indexOf(itemId));
        if (itemIndex >= 0) {
            result.positionIndex = positionIndex;
            result.itemIndex = itemIndex;
            return result;
        }
    }
    result.hiddenIndex = static_cast<int>(layout.hidden.indexOf(itemId));
    return result;
}
} // namespace detail

[[nodiscard]] inline storage::ScreenshotToolbarLayout
moveItemToPosition(const storage::ScreenshotToolbarLayout& input,
                   storage::ScreenshotToolbarLayoutKind kind, const QString& itemId,
                   int targetPositionIndex) {
    storage::ScreenshotToolbarLayout result = normalizedLayout(input, kind);
    const detail::ItemLocation source = detail::itemLocation(result, itemId);
    if (source.positionIndex < 0 && source.hiddenIndex < 0) {
        return result;
    }
    if (source.hiddenIndex >= 0) {
        result.hidden.removeAt(source.hiddenIndex);
    }
    if (source.positionIndex >= 0) {
        result.positions[source.positionIndex].removeAt(source.itemIndex);
        if (result.positions.at(source.positionIndex).isEmpty()) {
            result.positions.removeAt(source.positionIndex);
            if (source.positionIndex < targetPositionIndex) {
                --targetPositionIndex;
            }
        }
    }
    targetPositionIndex =
        std::clamp(targetPositionIndex, 0, static_cast<int>(result.positions.size()));
    result.positions.insert(targetPositionIndex, QStringList{itemId});
    return result;
}

[[nodiscard]] inline storage::ScreenshotToolbarLayout
stackItemInPosition(const storage::ScreenshotToolbarLayout& input,
                    storage::ScreenshotToolbarLayoutKind kind, const QString& itemId,
                    int targetPositionIndex, int targetItemIndex) {
    storage::ScreenshotToolbarLayout result = normalizedLayout(input, kind);
    const QStringList targetPosition = result.positions.value(targetPositionIndex);
    if (requiresOwnPosition(itemId, kind) ||
        std::any_of(targetPosition.cbegin(), targetPosition.cend(),
                    [&kind](const QString& id) { return requiresOwnPosition(id, kind); })) {
        return moveItemToPosition(result, kind, itemId,
                                  targetPositionIndex + (targetItemIndex > 0 ? 1 : 0));
    }
    const detail::ItemLocation source = detail::itemLocation(result, itemId);
    if (source.positionIndex < 0 && source.hiddenIndex < 0) {
        return result;
    }
    if (source.hiddenIndex >= 0) {
        result.hidden.removeAt(source.hiddenIndex);
    }
    if (result.positions.isEmpty()) {
        result.positions.push_back({itemId});
        return result;
    }

    targetPositionIndex =
        std::clamp(targetPositionIndex, 0, static_cast<int>(result.positions.size()) - 1);
    if (source.positionIndex == targetPositionIndex) {
        result.positions[source.positionIndex].removeAt(source.itemIndex);
        if (source.itemIndex < targetItemIndex) {
            --targetItemIndex;
        }
    } else if (source.positionIndex >= 0) {
        result.positions[source.positionIndex].removeAt(source.itemIndex);
        if (result.positions.at(source.positionIndex).isEmpty()) {
            result.positions.removeAt(source.positionIndex);
            if (source.positionIndex < targetPositionIndex) {
                --targetPositionIndex;
            }
        }
    }
    targetItemIndex = std::clamp(targetItemIndex, 0,
                                 static_cast<int>(result.positions.at(targetPositionIndex).size()));
    result.positions[targetPositionIndex].insert(targetItemIndex, itemId);
    return result;
}

[[nodiscard]] inline storage::ScreenshotToolbarLayout
moveItemToHidden(const storage::ScreenshotToolbarLayout& input,
                 storage::ScreenshotToolbarLayoutKind kind, const QString& itemId,
                 int targetHiddenIndex) {
    storage::ScreenshotToolbarLayout result = normalizedLayout(input, kind);
    const detail::ItemLocation source = detail::itemLocation(result, itemId);
    if (source.positionIndex < 0 && source.hiddenIndex < 0) {
        return result;
    }
    if (source.positionIndex >= 0) {
        result.positions[source.positionIndex].removeAt(source.itemIndex);
        if (result.positions.at(source.positionIndex).isEmpty()) {
            result.positions.removeAt(source.positionIndex);
        }
    }
    if (source.hiddenIndex >= 0) {
        result.hidden.removeAt(source.hiddenIndex);
        if (source.hiddenIndex < targetHiddenIndex) {
            --targetHiddenIndex;
        }
    }
    targetHiddenIndex = std::clamp(targetHiddenIndex, 0, static_cast<int>(result.hidden.size()));
    result.hidden.insert(targetHiddenIndex, itemId);
    return result;
}

[[nodiscard]] inline adqt::icons::IconRef icon(Icon semantic) {
    namespace custom = snow_shot::presentation::icons::custom::outlined;
    switch (semantic) {
    case Icon::Screenshot:
        return snow_shot::presentation::icons::custom::twotone::ScreenshotFeature();
    case Icon::ScreenshotDelay:
        return custom::ScreenshotDelay();
    case Icon::ScreenshotHistory:
        return adqt::icons::antd::outlined::History();
    case Icon::FullScreenCanvas:
        return custom::FullScreenCanvas();
    case Icon::ImageStitching:
        return custom::ImageStitching();
    case Icon::ImageSplitting:
        return custom::ImageSplitting();
    case Icon::ImageEditing:
        return custom::ImageEditing();
    case Icon::CropRows:
        return custom::CropVertical();
    case Icon::CropColumns:
        return custom::CropHorizontal();
    case Icon::ExpandRows:
        return custom::ExpandVertical();
    case Icon::ExpandColumns:
        return custom::ExpandHorizontal();
    case Icon::Select:
        return custom::ToolSelect();
    case Icon::Shape:
        return custom::ToolRectangle();
    case Icon::SpeechBubble:
        return custom::ToolSpeechBubble();
    case Icon::Arrow:
        return custom::ToolArrow();
    case Icon::Distance:
        return custom::DistanceAnnotation();
    case Icon::Angle:
        return custom::AngleAnnotation();
    case Icon::Bracket:
        return custom::BracketAnnotation();
    case Icon::Line:
        return custom::ToolLine();
    case Icon::Brush:
        return custom::ToolFreeDraw();
    case Icon::Highlight:
        return custom::ToolHighlight();
    case Icon::Spotlight:
        return custom::ToolSpotlight();
    case Icon::Magnifier:
        return custom::ToolMagnifier();
    case Icon::Text:
        return custom::ToolText();
    case Icon::SequenceNumber:
        return custom::ToolSerialNumber();
    case Icon::Filter:
        return custom::ToolFilter();
    case Icon::Eraser:
        return custom::ToolEraser();
    case Icon::Watermark:
        return custom::ToolWatermark();
    case Icon::Undo:
        return adqt::icons::antd::outlined::Undo();
    case Icon::Redo:
        return adqt::icons::antd::outlined::Redo();
    case Icon::Separator:
        return {};
    case Icon::BarcodeRecognition:
        return adqt::icons::antd::outlined::Qrcode();
    case Icon::DocumentRecognition:
        return custom::DocumentRecognition();
    case Icon::TableRecognition:
        return custom::TableRecognition();
    case Icon::Latex:
        return adqt::icons::antd::outlined::Function();
    case Icon::Markdown:
        return custom::Markdown();
    case Icon::Html:
        return custom::Html();
    case Icon::RecordScreen:
        return custom::RecordScreen();
    case Icon::PinToScreen:
        return custom::PinToScreen();
    case Icon::PinWindowToScreen:
        return custom::PinWindowToScreen();
    case Icon::TextRecognition:
        return custom::TextRecognition();
    case Icon::TextTranslation:
        return adqt::icons::antd::outlined::Translation();
    case Icon::ScrollingScreenshot:
        return custom::ScrollingScreenshot();
    case Icon::QuickSave:
        return custom::QuickSave();
    case Icon::Copy:
        return adqt::icons::antd::outlined::Copy();
    case Icon::Confirm:
        return adqt::icons::antd::outlined::Check();
    case Icon::Cancel:
        return adqt::icons::antd::outlined::Close();
    case Icon::OpenInAnotherApp:
        return custom::OpenInAnotherApp();
    case Icon::AirDrop:
        return custom::AirDrop();
    case Icon::Print:
        return adqt::icons::antd::outlined::Printer();
    case Icon::UploadToCloud:
        return adqt::icons::antd::outlined::CloudUpload();
    case Icon::SaveAsFile:
        return custom::Save();
    case Icon::RecordingStart:
        return custom::RecordingStart();
    case Icon::RecordingPause:
        return adqt::icons::antd::outlined::Pause();
    case Icon::RecordingDuration:
        return adqt::icons::antd::outlined::ClockCircle();
    case Icon::RecordingMicrophone:
        return custom::RecordingMicrophone();
    case Icon::RecordingSystemAudio:
        return adqt::icons::antd::outlined::Sound();
    case Icon::RecordingFolder:
        return custom::RecordingFolder();
    case Icon::RecordingTrim:
        return custom::RecordingTrim();
    }
    return {};
}

} // namespace snow_shot::presentation::toolbar_layout

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTTOOLBARLAYOUTMODEL_H
