#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSHORTCUTHINTS_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSHORTCUTHINTS_H

#include "snow_draw_qt/snow_canvas_types.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QMap>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <optional>
#include <utility>

enum class ScreenshotShortcutHintMode {
    Hidden,
    SmartSelection,
    Selection,
    Tool,
    Scrolling,
};

enum class ScreenshotShortcutHintInput {
    Keyboard,
    Mouse,
};

struct ScreenshotShortcutHintRow {
    QString label;
    QString shortcut;
    ScreenshotShortcutHintInput input = ScreenshotShortcutHintInput::Keyboard;
    QStringList shortcutChips;
};

[[nodiscard]] inline bool operator==(const ScreenshotShortcutHintRow& left,
                                     const ScreenshotShortcutHintRow& right) {
    return left.label == right.label && left.shortcut == right.shortcut &&
           left.input == right.input && left.shortcutChips == right.shortcutChips;
}

[[nodiscard]] inline bool operator!=(const ScreenshotShortcutHintRow& left,
                                     const ScreenshotShortcutHintRow& right) {
    return !(left == right);
}

// The hint list is a property of the active canvas workflow, rather than of the
// overlay widget itself. Keeping this context value-type makes the visibility
// matrix easy to exercise without constructing the screenshot UI.
struct ScreenshotShortcutHintContext {
    ScreenshotActiveTool activeTool = ScreenshotActiveTool::Move;
    ScreenshotCaptureMode captureMode = ScreenshotCaptureMode::Inactive;
    QSet<SnowCanvasTool> quickSelectionDisabledTools;
    std::optional<snow_shot::shortcuts::ShortcutBindingMap> configuredShortcuts = std::nullopt;
    bool smartSelectionEnabled = true;
    bool multiRegionEditing = false;
    bool regionOperationActive = false;
    bool regionConstructionActive = false;

    [[nodiscard]] bool operator==(const ScreenshotShortcutHintContext&) const = default;
};

[[nodiscard]] inline bool screenshotShortcutHintAreaIsObscured(const QRectF& hintArea,
                                                               const QRectF& selectionArea,
                                                               const QPointF& cursorPosition) {
    if (!hintArea.isValid() || hintArea.isEmpty()) {
        return false;
    }
    const bool selectionOverlaps =
        selectionArea.isValid() && !selectionArea.isEmpty() && hintArea.intersects(selectionArea);
    return selectionOverlaps || hintArea.contains(cursorPosition);
}

[[nodiscard]] inline ScreenshotShortcutHintMode
screenshotShortcutHintSelectionModeForContext(const ScreenshotShortcutHintContext& context) {
    if (context.captureMode == ScreenshotCaptureMode::IntelligentSelecting) {
        return ScreenshotShortcutHintMode::SmartSelection;
    }
    if (context.captureMode == ScreenshotCaptureMode::ManualSelecting ||
        (context.captureMode == ScreenshotCaptureMode::MovingSelection &&
         context.activeTool == ScreenshotActiveTool::Move)) {
        return ScreenshotShortcutHintMode::Selection;
    }
    return ScreenshotShortcutHintMode::Hidden;
}

[[nodiscard]] inline snow_shot::shortcuts::ShortcutBindingList
screenshotShortcutSchemaDefaultKeys(const QString& actionId) {
    const QJsonValue defaultValue = snow_shot::storage::ConfigurationSchema::defaultValue(
        QStringLiteral("screenshot_shortcuts/") + actionId);
    return snow_shot::shortcuts::shortcutBindingsFromJson(defaultValue, true, 2);
}

[[nodiscard]] inline snow_shot::shortcuts::ShortcutBindingList screenshotConfiguredShortcutHintKeys(
    const std::optional<snow_shot::shortcuts::ShortcutBindingMap>& configuredShortcuts,
    const QString& actionId) {
    if (configuredShortcuts.has_value()) {
        const auto configured = configuredShortcuts->find(actionId);
        if (configured != configuredShortcuts->cend()) {
            return *configured;
        }
    }
    return screenshotShortcutSchemaDefaultKeys(actionId);
}

[[nodiscard]] inline ScreenshotShortcutHintRow screenshotConfiguredShortcutHintRow(
    const std::optional<snow_shot::shortcuts::ShortcutBindingMap>& configuredShortcuts,
    const QString& actionId, const QString& label) {
    return {
        label,
        snow_shot::presentation::formatShortcutListDisplayText(
            screenshotConfiguredShortcutHintKeys(configuredShortcuts, actionId)),
        ScreenshotShortcutHintInput::Keyboard,
        {},
    };
}

inline void appendScreenshotConfiguredShortcutHintRow(
    QVector<ScreenshotShortcutHintRow>& rows,
    const std::optional<snow_shot::shortcuts::ShortcutBindingMap>& configuredShortcuts,
    const QString& actionId, const QString& label) {
    ScreenshotShortcutHintRow row =
        screenshotConfiguredShortcutHintRow(configuredShortcuts, actionId, label);
    if (!row.shortcut.isEmpty()) {
        rows.push_back(std::move(row));
    }
}

inline void appendScreenshotCursorMovementShortcutHintRows(
    QVector<ScreenshotShortcutHintRow>& rows,
    const std::optional<snow_shot::shortcuts::ShortcutBindingMap>& configuredShortcuts) {
    appendScreenshotConfiguredShortcutHintRow(
        rows, configuredShortcuts, QStringLiteral("move_cursor_up"),
        QCoreApplication::translate("SettingsCatalog", "Move cursor up"));
    appendScreenshotConfiguredShortcutHintRow(
        rows, configuredShortcuts, QStringLiteral("move_cursor_down"),
        QCoreApplication::translate("SettingsCatalog", "Move cursor down"));
    appendScreenshotConfiguredShortcutHintRow(
        rows, configuredShortcuts, QStringLiteral("move_cursor_left"),
        QCoreApplication::translate("SettingsCatalog", "Move cursor left"));
    appendScreenshotConfiguredShortcutHintRow(
        rows, configuredShortcuts, QStringLiteral("move_cursor_right"),
        QCoreApplication::translate("SettingsCatalog", "Move cursor right"));
}

[[nodiscard]] inline QVector<ScreenshotShortcutHintRow>
screenshotShortcutHintRowsForMode(ScreenshotShortcutHintMode mode,
                                  const ScreenshotShortcutHintContext& context) {
    const auto& configuredShortcuts = context.configuredShortcuts;
    const bool regionInputActive =
        context.regionOperationActive || context.regionConstructionActive;
    if (mode == ScreenshotShortcutHintMode::Hidden || mode == ScreenshotShortcutHintMode::Tool) {
        return {};
    }
    const auto& display = snow_shot::shortcuts::ShortcutDisplayService::instance();
    if (mode == ScreenshotShortcutHintMode::Scrolling) {
        const QString wheel =
            QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Mouse wheel");
        return {
            {QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Vertical scroll"),
             wheel,
             ScreenshotShortcutHintInput::Mouse,
             {}},
            {QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Horizontal scroll"),
             QCoreApplication::translate("ScreenshotShortcutHintsWidget", "%1 + %2")
                 .arg(display.modifierText(Qt::ShiftModifier), wheel),
             ScreenshotShortcutHintInput::Mouse,
             {}},
        };
    }

    QVector<ScreenshotShortcutHintRow> rows;
    appendScreenshotCursorMovementShortcutHintRows(rows, configuredShortcuts);
    if (mode == ScreenshotShortcutHintMode::SmartSelection) {
        rows.push_back(
            {QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Switch element level"),
             QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Mouse wheel"),
             ScreenshotShortcutHintInput::Mouse,
             {}});
        if (context.smartSelectionEnabled && !regionInputActive) {
            appendScreenshotConfiguredShortcutHintRow(
                rows, configuredShortcuts,
                QStringLiteral("switch_selection_between_window_and_window_sub_element"),
                QCoreApplication::translate("SettingsCatalog", "Select window/window sub-element"));
        }
    } else if (!regionInputActive) {
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("move_entire_selection"),
            QCoreApplication::translate("SettingsCatalog", "Move entire selection"));
        if (!context.multiRegionEditing) {
            appendScreenshotConfiguredShortcutHintRow(
                rows, configuredShortcuts,
                QStringLiteral("keep_selection_width_and_height_consistent"),
                QCoreApplication::translate("SettingsCatalog",
                                            "Keep selection width and height consistent"));
        }
    }
    if (!context.multiRegionEditing && !regionInputActive) {
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("selection_aspect_ratio_snap"),
            QCoreApplication::translate("SettingsCatalog", "Selection aspect ratio snap"));
    }
    // Region operations block these configured commands in the shortcut controller.
    if (!regionInputActive) {
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("copy_color"),
            QCoreApplication::translate("SettingsCatalog", "Copy color"));
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("toggle_coordinate_mode"),
            QCoreApplication::translate("SettingsCatalog", "Toggle global/relative coordinates"));
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("toggle_cursor_visibility"),
            QCoreApplication::translate("SettingsCatalog", "Toggle cursor visibility"));
    }
    rows.push_back(
        {QCoreApplication::translate("ScreenshotShortcutHintsWidget", "Switch color format"),
         display.modifierText(Qt::ShiftModifier),
         ScreenshotShortcutHintInput::Keyboard,
         {}});

    if (!regionInputActive) {
        const snow_shot::shortcuts::ShortcutBindingList previousHistoryShortcuts =
            screenshotConfiguredShortcutHintKeys(configuredShortcuts,
                                                 QStringLiteral("previous_screenshot_history"));
        const snow_shot::shortcuts::ShortcutBindingList nextHistoryShortcuts =
            screenshotConfiguredShortcutHintKeys(configuredShortcuts,
                                                 QStringLiteral("next_screenshot_history"));
        snow_shot::shortcuts::ShortcutBindingList historyShortcuts = previousHistoryShortcuts;
        historyShortcuts.append(nextHistoryShortcuts);
        if (!historyShortcuts.isEmpty()) {
            QStringList historyShortcutChips;
            if (!previousHistoryShortcuts.isEmpty()) {
                historyShortcutChips.push_back(
                    snow_shot::presentation::formatShortcutListDisplayText(
                        previousHistoryShortcuts));
            }
            if (!nextHistoryShortcuts.isEmpty()) {
                historyShortcutChips.push_back(
                    snow_shot::presentation::formatShortcutListDisplayText(nextHistoryShortcuts));
            }
            rows.push_back(
                {QCoreApplication::translate("ScreenshotShortcutHintsWidget",
                                             "Switch screenshot history"),
                 snow_shot::presentation::formatShortcutListDisplayText(historyShortcuts),
                 ScreenshotShortcutHintInput::Keyboard, std::move(historyShortcutChips)});
        }
    }
    if (context.multiRegionEditing && !context.regionConstructionActive &&
        context.activeTool == ScreenshotActiveTool::Move) {
        appendScreenshotConfiguredShortcutHintRow(
            rows, configuredShortcuts, QStringLiteral("duplicate_latest_region"),
            QCoreApplication::translate("ScreenshotShortcutHintsWidget",
                                        "Duplicate latest region"));
    }
    return rows;
}

[[nodiscard]] inline QVector<ScreenshotShortcutHintRow> screenshotShortcutHintRows(
    ScreenshotShortcutHintMode mode,
    const std::optional<snow_shot::shortcuts::ShortcutBindingMap>& configuredShortcuts =
        std::nullopt,
    bool smartSelectionEnabled = true) {
    ScreenshotShortcutHintContext context;
    context.configuredShortcuts = configuredShortcuts;
    context.smartSelectionEnabled = smartSelectionEnabled;
    return screenshotShortcutHintRowsForMode(mode, context);
}

[[nodiscard]] inline bool
screenshotShortcutHintToolIsQuickSelectionDisabled(const ScreenshotShortcutHintContext& context,
                                                   SnowCanvasTool tool) {
    return context.quickSelectionDisabledTools.contains(tool);
}

[[nodiscard]] inline QStringList
screenshotShortcutHintLines(const QVector<ScreenshotShortcutHintRow>& rows) {
    QStringList lines;
    lines.reserve(rows.size());
    for (const ScreenshotShortcutHintRow& row : rows) {
        lines.push_back(QStringLiteral("%1: %2").arg(row.label, row.shortcut));
    }
    return lines;
}

[[nodiscard]] inline QStringList screenshotShortcutHintLines(ScreenshotShortcutHintMode mode) {
    return screenshotShortcutHintLines(screenshotShortcutHintRows(mode));
}

[[nodiscard]] inline QVector<ScreenshotShortcutHintRow>
screenshotShortcutHintRows(const ScreenshotShortcutHintContext& context) {
    if (context.captureMode == ScreenshotCaptureMode::ScrollingCapture) {
        return screenshotShortcutHintRowsForMode(ScreenshotShortcutHintMode::Scrolling, context);
    }

    // Selection-stage hints are independent of the currently selected canvas
    // tool. Keep these stages mapped to the dedicated selection modes so intelligent and
    // manual selection retain their context-specific shortcuts.
    const ScreenshotShortcutHintMode selectionMode =
        screenshotShortcutHintSelectionModeForContext(context);
    if (selectionMode != ScreenshotShortcutHintMode::Hidden) {
        return screenshotShortcutHintRowsForMode(selectionMode, context);
    }

    // Hints are intentionally limited to the canvas editing tools after the
    // selection stages above. Recognition workflows have their own transient
    // UI and should not leave stale drawing instructions over the capture.
    if (context.captureMode != ScreenshotCaptureMode::Editing) {
        return {};
    }

    const auto disabled = [&context](SnowCanvasTool tool) {
        return screenshotShortcutHintToolIsQuickSelectionDisabled(context, tool);
    };
    struct ModifierHint {
        const char* label;
        Qt::KeyboardModifier modifier;
    };
    constexpr ModifierHint maintainAspectRatio{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Maintain aspect ratio"),
        Qt::ShiftModifier};
    constexpr ModifierHint fixedAngleRotation{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Fixed-angle rotation"),
        Qt::ShiftModifier};
    constexpr ModifierHint bindArrow{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Bind arrow"), Qt::ShiftModifier};
    constexpr ModifierHint scaleFromCenter{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Scale from center"), Qt::AltModifier};
    constexpr ModifierHint drawFromCenter{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Draw from center"), Qt::AltModifier};
    constexpr ModifierHint autoAlign{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Auto-align"), Qt::ControlModifier};
    constexpr ModifierHint drawStraightLine{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Draw straight line"),
        Qt::ShiftModifier};
    constexpr ModifierHint endpointSnapping{
        QT_TRANSLATE_NOOP("ScreenshotShortcutHintsWidget", "Endpoint snapping"),
        Qt::ControlModifier};

    QVector<ScreenshotShortcutHintRow> rows;
    const auto append = [&rows](ModifierHint hint, bool enabled = true) {
        if (enabled) {
            rows.push_back(
                {QCoreApplication::translate("ScreenshotShortcutHintsWidget", hint.label),
                 snow_shot::shortcuts::ShortcutDisplayService::instance().modifierText(
                     hint.modifier),
                 ScreenshotShortcutHintInput::Keyboard,
                 {}});
        }
    };
    const auto appendDelete = [&rows](bool enabled = true) {
        if (enabled) {
            rows.push_back(
                {QCoreApplication::translate("ScreenshotShortcutHintsWidget",
                                             "Delete selected elements"),
                 snow_shot::presentation::formatShortcutDisplayText(
                     snow_shot::shortcuts::bindingFromPortableText(QStringLiteral("Delete"))),
                 ScreenshotShortcutHintInput::Keyboard,
                 {}});
        }
    };

    if (context.activeTool != ScreenshotActiveTool::Eraser &&
        context.activeTool != ScreenshotActiveTool::RectangleEraser &&
        context.activeTool != ScreenshotActiveTool::BrushEraser &&
        context.activeTool != ScreenshotActiveTool::Ocr &&
        context.activeTool != ScreenshotActiveTool::TextTranslation &&
        context.activeTool != ScreenshotActiveTool::Document &&
        context.activeTool != ScreenshotActiveTool::Table &&
        context.activeTool != ScreenshotActiveTool::Qr &&
        context.activeTool != ScreenshotActiveTool::Markdown &&
        context.activeTool != ScreenshotActiveTool::Html &&
        context.activeTool != ScreenshotActiveTool::Move &&
        context.activeTool != ScreenshotActiveTool::Spotlight &&
        context.activeTool != ScreenshotActiveTool::Watermark &&
        context.activeTool != ScreenshotActiveTool::AutoFilter) {
        appendScreenshotCursorMovementShortcutHintRows(rows, context.configuredShortcuts);
    }
    switch (context.activeTool) {
    case ScreenshotActiveTool::Select:
        append(maintainAspectRatio);
        append(fixedAngleRotation);
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete();
        break;
    case ScreenshotActiveTool::Magnifier:
        append(maintainAspectRatio);
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Magnifier));
        break;
    case ScreenshotActiveTool::SpeechBubble:
        append(maintainAspectRatio);
        append(fixedAngleRotation, !disabled(SnowCanvasTool::SpeechBubble));
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::SpeechBubble));
        break;
    case ScreenshotActiveTool::Shape:
        append(maintainAspectRatio);
        append(fixedAngleRotation, !disabled(SnowCanvasTool::Shape));
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Shape));
        break;
    case ScreenshotActiveTool::Arrow:
        append(maintainAspectRatio, !disabled(SnowCanvasTool::Arrow));
        append(fixedAngleRotation);
        append(scaleFromCenter, !disabled(SnowCanvasTool::Arrow));
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Arrow));
        break;
    case ScreenshotActiveTool::Distance:
        append(maintainAspectRatio, !disabled(SnowCanvasTool::Distance));
        append(fixedAngleRotation);
        append(scaleFromCenter, !disabled(SnowCanvasTool::Distance));
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Distance));
        break;
    case ScreenshotActiveTool::Angle:
        append(maintainAspectRatio, !disabled(SnowCanvasTool::Angle));
        append(fixedAngleRotation);
        append(scaleFromCenter, !disabled(SnowCanvasTool::Angle));
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Angle));
        break;
    case ScreenshotActiveTool::Bracket:
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Bracket));
        break;
    case ScreenshotActiveTool::Line:
        append(maintainAspectRatio, !disabled(SnowCanvasTool::Line));
        append(fixedAngleRotation);
        append(scaleFromCenter, !disabled(SnowCanvasTool::Line));
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::Line));
        break;
    case ScreenshotActiveTool::Brush:
        append(drawStraightLine);
        append(endpointSnapping);
        append(maintainAspectRatio, !disabled(SnowCanvasTool::FreeDraw));
        append(fixedAngleRotation, !disabled(SnowCanvasTool::FreeDraw));
        append(scaleFromCenter, !disabled(SnowCanvasTool::FreeDraw));
        append(autoAlign, !disabled(SnowCanvasTool::FreeDraw));
        appendDelete(!disabled(SnowCanvasTool::FreeDraw));
        break;
    case ScreenshotActiveTool::RectangleHighlight:
        append(maintainAspectRatio);
        append(fixedAngleRotation, !disabled(SnowCanvasTool::RectangleHighlight));
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::RectangleHighlight));
        break;
    case ScreenshotActiveTool::BrushHighlight:
        appendDelete(!disabled(SnowCanvasTool::PenHighlight));
        break;
    case ScreenshotActiveTool::Text:
        append(fixedAngleRotation, !disabled(SnowCanvasTool::Text));
        append(scaleFromCenter, !disabled(SnowCanvasTool::Text));
        append(autoAlign, !disabled(SnowCanvasTool::Text));
        appendDelete(!disabled(SnowCanvasTool::Text));
        break;
    case ScreenshotActiveTool::SequenceNumber:
        append(bindArrow);
        append(fixedAngleRotation, !disabled(SnowCanvasTool::SerialNumber));
        append(scaleFromCenter, !disabled(SnowCanvasTool::SerialNumber));
        append(autoAlign, !disabled(SnowCanvasTool::SerialNumber));
        appendDelete(!disabled(SnowCanvasTool::SerialNumber));
        break;
    case ScreenshotActiveTool::BrushFilter:
        append(drawStraightLine);
        append(maintainAspectRatio, !disabled(SnowCanvasTool::PenFilter));
        append(fixedAngleRotation, !disabled(SnowCanvasTool::PenFilter));
        append(scaleFromCenter, !disabled(SnowCanvasTool::PenFilter));
        append(autoAlign, !disabled(SnowCanvasTool::PenFilter));
        appendDelete(!disabled(SnowCanvasTool::PenFilter));
        break;
    case ScreenshotActiveTool::RectangleFilter:
        append(maintainAspectRatio);
        append(fixedAngleRotation, !disabled(SnowCanvasTool::RectangleFilter));
        append(scaleFromCenter);
        append(autoAlign);
        appendDelete(!disabled(SnowCanvasTool::RectangleFilter));
        break;
    case ScreenshotActiveTool::Move:
        appendScreenshotConfiguredShortcutHintRow(
            rows, context.configuredShortcuts, QStringLiteral("toggle_cursor_visibility"),
            QCoreApplication::translate("SettingsCatalog", "Toggle cursor visibility"));
        break;
    case ScreenshotActiveTool::RectangleEraser:
        append(maintainAspectRatio);
        append(drawFromCenter);
        break;
    case ScreenshotActiveTool::BrushEraser:
        append(drawStraightLine);
        break;
    case ScreenshotActiveTool::Eraser:
    case ScreenshotActiveTool::Ocr:
    case ScreenshotActiveTool::TextTranslation:
    case ScreenshotActiveTool::Document:
    case ScreenshotActiveTool::Table:
    case ScreenshotActiveTool::Qr:
    case ScreenshotActiveTool::Latex:
    case ScreenshotActiveTool::Markdown:
    case ScreenshotActiveTool::Html:
    case ScreenshotActiveTool::Spotlight:
    case ScreenshotActiveTool::Watermark:
    case ScreenshotActiveTool::AutoFilter:
        break;
    }
    return rows;
}

[[nodiscard]] inline QStringList
screenshotShortcutHintLines(const ScreenshotShortcutHintContext& context) {
    return screenshotShortcutHintLines(screenshotShortcutHintRows(context));
}

[[nodiscard]] inline ScreenshotShortcutHintMode
screenshotShortcutHintModeForContext(const ScreenshotShortcutHintContext& context) {
    if (context.captureMode == ScreenshotCaptureMode::ScrollingCapture) {
        return ScreenshotShortcutHintMode::Scrolling;
    }

    const ScreenshotShortcutHintMode selectionMode =
        screenshotShortcutHintSelectionModeForContext(context);
    if (selectionMode != ScreenshotShortcutHintMode::Hidden) {
        return selectionMode;
    }

    return screenshotShortcutHintRows(context).isEmpty() ? ScreenshotShortcutHintMode::Hidden
                                                         : ScreenshotShortcutHintMode::Tool;
}

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSHORTCUTHINTS_H
