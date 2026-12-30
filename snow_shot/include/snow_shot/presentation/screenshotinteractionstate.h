#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTINTERACTIONSTATE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTINTERACTIONSTATE_H

#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/presentation/screenshotrecognitionmode.h"
#include "snow_shot/presentation/screenshotselectiongeometry.h"
#include "snow_shot/presentation/screenshotselectioneffectgeometry.h"

#include <QtGlobal>

#include <functional>
#include <optional>

class ScreenshotSelectionModel;

struct ScreenshotSelectionViewport {
    QRect pixels;
    QRectF canvas;
};

enum class ScreenshotActiveTool {
    Move,
    Select,
    Shape,
    Arrow,
    Line,
    Brush,
    RectangleHighlight,
    BrushHighlight,
    Eraser,
    RectangleFilter,
    Watermark,
    Text,
    SequenceNumber,
    Ocr,
    Table,
    Qr,
    BrushFilter,
    Spotlight,
    Markdown,
    Html,
    AutoFilter,
    Latex,
    RectangleEraser,
    BrushEraser,
    TextTranslation,
    Distance,
    Angle,
    Magnifier,
    SpeechBubble,
    Bracket,
    Document,
    SmartEraser,
};

[[nodiscard]] constexpr std::optional<ScreenshotRecognitionMode>
recognitionModeForTool(ScreenshotActiveTool tool) {
    switch (tool) {
    case ScreenshotActiveTool::Ocr:
    case ScreenshotActiveTool::TextTranslation:
        return ScreenshotRecognitionMode::Text;
    case ScreenshotActiveTool::Table:
        return ScreenshotRecognitionMode::Table;
    case ScreenshotActiveTool::Qr:
        return ScreenshotRecognitionMode::Qr;
    case ScreenshotActiveTool::Markdown:
        return ScreenshotRecognitionMode::Markdown;
    case ScreenshotActiveTool::Html:
        return ScreenshotRecognitionMode::Html;
    case ScreenshotActiveTool::Latex:
        return ScreenshotRecognitionMode::Latex;
    case ScreenshotActiveTool::Document:
        return ScreenshotRecognitionMode::Document;
    default:
        return std::nullopt;
    }
}

[[nodiscard]] constexpr bool isScreenshotRecognitionTool(ScreenshotActiveTool tool) {
    return recognitionModeForTool(tool).has_value();
}

enum class ScreenshotCaptureMode {
    Inactive,
    IntelligentSelecting,
    ManualSelecting,
    Editing,
    MovingSelection,
    ScrollingCapture,
};

class ScreenshotInteractionState final {
  public:
    struct EffectGesture {
        ScreenshotSelectionEffectHandle handle = ScreenshotSelectionEffectHandle::None;
        QPointF pressPosition;
        int originalValue = 0;
        qreal maximumRadius = 0;
        qreal radiusPerCanvasUnit = 0;
        qreal shadowDragDirection = 1.0;
        std::function<void()> rollback;
    };

    bool beginEffectDrag(EffectGesture gesture);
    void finishEffectDrag();
    bool cancelEffectDrag();
    const std::optional<EffectGesture>& effectGesture() const {
        return m_effectGesture;
    }
    bool selectionBackgroundPreviewVisible() const {
        return m_selectionBackgroundPreviewVisible;
    }
    void setSelectionBackgroundPreviewVisible(bool visible) {
        m_selectionBackgroundPreviewVisible = visible;
    }
    std::optional<int> selectionBackgroundPreviewOpacity() const {
        return m_selectionBackgroundPreviewOpacity;
    }
    bool setSelectionBackgroundPreviewOpacity(std::optional<int> percent) {
        if (m_selectionBackgroundPreviewOpacity == percent)
            return false;
        m_selectionBackgroundPreviewOpacity = percent;
        return true;
    }
    std::optional<int> selectionBackgroundPreviewBlur() const {
        return m_selectionBackgroundPreviewBlur;
    }
    bool setSelectionBackgroundPreviewBlur(std::optional<int> percent) {
        if (m_selectionBackgroundPreviewBlur == percent)
            return false;
        m_selectionBackgroundPreviewBlur = percent;
        return true;
    }
    ScreenshotSelectionEffectHandle hoveredEffectHandle() const {
        return m_hoveredEffectHandle;
    }
    void setHoveredEffectHandle(ScreenshotSelectionEffectHandle handle) {
        m_hoveredEffectHandle = handle;
    }
    bool effectEditorsSuppressed() const {
        return m_effectEditorsSuppressed;
    }
    void setEffectEditorsSuppressed(bool suppressed) {
        m_effectEditorsSuppressed = suppressed;
        if (suppressed)
            resetEffectEditors();
    }

    void reset();
    void beginCapture();
    void enterOverlayVisible(bool selectorReady);
    void setMoveTool(bool hasSelection, bool selectorReady);
    void setCanvasTool(ScreenshotActiveTool tool);
    void setOcrTool();
    void setTableTool();
    void setQrTool();
    void confirmSelection();
    void enterScrollingCapture();
    void returnToSelectionMode(bool selectorReady);
    [[nodiscard]] bool enterSelectionDrag(ScreenshotSelectionDragMode dragMode);
    void finishDrag();
    void cancelDrag();

    [[nodiscard]] quint64 selectionModeRevision() const {
        return m_selectionModeRevision;
    }

    [[nodiscard]] ScreenshotActiveTool activeTool() const;
    [[nodiscard]] ScreenshotCaptureMode mode() const;
    [[nodiscard]] ScreenshotSelectionDragMode dragMode() const;
    [[nodiscard]] bool dragging() const;
    [[nodiscard]] bool inactive() const;
    [[nodiscard]] bool moveToolActive() const;
    [[nodiscard]] bool intelligentSelecting() const;
    [[nodiscard]] bool manualSelecting() const;
    [[nodiscard]] bool marqueeSelecting() const;
    [[nodiscard]] bool modifyingSelection() const;
    [[nodiscard]] bool movingSelection() const;
    [[nodiscard]] bool editing() const;
    [[nodiscard]] bool scrollingCapture() const;
    // These tools use the selection's pixel bounds without replacing its editable geometry.
    [[nodiscard]] bool usesRectangularViewport() const;
    [[nodiscard]] ScreenshotSelectionViewport
    selectionViewport(const ScreenshotSelectionModel& selection,
                      std::optional<QRect> scrollingViewport = std::nullopt) const;
    [[nodiscard]] bool selecting() const;
    [[nodiscard]] snow_shot::shortcuts::LocalShortcutContext
    shortcutContext(bool multiRegionEditing, bool toolOptions) const;
    [[nodiscard]] bool preselectionActive(const ScreenshotSelectionModel& selection) const;
    [[nodiscard]] bool cursorMovementEnabled() const;
    [[nodiscard]] bool guidesAvailable() const;
    [[nodiscard]] bool canEditSelectionProperties() const;
    // A border drag may first switch from a recognition tool to Move.
    [[nodiscard]] bool canResizeSelectionFromBorder() const;
    [[nodiscard]] bool canResizeSelection() const;
    [[nodiscard]] bool selectionHandlesVisible() const;

  private:
    void resetEffectEditors();
    std::optional<EffectGesture> m_effectGesture;
    bool m_selectionBackgroundPreviewVisible = false;
    std::optional<int> m_selectionBackgroundPreviewOpacity;
    std::optional<int> m_selectionBackgroundPreviewBlur;
    ScreenshotSelectionEffectHandle m_hoveredEffectHandle = ScreenshotSelectionEffectHandle::None;
    bool m_effectEditorsSuppressed = false;
    ScreenshotActiveTool m_activeTool = ScreenshotActiveTool::Move;
    ScreenshotCaptureMode m_mode = ScreenshotCaptureMode::Inactive;
    ScreenshotSelectionDragMode m_dragMode = ScreenshotSelectionDragMode::None;
    bool m_dragging = false;
    bool m_marqueeGesture = false;
    quint64 m_selectionModeRevision = 0;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTINTERACTIONSTATE_H
