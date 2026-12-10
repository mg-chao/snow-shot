#include "snow_canvas_text_editor_connector.h"
#include "snow_canvas_text_editor_input.h"
#include "snow_canvas_text_editor_session.h"
#include "snow_canvas_text_editor_view.h"
#include "snow_canvas_cursor_controller.h"
#include "snow_canvas_text.h"
#include "snow_canvas_text_draft.h"
#include "snow_canvas_text_edit_target.h"
#include "snow_canvas_text_edit_geometry.h"
#include "snow_canvas_text_layout.h"
#include "snow_canvas_text_render.h"
#include "snow_canvas_text_paint_cache.h"
#include "snow_canvas_fill_render.h"
#include "snow_canvas_text_measurement.h"
#include "snow_canvas_element_id.h"
#include "snow_canvas_type_conversions.h"
#include "snow_canvas_changed_viewports.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_renderer.h"
#include "snow_canvas_runtime_access.h"
#include "snow_canvas_viewport.h"
#include "snow_canvas_ffi_handles.h"
#include "snow_canvas_widget_selection_hit_testing.h"
#include "snow_canvas_widget_pointer_flow.h"
#include "snow_canvas_widget_repaint.h"
#include "snow_canvas_state.h"
#include "snow_canvas_widget_text_interaction.h"
#include "demo_serial_number_controls.h"
#include "snow_draw_engine_qt/snow_canvas_runtime.h"
#include "snow_draw_engine_qt/snow_canvas_widget.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QInputMethodEvent>
#include <QInputMethodQueryEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextCharFormat>
#include <QTextLayout>
#include <QThread>
#include <QWidget>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

template <typename T> const T& requireValue(const std::optional<T>& value, const char* message) {
    if (!value.has_value()) {
        std::cerr << message << '\n';
        std::exit(1);
    }
    return *value;
}

void requireNear(double actual, double expected, const char* message) {
    if (std::abs(actual - expected) > 0.0001) {
        std::cerr << message << ": expected " << expected << ", got " << actual << '\n';
        std::exit(1);
    }
}

void replacementNormalizesLineBreaksAndSupportsUndoRedo() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));
    draft.setCursorPosition(1);
    draft.replaceSelection(QStringLiteral("x\r\ny"));

    require(draft.text() == QStringLiteral("ax\nybc"), "replacement should normalize CRLF");
    require(draft.cursorPosition() == 4, "cursor should move after normalized replacement");
    require(draft.undoEdit(), "undo should be available after replacement");
    require(draft.text() == QStringLiteral("abc"), "undo should restore original text");
    require(draft.cursorPosition() == 1, "undo should restore cursor");
    require(draft.redoEdit(), "redo should be available after undo");
    require(draft.text() == QStringLiteral("ax\nybc"), "redo should restore replacement");
}

SnowCanvasStyleToolbarState serialNumberToolbarState(SnowCanvasStyleToolbarSource source,
                                                     qint64 number, quint32 mixed = 0) {
    SnowCanvasStyleToolbarState state;
    state.source = source;
    state.serialNumberStyle.number = number;
    state.serialNumberStyleMixed = mixed;
    return state;
}

void demoSerialNumberControlsRespectSelectedMixedDecreaseState() {
    const SnowCanvasStyleToolbarState selectedZero =
        serialNumberToolbarState(SnowCanvasStyleToolbarSource::SelectedSerialNumber, 0);
    require(!demo_serial_number_controls::selectedSerialNumberCanDecrease(selectedZero),
            "selected serial controls should not decrease a concrete zero");

    const SnowCanvasStyleToolbarState selectedMixed =
        serialNumberToolbarState(SnowCanvasStyleToolbarSource::SelectedSerialNumber, 0,
                                 SnowCanvasSerialNumberStyleMixedNumber);
    require(demo_serial_number_controls::selectedSerialNumberCanDecrease(selectedMixed),
            "selected serial controls should allow decrease when mixed selection may include "
            "positive numbers");
    require(demo_serial_number_controls::serialNumberControlsCanDecrease(selectedMixed),
            "side-panel serial controls should inherit selected mixed decrease state");
}

void demoSerialNumberControlsClampDefaultDecrease() {
    const SnowCanvasStyleToolbarState defaultZero =
        serialNumberToolbarState(SnowCanvasStyleToolbarSource::DefaultSerialNumber, 0);
    require(!demo_serial_number_controls::serialNumberControlsCanDecrease(defaultZero),
            "default serial controls should not enable decrease at zero");

    require(demo_serial_number_controls::defaultSerialNumberAfterStep(3, -5) == 0,
            "default serial stepping should clamp below zero");
    require(demo_serial_number_controls::defaultSerialNumberAfterStep(3, 2) == 5,
            "default serial stepping should increase by the requested delta");
}

void cursorPositionReportsOnlyRealStateChanges() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));

    require(!draft.setCursorPosition(3), "setting the current cursor should not report a change");
    require(draft.setCursorPosition(1), "moving the cursor should report a change");
    require(!draft.hasSelection(), "plain cursor movement should clear selection");
    require(draft.setCursorPosition(2, true), "shift-style cursor movement should report a change");
    require(draft.selectionStart() == 1, "selection should keep the original anchor");
    require(draft.selectionEnd() == 2, "selection should extend to the new cursor");
    require(!draft.setCursorPosition(2, true),
            "repeating selected cursor position should be a no-op");
    require(draft.setCursorPosition(2), "dropping selection at the cursor should report a change");
    require(!draft.hasSelection(), "non-selecting movement should collapse selection");
}

void inputMethodPreeditDoesNotCommitUntilCommitString() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("ab"));
    draft.setCursorPosition(1);

    QInputMethodEvent preedit(QStringLiteral("中"), {});
    require(draft.handleInputMethodEvent(preedit), "preedit should change display text");
    require(draft.text() == QStringLiteral("ab"), "preedit should not mutate committed text");
    require(draft.displayText() == QStringLiteral("a中b"), "preedit should appear in display text");
    require(draft.hasPreedit(), "preedit state should be active");
    require(draft.inputMethodCursorPosition() == 1,
            "IME cursor should report committed-text anchor");

    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("中"));
    require(draft.handleInputMethodEvent(commit), "commit should change committed text");
    require(draft.text() == QStringLiteral("a中b"), "commit should replace preedit range");
    require(!draft.hasPreedit(), "commit should clear preedit state");
    require(draft.cursorPosition() == 2, "commit should move cursor after committed text");
}

void inputMethodCommitReplacementUsesCursorRelativeRange() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abcd"));
    draft.setCursorPosition(2);

    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("XY"), -1, 2);
    require(draft.handleInputMethodEvent(commit), "IME replacement commit should change text");
    require(draft.text() == QStringLiteral("aXYd"),
            "IME replacement should use cursor-relative range");
    require(draft.cursorPosition() == 3,
            "IME replacement should leave cursor after committed text");
    require(draft.undoEdit(), "IME replacement should be undoable");
    require(draft.text() == QStringLiteral("abcd"),
            "undo should restore text before IME replacement");
    require(draft.cursorPosition() == 2, "undo should restore cursor before IME replacement");
}

void draftValidationPreservesSelectionAndHistory() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"),
                [](const QString& text) { return !text.contains(QLatin1Char('!')); });
    draft.setCursorPosition(1);
    draft.setCursorPosition(2, true);
    require(!draft.replaceSelection(QStringLiteral("!")) && draft.text() == QStringLiteral("abc") &&
                draft.selectedText() == QStringLiteral("b"),
            "rejected replacements preserve the accepted text and selection");
    require(!draft.undoEdit() && !draft.redoEdit(), "rejected replacements create no history");
    require(draft.replaceSelection(QStringLiteral("XY")) && draft.text() == QStringLiteral("aXYc"),
            "accepted replacements update the constrained draft");
    require(draft.undoEdit() && draft.selectedText() == QStringLiteral("b"),
            "undo restores the accepted text and selection");
    require(!draft.replaceSelection(QStringLiteral("!")) && draft.redoEdit() &&
                draft.text() == QStringLiteral("aXYc"),
            "a rejected replacement preserves the redo branch");

    draft.begin(QStringLiteral("abc"));
    require(draft.replaceSelection(QStringLiteral("!")) && draft.text() == QStringLiteral("abc!"),
            "a new unrestricted draft releases the previous validator");
}

void draftValidationKeepsImeCompositionIndependent() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"),
                [](const QString& text) { return !text.contains(QLatin1Char('!')); });
    draft.setCursorPosition(1);
    QInputMethodEvent preedit(QStringLiteral("!"), {});
    require(draft.handleInputMethodEvent(preedit) && draft.displayText() == QStringLiteral("a!bc"),
            "composition may contain text that cannot be committed");
    QInputMethodEvent rejected;
    rejected.setCommitString(QStringLiteral("!"));
    require(draft.handleInputMethodEvent(rejected) && !draft.hasPreedit() &&
                draft.text() == QStringLiteral("abc") && draft.cursorPosition() == 1,
            "rejecting an IME commit publishes the end of its composition");

    draft.handleInputMethodEvent(preedit);
    QInputMethodEvent next(QStringLiteral("new"), {});
    next.setCommitString(QStringLiteral("!"));
    require(draft.handleInputMethodEvent(next) && draft.displayText() == QStringLiteral("anewbc") &&
                draft.text() == QStringLiteral("abc"),
            "a rejected commit still starts the same event's next composition");
    QInputMethodEvent rejectedReplacement;
    rejectedReplacement.setCommitString(QStringLiteral("!"), -1, 2);
    require(draft.handleInputMethodEvent(rejectedReplacement) && !draft.hasPreedit() &&
                draft.text() == QStringLiteral("abc"),
            "rejected cursor-relative replacements also release composition");
    require(!draft.undoEdit(), "rejected IME commits create no undo entries");

    QInputMethodEvent accepted;
    accepted.setCommitString(QStringLiteral("X"));
    require(draft.handleInputMethodEvent(accepted) && draft.text() == QStringLiteral("aXbc"),
            "valid IME input continues after rejection");
    require(draft.undoEdit() && draft.text() == QStringLiteral("abc") && draft.redoEdit() &&
                draft.text() == QStringLiteral("aXbc"),
            "only accepted IME input participates in undo and redo");
}

void draftHistoryCommandsReportCompositionChanges() {
    for (const bool redo : {false, true}) {
        SnowCanvasTextDraft draft;
        draft.begin(QStringLiteral("abc"));
        QInputMethodEvent preedit(QStringLiteral("pending"), {});
        draft.handleInputMethodEvent(preedit);
        require(redo ? draft.redoEdit() : draft.undoEdit(),
                "history commands report cleared composition even without an edit entry");
        require(!draft.hasPreedit() && draft.displayText() == QStringLiteral("abc"),
                "history commands restore the accepted presentation");
        require(!(redo ? draft.redoEdit() : draft.undoEdit()),
                "clearing composition creates no history entry");
    }
}

void keyCommandsInsertTextAndReportEditorCommands() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("ab"));
    draft.setCursorPosition(1);

    QKeyEvent insertEvent(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
    const snow_canvas_text_editor_input::KeyResult insertResult =
        snow_canvas_text_editor_input::handleKeyPress(&insertEvent, draft, {});
    require(insertResult.handled, "printable key should be handled by text editor");
    require(insertResult.changed, "printable key should change the draft");
    require(insertResult.command == snow_canvas_text_editor_input::EventCommand::None,
            "printable key should not request editor lifecycle command");
    require(draft.text() == QStringLiteral("axb"), "printable key should insert into draft");

    QKeyEvent commitEvent(QEvent::KeyPress, Qt::Key_Return, Qt::ControlModifier);
    const snow_canvas_text_editor_input::KeyResult commitResult =
        snow_canvas_text_editor_input::handleKeyPress(&commitEvent, draft, {});
    require(commitResult.handled, "control-enter should be handled");
    require(!commitResult.changed, "control-enter should not mutate draft text");
    require(commitResult.command == snow_canvas_text_editor_input::EventCommand::Commit,
            "control-enter should request commit");

    QKeyEvent escapeEvent(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    const snow_canvas_text_editor_input::KeyResult escapeResult =
        snow_canvas_text_editor_input::handleKeyPress(&escapeEvent, draft, {});
    require(escapeResult.handled, "escape should be handled");
    require(!escapeResult.changed, "escape should not mutate draft text");
    require(escapeResult.command == snow_canvas_text_editor_input::EventCommand::Commit,
            "escape should commit the draft and end text editing");
    require(draft.text() == QStringLiteral("axb"), "escape should preserve the complete draft");
}

void deleteRequestsElementRemovalWhileBackspaceEditsCharacters() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));
    draft.setCursorPosition(2);
    QKeyEvent backspace(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    const auto backspaceResult =
        snow_canvas_text_editor_input::handleKeyPress(&backspace, draft, {});
    require(backspaceResult.changed && draft.text() == QStringLiteral("ac"),
            "Backspace continues deleting the previous character");
    QKeyEvent remove(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    const auto deleteResult = snow_canvas_text_editor_input::handleKeyPress(&remove, draft, {});
    require(deleteResult.handled && !deleteResult.changed &&
                deleteResult.command == snow_canvas_text_editor_input::EventCommand::DeleteElement,
            "Delete requests element removal rather than a character edit");
    require(draft.text() == QStringLiteral("ac"),
            "Delete leaves draft mutation to lifecycle handling");
}

void enabledDeleteEditsForwardAndSupportsUndoRedo() {
    const auto remove = [](SnowCanvasTextDraft& draft) {
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        const auto result = snow_canvas_text_editor_input::handleKeyPress(&event, draft, {}, true);
        require(result.handled &&
                    result.command == snow_canvas_text_editor_input::EventCommand::None,
                "enabled Delete is consumed without requesting element removal");
        return result.changed;
    };
    SnowCanvasTextDraft draft;
    for (const QString& removed :
         {QStringLiteral("b"), QStringLiteral("\n"), QString::fromUtf8("\xF0\x9F\x99\x82"),
          QStringLiteral("e\u0301")}) {
        const QString original = QStringLiteral("a") + removed + QStringLiteral("c");
        draft.begin(original);
        draft.setCursorPosition(1);
        require(remove(draft) && draft.text() == QStringLiteral("ac") &&
                    draft.cursorPosition() == 1,
                "Delete removes one forward grapheme or line break and retains the caret");
        require(draft.undoEdit() && draft.text() == original && draft.cursorPosition() == 1,
                "undo restores the character and caret");
        require(draft.redoEdit() && draft.text() == QStringLiteral("ac"),
                "redo reapplies forward deletion");
    }
    draft.begin(QStringLiteral("abcd"));
    draft.setCursorPosition(1);
    draft.setCursorPosition(3, true);
    require(remove(draft) && draft.text() == QStringLiteral("ad") && !draft.hasSelection() &&
                draft.cursorPosition() == 1,
            "Delete removes the selected range");
    draft.setCursorPosition(2);
    require(!remove(draft) && draft.text() == QStringLiteral("ad"),
            "Delete at the end is consumed without changing text");
    draft.begin(QString());
    require(!remove(draft) && !draft.undoEdit(),
            "Delete in an empty draft creates no edit history");
    draft.begin(QStringLiteral("abc"));
    draft.setCursorPosition(1);
    QInputMethodEvent preedit(QStringLiteral("pending"), {});
    draft.handleInputMethodEvent(preedit);
    require(remove(draft) && draft.text() == QStringLiteral("ac") && !draft.hasPreedit(),
            "forward Delete clears preedit through the existing draft editing path");
}

void keyCommandsDelegateCursorMovement() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));

    QTextCursor::MoveOperation movedOperation = QTextCursor::NoMove;
    QTextCursor::MoveMode movedMode = QTextCursor::MoveAnchor;
    QKeyEvent leftEvent(QEvent::KeyPress, Qt::Key_Left, Qt::ShiftModifier);
    const snow_canvas_text_editor_input::KeyResult result =
        snow_canvas_text_editor_input::handleKeyPress(
            &leftEvent, draft,
            [&movedOperation, &movedMode](QTextCursor::MoveOperation operation,
                                          QTextCursor::MoveMode mode) {
                movedOperation = operation;
                movedMode = mode;
                return true;
            });

    require(result.handled, "left arrow should be handled");
    require(result.changed, "left arrow should request editor refresh");
    require(movedOperation == QTextCursor::PreviousCharacter,
            "left arrow should request previous-character movement");
    require(movedMode == QTextCursor::KeepAnchor, "shift-left should keep anchor while moving");
}

void keyCommandsReportNoChangeForNoopEdits() {
    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));
    draft.setCursorPosition(0);

    QKeyEvent backspaceEvent(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    const snow_canvas_text_editor_input::KeyResult backspaceResult =
        snow_canvas_text_editor_input::handleKeyPress(&backspaceEvent, draft, {});
    require(backspaceResult.handled, "backspace at start should still be handled");
    require(!backspaceResult.changed, "backspace at start should not report a text change");
    require(draft.text() == QStringLiteral("abc"), "backspace at start should preserve text");

    QKeyEvent leftEvent(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    const snow_canvas_text_editor_input::KeyResult leftResult =
        snow_canvas_text_editor_input::handleKeyPress(
            &leftEvent, draft, [&draft](QTextCursor::MoveOperation, QTextCursor::MoveMode mode) {
                return draft.setCursorPosition(0, mode == QTextCursor::KeepAnchor);
            });
    require(leftResult.handled, "left at start should still be handled");
    require(!leftResult.changed, "left at start should not report a cursor change");
    require(draft.cursorPosition() == 0, "left at start should preserve cursor");
}

void finishedEditCommitPolicyRequiresViewportAndContent() {
    SnowCanvasTextEditorSession::FinishedEdit edit;

    require(!edit.shouldCommit(true), "new empty finished text edit should not commit");

    edit.text = QStringLiteral("   ");
    require(!edit.shouldCommit(true), "new whitespace-only finished text edit should not commit");

    edit.text = QStringLiteral("text");
    require(edit.shouldCommit(true),
            "new non-empty finished text edit should commit when a viewport exists");
    require(!edit.shouldCommit(false), "finished text edit should not commit without a viewport");

    edit.text.clear();
    edit.hasExistingElement = true;
    require(edit.shouldCommit(true), "existing finished text edit should commit even when emptied");
    require(!edit.shouldCommit(false),
            "existing finished text edit should still require a viewport");
}

void textLayoutMapsDocumentRectsToLocalItemRects() {
    snow_canvas_text_layout::DocumentLayout layout;
    layout.itemWidth = 200.0;
    layout.itemHeight = 100.0;
    layout.topOffset = 10.0;
    layout.documentToCanvasScale = 2.0;
    layout.document = std::make_unique<QTextDocument>();
    layout.document->setPlainText(QStringLiteral("abc"));

    const QRectF localRect =
        snow_canvas_text_layout::documentRectToLocalItemRect(QRectF(3.0, 4.0, 5.0, 6.0), layout);
    requireNear(localRect.left(), -94.0, "document rect should map x into local item coordinates");
    requireNear(localRect.top(), -32.0, "document rect should map y into local item coordinates");
    requireNear(localRect.width(), 10.0, "document rect width should scale to item coordinates");
    requireNear(localRect.height(), 12.0, "document rect height should scale to item coordinates");
}

void resizedAlignedTextKeepsCaretClickAndSelectionGeometryConsistent() {
    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.center_x = 0.0;
    item.center_y = 0.0;
    item.width = 4000.0;
    item.height = 160.0;
    item.font_size = snow_canvas_text::defaultTextFontSize();
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_CENTER;
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;

    const QString text = QStringLiteral(
        "resizing this text element to a narrower width must keep every wrapped line editable");
    snow_canvas_text_layout::DocumentLayout wideLayout =
        snow_canvas_text_layout::createDocumentLayout(item, QFont(), 1.0, text, true);
    QTextBlock wideBlock = wideLayout.textDocument().begin();
    require(wideBlock.isValid() && wideBlock.layout() != nullptr &&
                wideBlock.layout()->lineCount() == 1,
            "text should begin on one line before its width is reduced");

    item.width = 140.0;
    snow_canvas_text_layout::DocumentLayout layout =
        snow_canvas_text_layout::createDocumentLayout(item, QFont(), 1.0, text, true);
    QTextBlock block = layout.textDocument().begin();
    require(block.isValid() && block.layout() != nullptr,
            "resized aligned text should create a laid-out text block");
    require(block.layout()->lineCount() > 1, "reducing text width should create wrapped lines");
    const QTextLine line = block.layout()->lineAt(1);
    require(line.isValid() && line.textStart() > 0 && line.textLength() > 1,
            "resized aligned text should create a non-empty second line");

    const QRectF blockRect = layout.textDocument().documentLayout()->blockBoundingRect(block);
    const int blockCursorPosition = line.textStart() + 1;
    const int documentCursorPosition = block.position() + blockCursorPosition;
    const qreal firstCursorX = line.cursorToX(blockCursorPosition);
    const qreal secondCursorX = line.cursorToX(blockCursorPosition + 1);
    const QRectF caret = snow_canvas_text_layout::cursorRectInDocument(layout.textDocument(),
                                                                       documentCursorPosition);
    requireNear(caret.left(), blockRect.left() + firstCursorX,
                "resized wrapped caret should use a block-relative QTextLine cursor position");

    const QVector<QRectF> selectionRects = snow_canvas_text_layout::rangeRectsInDocument(
        layout.textDocument(), documentCursorPosition, documentCursorPosition + 1);
    require(selectionRects.size() == 1,
            "single-character resized aligned selection should create one rectangle");
    requireNear(selectionRects[0].left(), blockRect.left() + qMin(firstCursorX, secondCursorX),
                "resized wrapped selection should use block-relative QTextLine cursor positions");
    requireNear(selectionRects[0].width(), qMax<qreal>(1.0, std::abs(secondCursorX - firstCursorX)),
                "resized aligned selection width should match the selected glyph advance");

    SceneDisplayInfo sceneInfo{};
    sceneInfo.surface_width = 800.0;
    sceneInfo.surface_height = 600.0;
    sceneInfo.camera_zoom = 1.0;
    const QRectF caretInView = snow_canvas_text_editor_view::cursorRect(
        item, QFont(), sceneInfo, text, documentCursorPosition);
    const int hitPosition = snow_canvas_text_editor_view::cursorPositionForViewPosition(
        item, QFont(), sceneInfo, caretInView.center(), text);
    require(hitPosition == documentCursorPosition,
            "clicking a resized aligned caret should resolve to the painted cursor position");
}

void textFontSizeFallbackIsSharedAcrossCreationAndMeasurement() {
    requireNear(snow_canvas_text::defaultTextFontSize(), 30.0,
                "default text font size should be 30px");
    requireNear(SnowCanvasTextStyle{}.fontSize, snow_canvas_text::defaultTextFontSize(),
                "Qt text style should use the shared default font size");
    require(SnowCanvasTextStyle{}.color == QColor(0xf4, 0x21, 0x2c),
            "Qt text style should use the default text color");
    require(SnowCanvasSerialNumberStyle{}.color == QColor(0xf4, 0x21, 0x2c),
            "Qt serial-number style should use the default serial-number color");
    requireNear(SnowCanvasTextStyle{}.cornerRadii.topLeft, 6.0,
                "Qt text style should use the default corner radius");

    SnowTextStyle zeroStyle{};
    zeroStyle.font_size = 0.0;
    SnowTextStyle defaultStyle{};
    defaultStyle.font_size = snow_canvas_text::defaultTextFontSize();

    requireNear(snow_canvas_text::resolvedTextFontSize(zeroStyle.font_size),
                snow_canvas_text::defaultTextFontSize(),
                "non-positive text font size should resolve to default");
    requireNear(snow_canvas_text::resolvedTextFontSize(1.0),
                snow_canvas_text::minimumTextFontSize(),
                "positive text font size below engine minimum should clamp to minimum");

    SnowCanvasSceneItem item;
    snow_canvas_text::applyTextStyleToSceneItem(item, zeroStyle);
    requireNear(item.font_size, snow_canvas_text::defaultTextFontSize(),
                "style application should clamp non-positive font size to default");

    const QFont baseFont;
    const SnowTextElementInfo info =
        snow_canvas_text::newTextInfoAt(QPointF(10.0, 20.0), baseFont, zeroStyle);
    requireNear(info.font_size, snow_canvas_text::defaultTextFontSize(),
                "new text info should use default font size");

    const SnowTextLayoutSize zeroLayout =
        snow_canvas_text_measurement::measureEmptyDraftLayout(zeroStyle, baseFont);
    const SnowTextLayoutSize defaultLayout =
        snow_canvas_text_measurement::measureEmptyDraftLayout(defaultStyle, baseFont);
    requireNear(zeroLayout.width, defaultLayout.width,
                "empty draft width should use shared default font size");
    requireNear(zeroLayout.height, defaultLayout.height,
                "empty draft height should use shared default font size");
}

void serialNumberBoundTextMeasurementUsesCreatedTextStyle() {
    const QFont baseFont;
    SnowTextStyle textStyle{};
    textStyle.font_size = 12.0;
    SnowSerialNumberStyle serialNumberStyle{};
    serialNumberStyle.font_size = 42.0;

    const SnowTextLayoutSize expectedLayout =
        snow_canvas_text_measurement::measureEmptyDraftLayout(textStyle, baseFont);
    const SnowTextLayoutSize actualLayout =
        snow_canvas_text_measurement::measureSerialNumberBoundTextLayout(textStyle, baseFont);

    requireNear(actualLayout.width, expectedLayout.width,
                "serial bound text width should use the created text style");
    requireNear(actualLayout.height, expectedLayout.height,
                "serial bound text height should use the created text style");
    SnowTextStyle serialSizedTextStyle = textStyle;
    serialSizedTextStyle.font_size = serialNumberStyle.font_size;
    require(actualLayout.height < snow_canvas_text_measurement::measureEmptyDraftLayout(
                                      serialSizedTextStyle, baseFont)
                                      .height,
            "serial bound text measurement should preserve the default text font size");
}

void textElementInfoDecodingBuildsOwnedPreview() {
    SnowTextElementInfo info{};
    const QByteArray text = QByteArrayLiteral("abc");
    std::memcpy(info.text_utf8, text.constData(), static_cast<std::size_t>(text.size()));
    info.text_utf8_len = static_cast<std::uint32_t>(text.size());
    info.text_truncated = 1;

    const QByteArray family = QByteArrayLiteral("Inter");
    std::memcpy(info.font_family_utf8, family.constData(), static_cast<std::size_t>(family.size()));
    info.font_family_utf8_len = static_cast<std::uint32_t>(family.size());
    info.font_family_truncated = 1;

    require(snow_canvas_text::textFromElementInfo(info) == QStringLiteral("abc"),
            "text element info should decode bounded UTF-8 text");

    const SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(info);
    require(snow_canvas_text::textFromSceneItem(item) == QStringLiteral("abc"),
            "preview item should carry decoded element text");
    require(snow_canvas_text::fontFamilyFromSceneItem(item) == QStringLiteral("Inter"),
            "preview item should carry decoded font family");
}

void textSceneItemCopyPreservesCompleteUtf8() {
    const QString emoji = QString::fromUtf8("\xf0\x9f\x98\x80");

    const int textPrefixLength = SNOW_TEXT_UTF8_CAPACITY - 1;
    require(textPrefixLength > 0, "text UTF-8 capacity should allow truncation boundary test");
    const QString textPrefix(textPrefixLength, QLatin1Char('a'));
    SnowCanvasSceneItem textItem;
    snow_canvas_text::copyTextToSceneItem(textItem, textPrefix + emoji);

    require(textItem.text_utf8_len ==
                static_cast<std::uint32_t>((textPrefix + emoji).toUtf8().size()),
            "owned scene item text should preserve complete UTF-8 content");
    require(snow_canvas_text::textFromSceneItem(textItem) == textPrefix + emoji,
            "owned scene item text should decode the complete value");
}

void textStyleConversionsTruncateFontFamilyAtUtf8Boundaries() {
    const QString emoji = QString::fromUtf8("\xf0\x9f\x98\x80");
    const int prefixLength = SNOW_FONT_FAMILY_UTF8_CAPACITY - 1;
    require(prefixLength > 0, "font-family UTF-8 capacity should allow truncation boundary test");
    const QString prefix(prefixLength, QLatin1Char('f'));

    SnowCanvasTextStyle textStyle;
    textStyle.fontFamily = prefix + emoji;
    const SnowTextStyle engineTextStyle = snow_canvas_types::toEngineTextStyle(textStyle);
    require(engineTextStyle.font_family_utf8_len == static_cast<std::uint32_t>(prefixLength),
            "text style conversion should avoid partial UTF-8 code points");
    require(engineTextStyle.font_family_truncated != 0,
            "text style conversion should mark UTF-8 boundary truncation");
    require(snow_canvas_types::toCanvasTextStyle(engineTextStyle).fontFamily == prefix,
            "text style conversion should round-trip the valid truncated font-family prefix");

    SnowCanvasSerialNumberStyle serialStyle;
    serialStyle.fontFamily = prefix + emoji;
    const SnowSerialNumberStyle engineSerialStyle =
        snow_canvas_types::toEngineSerialNumberStyle(serialStyle);
    require(engineSerialStyle.font_family_utf8_len == static_cast<std::uint32_t>(prefixLength),
            "serial-number style conversion should avoid partial UTF-8 code points");
    require(engineSerialStyle.font_family_truncated != 0,
            "serial-number style conversion should mark UTF-8 boundary truncation");
    require(
        snow_canvas_types::toCanvasSerialNumberStyle(engineSerialStyle).fontFamily == prefix,
        "serial-number style conversion should round-trip the valid truncated font-family prefix");
}

void textStyleStateEqualityBoundsFontFamilyLengths() {
    SnowTextStyle lhs{};
    SnowTextStyle rhs{};
    lhs.font_family_truncated = 1;
    rhs.font_family_truncated = 1;
    lhs.font_family_utf8_len = SNOW_FONT_FAMILY_UTF8_CAPACITY + 1;
    rhs.font_family_utf8_len = SNOW_FONT_FAMILY_UTF8_CAPACITY + 8;
    std::memset(lhs.font_family_utf8, 'a', sizeof(lhs.font_family_utf8));
    std::memset(rhs.font_family_utf8, 'a', sizeof(rhs.font_family_utf8));

    require(snow_canvas_state::textStylesEqual(lhs, rhs),
            "text style equality should compare only bounded font-family bytes");

    rhs.font_family_utf8[SNOW_FONT_FAMILY_UTF8_CAPACITY - 1] = 'b';
    require(!snow_canvas_state::textStylesEqual(lhs, rhs),
            "text style equality should still detect bounded font-family byte changes");

    SnowSerialNumberStyle serialLhs{};
    SnowSerialNumberStyle serialRhs{};
    serialLhs.font_family_truncated = 1;
    serialRhs.font_family_truncated = 1;
    serialLhs.font_family_utf8_len = SNOW_FONT_FAMILY_UTF8_CAPACITY + 3;
    serialRhs.font_family_utf8_len = SNOW_FONT_FAMILY_UTF8_CAPACITY + 5;
    std::memset(serialLhs.font_family_utf8, 's', sizeof(serialLhs.font_family_utf8));
    std::memset(serialRhs.font_family_utf8, 's', sizeof(serialRhs.font_family_utf8));

    require(snow_canvas_state::serialNumberStylesEqual(serialLhs, serialRhs),
            "serial-number style equality should compare only bounded font-family bytes");
}

void textMeasurementBuildsAutoResizeLayoutOverridesFromSnapshots() {
    SnowTextStyle style{};
    style.font_size = snow_canvas_text::defaultTextFontSize();

    SnowTextElementInfo infos[2] = {};
    infos[0].id = SnowElementId{10, 2};
    infos[0].font_size = style.font_size / 2.0;
    infos[0].auto_resize = 1;
    const QByteArray measuredText = QByteArrayLiteral("auto");
    std::memcpy(infos[0].text_utf8, measuredText.constData(),
                static_cast<std::size_t>(measuredText.size()));
    infos[0].text_utf8_len = static_cast<std::uint32_t>(measuredText.size());

    infos[1].id = SnowElementId{11, 2};
    infos[1].font_size = style.font_size / 2.0;
    infos[1].auto_resize = 0;
    infos[1].width = 40.0;
    infos[1].height = 20.0;
    const QByteArray fixedText = QByteArrayLiteral("fixed width note that wraps");
    std::memcpy(infos[1].text_utf8, fixedText.constData(),
                static_cast<std::size_t>(fixedText.size()));
    infos[1].text_utf8_len = static_cast<std::uint32_t>(fixedText.size());

    const snow_canvas_text_measurement::TextLayoutOverrideMeasurement measurement =
        snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(infos, 2, style, QFont());

    require(measurement.success, "snapshot layout measurement should succeed");
    // A font change re-renders the glyphs, so fixed-size text must be measured
    // too: the re-measured wrapped height and ink box anchor decorations and
    // dirty regions to the edges the frame actually paints.
    require(measurement.layouts.size() == 2,
            "snapshot layout measurement must also measure fixed-size text");
    require(measurement.layouts[0].id.index == infos[0].id.index &&
                measurement.layouts[0].id.generation == infos[0].id.generation,
            "snapshot layout measurement should preserve measured text id");
    require(measurement.layouts[0].size.width > 1.0,
            "snapshot layout measurement should produce width");
    require(measurement.layouts[0].size.height > 1.0,
            "snapshot layout measurement should produce height");
    require(measurement.layouts[1].size.width > 1.0 && measurement.layouts[1].size.height > 1.0,
            "fixed-size text measurement should produce a wrapped layout");
    require(measurement.layouts[1].size.content_width > 1.0 &&
                measurement.layouts[1].size.content_width <= measurement.layouts[1].size.width,
            "fixed-size text measurement should report the wrapped ink box");
}

void textEditTargetResolvesCreateHitAndSelectedText() {
    ScopedRuntimeHandle runtime;
    require(snow_runtime_create(runtime.outParam()) == SNOW_OK,
            "runtime creation should succeed for text edit target tests");

    SnowCanvasViewport viewport;
    SnowEngineConfig config = snow_canvas_viewport::defaultEngineConfig();
    require(viewport.create(runtime.get(), config),
            "viewport creation should succeed for text edit target tests");

    QFont baseFont;
    SnowTextStyle style{};
    style.font_size = snow_canvas_text::defaultTextFontSize();

    const QPointF createPoint(12.0, 34.0);
    require(!snow_canvas_text_edit_target::resolveTextEditTarget(
                 runtime.get(), viewport.get(), createPoint, baseFont, style, false)
                 .has_value(),
            "text edit target should not create a draft when creation is disabled");

    const std::optional<SnowTextElementInfo> created =
        snow_canvas_text_edit_target::resolveTextEditTarget(runtime.get(), viewport.get(),
                                                            createPoint, baseFont, style, true);
    const SnowTextElementInfo& createdValue =
        requireValue(created, "text edit target should create a draft target on empty canvas");
    requireNear(createdValue.center_x, createPoint.x(), "created text edit target center x");
    requireNear(createdValue.center_y, createPoint.y(), "created text edit target center y");

    const QByteArray text = QByteArrayLiteral("target");
    require(snow_viewport_create_text(runtime.get(), viewport.get(), 50.0, 60.0, text.constData(),
                                      static_cast<std::uint32_t>(text.size()), 40.0,
                                      20.0) == SNOW_OK,
            "runtime should create text for edit target hit testing");

    const QPointF hitPoint(50.0, 60.0);
    const std::optional<SnowTextElementInfo> hit =
        snow_canvas_text_edit_target::resolveTextEditTarget(runtime.get(), viewport.get(), hitPoint,
                                                            baseFont, style, false);
    require(hit.has_value(), "text edit target should resolve existing hit text");
    require(snow_canvas_text::textFromElementInfo(*hit) == QStringLiteral("target"),
            "text edit target should return the hit text element info");

    SnowElementId hitId{};
    std::uint8_t hitFlag = 0;
    require(snow_viewport_hit_text(runtime.get(), viewport.get(), hitPoint.x(), hitPoint.y(),
                                   &hitId, &hitFlag) == SNOW_OK &&
                hitFlag != 0,
            "runtime should expose the created text id for selected target testing");

    ScopedChangedViewportList changedViewports;
    require(snow_viewport_select_element_ex(runtime.get(), viewport.get(), hitId,
                                            changedViewports.outParam()) == SNOW_OK,
            "runtime should select text for selected edit target testing");

    const std::optional<SnowTextElementInfo> selected =
        snow_canvas_text_edit_target::resolveSelectedTextEditTarget(runtime.get(), viewport.get(),
                                                                    hitPoint, false);
    require(selected.has_value(),
            "selected text edit target should resolve a selected hit text element");
    require(snow_canvas_text::textFromElementInfo(*selected) == QStringLiteral("target"),
            "selected text edit target should return selected text element info");

    require(!snow_canvas_text_edit_target::resolveSelectedTextEditTarget(
                 runtime.get(), viewport.get(), hitPoint, true)
                 .has_value(),
            "serial-bound selected target should reject ordinary selected text");
}

void textEditGeometryAnchorsRespectHorizontalAlignment() {
    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.center_x = 100.0;
    item.center_y = 50.0;
    item.width = 40.0;
    item.height = 20.0;
    item.rotation = 0.0;

    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    QPointF anchor = snow_canvas_text_edit_geometry::topAnchorForItem(item);
    requireNear(anchor.x(), 80.0, "left-aligned text top anchor x");
    requireNear(anchor.y(), 40.0, "left-aligned text top anchor y");
    QPointF center = snow_canvas_text_edit_geometry::centerForTopAnchor(item, anchor);
    requireNear(center.x(), item.center_x, "left-aligned top anchor should round-trip center x");
    requireNear(center.y(), item.center_y, "left-aligned top anchor should round-trip center y");

    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_CENTER;
    anchor = snow_canvas_text_edit_geometry::topAnchorForItem(item);
    requireNear(anchor.x(), 100.0, "center-aligned text top anchor x");
    requireNear(anchor.y(), 40.0, "center-aligned text top anchor y");

    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT;
    anchor = snow_canvas_text_edit_geometry::topAnchorForItem(item);
    requireNear(anchor.x(), 120.0, "right-aligned text top anchor x");
    requireNear(anchor.y(), 40.0, "right-aligned text top anchor y");

    const QPointF creationAnchor =
        snow_canvas_text_edit_geometry::topAnchorForCreationPoint(item, QPointF(10.0, 30.0));
    requireNear(creationAnchor.x(), 10.0, "new text creation anchor x");
    requireNear(creationAnchor.y(), 20.0, "new text creation anchor y");
}

void textEditorViewMapsCanvasHitTestingAndEditingRegion() {
    SceneDisplayInfo sceneInfo{};
    sceneInfo.surface_width = 200.0;
    sceneInfo.surface_height = 100.0;
    sceneInfo.camera_center_x = 10.0;
    sceneInfo.camera_center_y = 20.0;
    sceneInfo.camera_zoom = 2.0;

    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.element_id = SnowElementId{5, 2};
    item.center_x = 15.0;
    item.center_y = 25.0;
    item.width = 20.0;
    item.height = 10.0;
    item.font_size = snow_canvas_text::defaultTextFontSize();
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;

    const QPointF centerView =
        snow_canvas_text_editor_view::canvasToViewPoint(sceneInfo, QPointF(15.0, 25.0));
    requireNear(centerView.x(), 110.0, "text editor view should map canvas x through scene camera");
    requireNear(centerView.y(), 60.0, "text editor view should map canvas y through scene camera");

    require(snow_canvas_text_editor_view::itemContainsViewPosition(item, sceneInfo, centerView),
            "text editor view hit testing should include the item center");
    require(!snow_canvas_text_editor_view::itemContainsViewPosition(item, sceneInfo,
                                                                    QPointF(131.0, 60.0)),
            "text editor view hit testing should reject points outside the item bounds");

    SnowCanvasTextDraft draft;
    draft.begin(QStringLiteral("abc"));
    const QRegion region =
        snow_canvas_text_editor_view::editingRegion(item, draft, QFont(), sceneInfo);
    require(!region.isEmpty(), "text editor view editing region should be non-empty");
    require(region.contains(centerView.toPoint()),
            "text editor view editing region should include preview bounds");

    const QRectF logicalBounds = snow_canvas_render_geometry::sceneItemBounds(sceneInfo, item);
    item.fill = SnowColorRgba8{0xff, 0xff, 0xff, 0xff};
    const QRectF fillBounds = snow_canvas_render_geometry::sceneItemBounds(sceneInfo, item);
    require(
        fillBounds.left() < logicalBounds.left() && fillBounds.right() > logicalBounds.right() &&
            fillBounds.top() < logicalBounds.top() && fillBounds.bottom() > logicalBounds.bottom(),
        "editing text bounds should include background fill padding");
    const QRegion fillEditingRegion =
        snow_canvas_text_editor_view::editingRegion(item, draft, QFont(), sceneInfo);
    require(
        fillEditingRegion.contains(snow_canvas_render_geometry::alignedRectForBounds(fillBounds)),
        "text editing dirty region should cover the background fill");

    item.fill = SnowColorRgba8{};
    item.stroke = SnowColorRgba8{0, 0, 0, 0xff};
    item.stroke_width = 12.0;
    item.text_utf8_len = 3;
    const QRectF strokeBounds = snow_canvas_render_geometry::sceneItemBounds(sceneInfo, item);
    require(strokeBounds.left() < logicalBounds.left() &&
                strokeBounds.right() > logicalBounds.right() &&
                strokeBounds.top() < logicalBounds.top() &&
                strokeBounds.bottom() > logicalBounds.bottom(),
            "editing text bounds should include visible stroke paint");
    const QRegion strokeEditingRegion =
        snow_canvas_text_editor_view::editingRegion(item, draft, QFont(), sceneInfo);
    require(strokeEditingRegion.contains(
                snow_canvas_render_geometry::alignedRectForBounds(strokeBounds)),
            "text editing dirty region should cover the visible stroke");

    const QRectF caret = snow_canvas_text_editor_view::cursorRect(
        item, QFont(), sceneInfo, draft.displayText(), draft.displayCursorPosition());
    require(!caret.isEmpty(), "text editor view should resolve a caret rectangle");

    const int cursorPosition = snow_canvas_text_editor_view::cursorPositionForViewPosition(
        item, QFont(), sceneInfo, centerView, draft.text());
    require(cursorPosition >= 0 && cursorPosition <= draft.text().size(),
            "text editor view should clamp hit-tested cursor positions to draft text bounds");
}

void bahnschriftCondensedMeasurementUsesDocumentHeight() {
    const QString family = QStringLiteral("Bahnschrift Condensed");
    SnowTextElementInfo info{};
    info.font_size = 64.0;
    SnowCanvasSceneItem item = snow_canvas_text::defaultPreviewItem(info);
    item.setFontFamilyUtf8(family.toUtf8());

    const QFont baseFont = QApplication::font();
    const snow_canvas_text_layout::FontResolution font =
        snow_canvas_text_layout::resolveFont(baseFont, item, 1.0);
    if (!QFontInfo(font.font).family().contains(QStringLiteral("Bahnschrift"))) {
        return;
    }

    const QString text = QStringLiteral("Bahnschrift Condensed");
    const QSizeF measuredSize = snow_canvas_text_layout::measureNaturalText(text, baseFont, item);
    item.width = measuredSize.width();
    item.height = measuredSize.height();
    snow_canvas_text_layout::DocumentLayout documentLayout =
        snow_canvas_text_layout::createDocumentLayout(item, baseFont, 1.0, text, false);
    const QTextBlock block = documentLayout.textDocument().begin();
    require(block.isValid() && block.layout() != nullptr && block.layout()->lineCount() == 1,
            "Bahnschrift Condensed natural measurement should produce one document line");
    requireNear(measuredSize.height(),
                documentLayout.textDocument().size().height() *
                    documentLayout.documentToCanvasScale,
                "Bahnschrift Condensed measurement should use the painted document line height");
}

QRect darkPixelBounds(const QImage& image) {
    QRect bounds;
    bool hasDarkPixel = false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.alpha() == 0 || pixel.red() >= 250 || pixel.green() >= 250 ||
                pixel.blue() >= 250) {
                continue;
            }
            const QRect pixelRect(x, y, 1, 1);
            bounds = hasDarkPixel ? bounds.united(pixelRect) : pixelRect;
            hasDarkPixel = true;
        }
    }
    return bounds;
}

void serialNumberFormattedLabelsRenderAndFitBadges() {
#if defined(Q_OS_WIN)
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc")) >= 0,
            "Chinese number rendering requires a CJK fallback font");
#endif
    const QList<QByteArray> labels = {"1",
                                      "27",
                                      "104",
                                      "XXVII",
                                      "aa",
                                      "AA",
                                      QByteArray::fromHex("e4ba8ce58d81e4b883"),
                                      "MMMCMXCIX",
                                      "CRPXNLSKVLJFHG",
                                      "9223372036854775807"};
    SceneDisplayInfo info{};
    info.surface_width = 240;
    info.surface_height = 240;
    info.camera_zoom = 1.0;
    for (const auto shape :
         {SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE,
          SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE}) {
        QSize shortLabelInkSize;
        for (double diameter : {6.0, 40.0, 100.0}) {
            QList<QImage> rendered;
            for (const QByteArray& label : labels) {
                SnowCanvasSceneItem item;
                item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
                item.serial_number_type = static_cast<std::uint8_t>(shape);
                item.serial_number = 27;
                item.width = item.height = diameter;
                item.font_size = 32.0;
                item.opacity = 1.0;
                item.stroke = SnowColorRgba8{255, 255, 255, 255};
                item.stroke_width = 3.0;
                item.fill = SnowColorRgba8{255, 255, 255, 255};
                item.fill_style = SNOW_FILL_STYLE_SOLID;
                item.text_color = SnowColorRgba8{0, 0, 0, 255};
                item.setTextUtf8(label);
                QImage image(240, 240, QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                painter.setFont(QApplication::font());
                snow_canvas_renderer::renderSceneItems(
                    {&painter, &info, &item, 1, QRegion(image.rect())});
                painter.end();
                const QRect ink = darkPixelBounds(image);
                const double contentDiameter = diameter * 0.9 - 2.0 * item.stroke_width;
                if (contentDiameter <= 0.0) {
                    require(ink.isEmpty(),
                            "badges consumed by stroke and padding must not paint a label");
                    continue;
                }
                require(!ink.isEmpty(), "each numeric label paints visible glyphs");
                require(ink.width() <= contentDiameter + 2 && ink.height() <= contentDiameter + 2,
                        "long and Chinese labels leave inner padding inside the badge stroke");
                if (shape == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE ||
                    shape == SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE) {
                    require(std::hypot(ink.width(), ink.height()) <= contentDiameter + 3.0,
                            "circular labels leave padding at the glyph rectangle corners");
                }
                if (label == "1") {
                    if (shortLabelInkSize.isEmpty()) {
                        shortLabelInkSize = ink.size();
                    } else {
                        require(ink.size() == shortLabelInkSize,
                                "short labels keep their font size when more space is available");
                    }
                }
                require(std::abs(ink.center().x() - 119) <= 2 &&
                            std::abs(ink.center().y() - 119) <= 2,
                        "formatted glyphs remain optically centered");
                for (const auto& previous : rendered)
                    require(previous != image,
                            "each notation renders its UTF-8 label instead of decimal digits");
                rendered.append(image);
            }
        }
    }
}

void bahnschriftCondensedSerialNumberUsesResolvedGlyphBounds() {
    constexpr double zoom = 1.37;
    const QString family = QStringLiteral("Bahnschrift Condensed");
    SnowCanvasSceneItem item;
    item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    item.width = 40.0;
    item.height = 40.0;
    item.font_size = 63.25;
    item.serial_number = 88;
    item.fill = SnowColorRgba8{0xff, 0xff, 0xff, 0xff};
    item.stroke = SnowColorRgba8{0, 0, 0, 0};
    item.text_color = SnowColorRgba8{0, 0, 0, 0xff};
    item.fill_style = SNOW_FILL_STYLE_SOLID;
    item.opacity = 1.0;
    item.setFontFamilyUtf8(family.toUtf8());

    const QFont baseFont = QApplication::font();
    snow_canvas_text_layout::SingleLineLayout layout =
        snow_canvas_text_layout::createSingleLineLayout(QStringLiteral("88"), baseFont, item, zoom);
    if (!QFontInfo(layout.resolution.font).family().contains(QStringLiteral("Bahnschrift"))) {
        return;
    }
    require(layout.visualBounds.isValid() && !layout.visualBounds.isEmpty(),
            "Bahnschrift Condensed serial number should have resolved glyph bounds");
    requireNear(layout.resolution.font.pixelSize() * layout.resolution.scale, item.font_size * zoom,
                "serial-number font resolution should preserve the requested view pixel size");

    const QSize imageSize(320, 320);
    SceneDisplayInfo sceneInfo{};
    sceneInfo.surface_width = imageSize.width();
    sceneInfo.surface_height = imageSize.height();
    sceneInfo.camera_zoom = zoom;
    QImage image(imageSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setFont(baseFont);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &sceneInfo, &item, 1, QRegion(image.rect())});
    painter.end();

    const QRect paintedBounds = darkPixelBounds(image);
    require(!paintedBounds.isEmpty(), "Bahnschrift Condensed serial number should paint text");
    const QSizeF resolvedVisualSize = layout.visualBounds.size() * layout.resolution.scale;
    const double contentSize = item.width * 0.9 * zoom;
    const double fitScale = qMin(
        1.0, contentSize / std::hypot(resolvedVisualSize.width(), resolvedVisualSize.height()));
    const QSizeF measuredViewSize = resolvedVisualSize * fitScale;
    require(std::abs(paintedBounds.width() - measuredViewSize.width()) <= 2.0,
            "serial-number painted width should match resolved glyph width");
    require(std::abs(paintedBounds.height() - measuredViewSize.height()) <= 2.0,
            "serial-number painted height should match resolved glyph height");
    require(std::abs(paintedBounds.center().x() - image.rect().center().x()) <= 1.0,
            "serial-number measured glyphs should be horizontally centered");
    require(std::abs(paintedBounds.center().y() - image.rect().center().y()) <= 1.0,
            "serial-number measured glyphs should be vertically centered");
}

void serialNumberGlyphBaselinesRemainCentered() {
    // The largest badge, including its stroke at maximum zoom, fits within 160
    // logical pixels. Keep the canvas tight to bound pixel scanning in this matrix.
    constexpr int kSurfaceSize = 160;
    const QList<QByteArray> labels = {
        "1",
        "3",
        "7",
        "8",
        "27",
        "104",
        "888",
        "9223372036854775807",
        "a",
        "g",
        "j",
        "p",
        "q",
        "y",
        "ag",
        "gy",
        QByteArray::fromHex("e4b880"),
        QByteArray::fromHex("e4ba8c"),
        QByteArray::fromHex("e99bb6"),
        QByteArray::fromHex("e4baac"),
    };
    const QList<QFont> fonts = {QApplication::font(),
                                QFontDatabase::systemFont(QFontDatabase::FixedFont)};
    SceneDisplayInfo info{};
    info.surface_width = info.surface_height = kSurfaceSize;
    info.camera_center_x = -10.25;
    info.camera_center_y = 33.5;
    for (const QFont& font : fonts) {
        for (const auto shape :
             {SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE,
              SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE}) {
            for (double zoom : {0.65, 1.37}) {
                info.camera_zoom = zoom;
                for (double diameter : {40.0, 100.0}) {
                    for (qreal dpr : {1.0, 2.0}) {
                        for (double rotation : {0.0, 3.14159265358979323846 / 2.0}) {
                            for (const QByteArray& label : labels) {
                                SnowCanvasSceneItem item;
                                item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
                                item.serial_number_type = static_cast<std::uint8_t>(shape);
                                item.center_x = -10.125;
                                item.center_y = 33.25;
                                item.width = item.height = diameter;
                                item.rotation = rotation;
                                item.font_size = 63.25;
                                item.opacity = 1.0;
                                item.stroke = item.fill = SnowColorRgba8{255, 255, 255, 255};
                                item.stroke_width = 3.0;
                                item.fill_style = SNOW_FILL_STYLE_SOLID;
                                item.text_color = SnowColorRgba8{0, 0, 0, 255};
                                item.setTextUtf8(label);
                                QImage image(
                                    QSize(qRound(kSurfaceSize * dpr), qRound(kSurfaceSize * dpr)),
                                    QImage::Format_ARGB32_Premultiplied);
                                image.setDevicePixelRatio(dpr);
                                image.fill(Qt::transparent);
                                QPainter painter(&image);
                                painter.setFont(font);
                                snow_canvas_renderer::renderSceneItems(
                                    {&painter, &info, &item, 1,
                                     QRegion(QRect(0, 0, kSurfaceSize, kSurfaceSize))});
                                painter.end();
                                const QRect ink = darkPixelBounds(image);
                                require(!ink.isEmpty(),
                                        "each baseline variant paints visible glyphs");
                                const QPointF expected = snow_canvas_render_geometry::canvasToView(
                                    snow_canvas_render_geometry::sceneProjection(info),
                                    item.center_x, item.center_y);
                                const QPointF paintedCenter = QRectF(ink).center() / dpr;
                                require(std::abs(paintedCenter.x() - expected.x()) <= 2.0 &&
                                            std::abs(paintedCenter.y() - expected.y()) <= 2.0,
                                        "digits, descenders and CJK fallback glyphs stay centered "
                                        "across zoom, rotation and pixel density");
                                const double contentSize =
                                    (diameter * 0.9 - 2.0 * item.stroke_width) * zoom * dpr;
                                require(ink.width() <= contentSize + 2.0 &&
                                            ink.height() <= contentSize + 2.0,
                                        "baseline variants preserve inner padding at every scale");
                                if (shape == SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE ||
                                    shape == SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE) {
                                    require(std::hypot(ink.width(), ink.height()) <=
                                                contentSize + 3.0,
                                            "circular glyph corners preserve inner padding across "
                                            "zoom, rotation and pixel density");
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

void serialNumberLabelsIgnoreInheritedTextDecorations() {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setBold(true);
    font.setItalic(true);
    SceneDisplayInfo info{};
    info.surface_width = info.surface_height = 240;
    info.camera_zoom = 1.37;
    for (const QByteArray& family : {QByteArray(), QApplication::font().family().toUtf8()}) {
        for (const auto shape :
             {SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE}) {
            for (qreal dpr : {1.0, 2.0}) {
                SnowCanvasSceneItem item;
                item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
                item.serial_number_type = static_cast<std::uint8_t>(shape);
                item.width = item.height = 40.0;
                item.font_size = 63.25;
                item.opacity = 1.0;
                item.stroke = item.fill = SnowColorRgba8{255, 255, 255, 255};
                item.stroke_width = 3.0;
                item.fill_style = SNOW_FILL_STYLE_SOLID;
                item.text_color = SnowColorRgba8{0, 0, 0, 255};
                item.setTextUtf8("27");
                item.setFontFamilyUtf8(family);
                const auto render = [&](const QFont& baseFont) {
                    QImage image(QSize(qRound(240 * dpr), qRound(240 * dpr)),
                                 QImage::Format_ARGB32_Premultiplied);
                    image.setDevicePixelRatio(dpr);
                    image.fill(Qt::transparent);
                    QPainter painter(&image);
                    painter.setFont(baseFont);
                    snow_canvas_renderer::renderSceneItems(
                        {&painter, &info, &item, 1, QRegion(QRect(0, 0, 240, 240))});
                    require(painter.font() == baseFont,
                            "serial rendering restores the caller's font state");
                    painter.end();
                    return image;
                };
                const QImage undecorated = render(font);
                require(!darkPixelBounds(undecorated).isEmpty(),
                        "the undecorated serial label paints visible glyphs");
                for (int decorations = 1; decorations < 8; ++decorations) {
                    QFont decorated = font;
                    decorated.setUnderline((decorations & 1) != 0);
                    decorated.setOverline((decorations & 2) != 0);
                    decorated.setStrikeOut((decorations & 4) != 0);
                    require(render(decorated) == undecorated,
                            "serial glyphs must not inherit text decorations outside their "
                            "measured bounds");
                }
            }
        }
    }
}

bool textEditorOverlayHasVisiblePixels(SnowCanvasWidgetTextInteraction& interaction,
                                       const SnowCanvasDisplayCache& displayCache,
                                       const QFont& font, const QSize& size) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    interaction.renderEditorOverlay(painter, font, displayCache);
    painter.end();

    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                return true;
            }
        }
    }
    return false;
}

bool waitForTextEditorOverlayVisibility(SnowCanvasWidgetTextInteraction& interaction,
                                        const SnowCanvasDisplayCache& displayCache,
                                        const QFont& font, const QSize& size, bool expectedVisible,
                                        int timeoutMs) {
    QElapsedTimer elapsed;
    elapsed.start();
    do {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        if (textEditorOverlayHasVisiblePixels(interaction, displayCache, font, size) ==
            expectedVisible) {
            return true;
        }
        QThread::msleep(1);
    } while (elapsed.elapsed() < timeoutMs);
    return false;
}

bool textEditorOverlayRemainsVisible(SnowCanvasWidgetTextInteraction& interaction,
                                     const SnowCanvasDisplayCache& displayCache, const QFont& font,
                                     const QSize& size, int durationMs) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < durationMs) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        if (!textEditorOverlayHasVisiblePixels(interaction, displayCache, font, size)) {
            return false;
        }
        QThread::msleep(1);
    }
    return true;
}

void textEditorCaretBlinksResetsAndHonorsSystemFlashTime() {
    constexpr int kFlashTimeMs = 80;
    constexpr int kVisibilityTimeoutMs = 1000;
    const int originalFlashTimeMs = QApplication::cursorFlashTime();
    QApplication::setCursorFlashTime(kFlashTimeMs);

    ScopedRuntimeHandle runtime;
    require(snow_runtime_create(runtime.outParam()) == SNOW_OK,
            "runtime creation should succeed for text caret blink tests");
    SnowCanvasViewport viewport;
    require(viewport.create(runtime.get(), snow_canvas_viewport::defaultEngineConfig()),
            "viewport creation should succeed for text caret blink tests");

    const QSize surfaceSize(200, 160);
    require(snow_viewport_set_surface_size(runtime.get(), viewport.get(), surfaceSize.width(),
                                           surfaceSize.height()) == SNOW_OK,
            "text caret blink viewport should accept its surface size");
    SnowCanvasDisplayCache displayCache;
    require(displayCache.sync(runtime.get(), viewport.get()),
            "text caret blink test should synchronize the display cache");

    QWidget editorHost;
    editorHost.resize(surfaceSize);
    editorHost.show();
    QApplication::processEvents();

    SnowTextStyle style{};
    style.color = SnowColorRgba8{0x1e, 0x1e, 0x1e, 0xff};
    style.font_size = snow_canvas_text::defaultTextFontSize();
    style.opacity = 1.0;
    style.horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    style.vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;
    const SnowTextElementInfo info =
        snow_canvas_text::newTextInfoAt(QPointF(0.0, 0.0), editorHost.font(), style);

    SnowCanvasCursorController cursorController(editorHost);
    SnowCanvasWidgetTextInteraction interaction(editorHost, cursorController);
    require(interaction.beginForElement(
                info, displayCache, QPointF(surfaceSize.width() / 2.0, surfaceSize.height() / 2.0),
                &style, false),
            "text caret blink test should begin an empty text edit");
    require(textEditorOverlayHasVisiblePixels(interaction, displayCache, editorHost.font(),
                                              surfaceSize),
            "a newly activated text caret should start visible");
    require(waitForTextEditorOverlayVisibility(interaction, displayCache, editorHost.font(),
                                               surfaceSize, false, kVisibilityTimeoutMs),
            "an active custom-painted text caret should enter its hidden blink phase");

    const QRegion resetRegion = interaction.setCursorFromViewPosition(
        displayCache, editorHost.font(),
        QPointF(surfaceSize.width() / 2.0, surfaceSize.height() / 2.0), false);
    require(!resetRegion.isEmpty(),
            "placing the cursor at the same position should invalidate a hidden caret");
    require(textEditorOverlayHasVisiblePixels(interaction, displayCache, editorHost.font(),
                                              surfaceSize),
            "cursor interaction should immediately restart the visible blink phase");

    require(waitForTextEditorOverlayVisibility(interaction, displayCache, editorHost.font(),
                                               surfaceSize, false, kVisibilityTimeoutMs),
            "a restarted caret should continue blinking after its visible phase");
    QApplication::setCursorFlashTime(0);
    QApplication::processEvents();
    require(textEditorOverlayHasVisiblePixels(interaction, displayCache, editorHost.font(),
                                              surfaceSize),
            "disabling system cursor flashing should immediately reveal a hidden caret");
    require(textEditorOverlayRemainsVisible(interaction, displayCache, editorHost.font(),
                                            surfaceSize, kFlashTimeMs * 2),
            "a zero system cursor flash time should keep the caret steadily visible");

    const SnowCanvasWidgetTextInteraction::CancelResult cancelResult =
        interaction.cancel(runtime.get(), viewport.get(), displayCache);
    require(cancelResult.sessionEnded, "cancel should end the blinking text edit session");
    require(!textEditorOverlayHasVisiblePixels(interaction, displayCache, editorHost.font(),
                                               surfaceSize),
            "ending text editing should remove the caret overlay");

    QApplication::setCursorFlashTime(originalFlashTimeMs);
}

SnowOverlayDisplayItem overlayRect(SnowOverlayRectKind kind, double centerX, double centerY,
                                   double width, double height) {
    SnowOverlayDisplayItem item{};
    item.kind = SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT;
    item.rect_kind = kind;
    item.center_x = centerX;
    item.center_y = centerY;
    item.width = width;
    item.height = height;
    return item;
}

snow_canvas_render_geometry::ViewProjection testProjection() {
    return snow_canvas_render_geometry::ViewProjection{
        0.0, 0.0, 1.0, 200.0, 200.0,
    };
}

bool isTextSelectionControl(const SnowOverlayDisplayItem& item) {
    if (item.kind != SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT) {
        return false;
    }
    return item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_FRAME ||
           item.rect_kind == SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME ||
           item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE ||
           item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_ROTATION_HANDLE;
}

std::vector<SnowOverlayDisplayItem>
textSelectionControls(const SnowCanvasDisplayCache& displayCache) {
    std::vector<SnowOverlayDisplayItem> controls;
    for (std::uint32_t index = 0; index < displayCache.overlayItemCount(); ++index) {
        const SnowOverlayDisplayItem& item = displayCache.overlayItems()[index];
        if (isTextSelectionControl(item)) {
            controls.push_back(item);
        }
    }
    return controls;
}

bool sameColor(const SnowColorRgba8& left, const SnowColorRgba8& right) {
    return left.r == right.r && left.g == right.g && left.b == right.b && left.a == right.a;
}

void syncDisplayCacheForChangedViewport(SnowCanvasDisplayCache& displayCache, SnowRuntime runtime,
                                        const SnowCanvasViewport& viewport,
                                        SnowChangedViewportList changedViewports,
                                        const char* failureMessage) {
    std::uint64_t viewportId = 0;
    require(viewport.id(&viewportId), "changed viewport test should resolve its viewport id");
    const snow_canvas_changed_viewports::ViewportIds changedIds =
        snow_canvas_changed_viewports::idsFromList(changedViewports);
    for (std::uint64_t changedId : changedIds) {
        if (changedId == viewportId) {
            require(displayCache.sync(runtime, viewport.get()), failureMessage);
            return;
        }
    }
}

bool imageRegionContainsSelectionBlue(const QImage& image, const QRect& region) {
    const QRect clipped = region.intersected(image.rect());
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.blue() >= 224 && pixel.blue() - pixel.red() >= 40 &&
                pixel.blue() - pixel.green() >= 20 && pixel.alpha() > 0) {
                return true;
            }
        }
    }
    return false;
}

QImage renderCanvasWidget(SnowCanvasWidget& canvas) {
    QImage image(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    canvas.render(&painter);
    painter.end();
    return image;
}

void sendCanvasMouseEvent(SnowCanvasWidget& canvas, QEvent::Type type, const QPointF& position,
                          Qt::MouseButton button, Qt::MouseButtons buttons,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(type, position, position, position, button, buttons, modifiers);
    QApplication::sendEvent(&canvas, &event);
}

void beginTextDraftWithContent(SnowCanvasWidget& canvas) {
    require(canvas.setCanvasTool(SnowCanvasTool::Text),
            "text focus test should activate the text tool");
    canvas.setFocus(Qt::OtherFocusReason);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, QPointF(80.0, 80.0), Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, QPointF(80.0, 80.0), Qt::LeftButton,
                         Qt::NoButton);
    QKeyEvent insertEvent(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
    QApplication::sendEvent(&canvas, &insertEvent);
}

bool canvasReportsInputMethodEnabled(SnowCanvasWidget& canvas) {
    QInputMethodQueryEvent event(Qt::ImEnabled);
    QApplication::sendEvent(&canvas, &event);
    return event.value(Qt::ImEnabled).toBool();
}

void inputMethodEnablementTracksInlineTextEditing() {
    SnowCanvasWidget canvas;
    canvas.resize(320, 240);
    canvas.show();
    QApplication::processEvents();

    require(!canvas.testAttribute(Qt::WA_InputMethodEnabled),
            "an idle canvas must not advertise input-method support");
    require(!canvasReportsInputMethodEnabled(canvas),
            "an idle canvas must report input methods disabled");
    require(canvas.setCanvasTool(SnowCanvasTool::Text),
            "input-method lifecycle test should activate the text tool");
    require(!canvas.testAttribute(Qt::WA_InputMethodEnabled),
            "selecting the text tool must not enable input methods before editing");

    beginTextDraftWithContent(canvas);
    require(canvas.testAttribute(Qt::WA_InputMethodEnabled),
            "an active inline text draft must enable input methods");
    require(canvasReportsInputMethodEnabled(canvas),
            "an active inline text draft must report input methods enabled");
    require(canvas.cancelActiveTextEditing(),
            "input-method lifecycle test should cancel its first text draft");
    require(!canvas.testAttribute(Qt::WA_InputMethodEnabled),
            "canceling inline text editing must disable input methods");

    beginTextDraftWithContent(canvas);
    require(canvas.setCanvasTool(SnowCanvasTool::Select),
            "input-method lifecycle test should commit by changing tools");
    require(!canvas.testAttribute(Qt::WA_InputMethodEnabled),
            "committing inline text editing must disable input methods");
    require(!canvasReportsInputMethodEnabled(canvas),
            "a committed canvas must report input methods disabled");
}

void textEditorStylePopupInteractionPreservesDraftUntilItCloses() {
    QWidget host;
    auto* layout = new QHBoxLayout(&host);
    auto* canvas = new SnowCanvasWidget(&host);
    auto* unrelatedControl = new QLineEdit(&host);
    layout->addWidget(canvas);
    layout->addWidget(unrelatedControl);
    host.resize(400, 240);
    host.show();

    QWidget stylePopupSurface;
    stylePopupSurface.setWindowFlags(Qt::Tool);
    auto* stylePopupControl = new QLineEdit(&stylePopupSurface);
    stylePopupSurface.resize(160, 32);
    stylePopupSurface.show();
    QApplication::processEvents();

    beginTextDraftWithContent(*canvas);
    require(!canvas->canvasHistoryState().canUndo,
            "an active text draft should remain outside history before it is committed");

    canvas->beginTextStylePopupInteraction();
    stylePopupControl->setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    require(!canvas->canvasHistoryState().canUndo,
            "an explicit text-style popup interaction should keep the draft active");

    stylePopupSurface.hide();
    host.activateWindow();
    canvas->endTextStylePopupInteraction(&host);
    QApplication::processEvents();
    require(canvas->hasFocus(), "canvas should regain focus after the style popup closes");
    unrelatedControl->setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    require(canvas->canvasHistoryState().canUndo,
            "moving focus to an unrelated control should commit the active text draft");
}

void cancelingAnActiveTextDraftDoesNotCommitIt() {
    SnowCanvasWidget canvas;
    canvas.resize(320, 240);
    canvas.show();
    QApplication::processEvents();

    beginTextDraftWithContent(canvas);
    require(!canvas.canvasHistoryState().canUndo,
            "an active text draft should remain outside history before cancellation");
    require(canvas.cancelActiveTextEditing(),
            "canceling an active text draft should report a state change");
    require(canvas.setCanvasTool(SnowCanvasTool::Select),
            "switching tools after cancellation should remain supported");
    require(!canvas.canvasHistoryState().canUndo,
            "canceling an active text draft must not commit it to history");
}

SnowInputEvent pointerInput(SnowPointerEventType type, double x, double y, SnowPointerButton button,
                            std::uint8_t buttons) {
    SnowInputEvent event{};
    event.kind = SNOW_INPUT_EVENT_POINTER;
    event.pointer.pointer_id = 1;
    event.pointer.event_type = type;
    event.pointer.device = SNOW_POINTER_DEVICE_MOUSE;
    event.pointer.position_x = x;
    event.pointer.position_y = y;
    event.pointer.button = button;
    event.pointer.buttons = buttons;
    return event;
}

void selectToolDragRendersSelectionMarquee() {
    SnowCanvasRuntime runtime;
    require(runtime.isValid(), "selection marquee runtime should be valid");
    const SnowRuntime runtimeHandle = snow_canvas_runtime::Access::handle(runtime);

    SnowCanvasViewport viewport;
    require(viewport.create(runtimeHandle, snow_canvas_viewport::defaultEngineConfig()),
            "selection marquee viewport should be created");
    require(snow_viewport_set_surface_size(runtimeHandle, viewport.get(), 320, 240) == SNOW_OK,
            "selection marquee viewport should accept its surface size");
    ScopedChangedViewportList toolChange;
    require(snow_viewport_set_active_tool_ex(runtimeHandle, viewport.get(), SNOW_ACTIVE_TOOL_SELECT,
                                             toolChange.outParam()) == SNOW_OK,
            "selection marquee test should activate select tool");

    SnowInteractionOutput output{};
    SnowInputEvent press =
        pointerInput(SNOW_POINTER_EVENT_DOWN, 60.0, 70.0, SNOW_POINTER_BUTTON_PRIMARY, 0b0000'0001);
    ScopedChangedViewportList pressChange;
    require(snow_viewport_process_input_ex(runtimeHandle, viewport.get(), &press, &output,
                                           pressChange.outParam()) == SNOW_OK,
            "selection marquee press should reach the engine");

    SnowInputEvent move =
        pointerInput(SNOW_POINTER_EVENT_MOVE, 260.0, 190.0, SNOW_POINTER_BUTTON_NONE, 0b0000'0001);
    ScopedChangedViewportList moveChange;
    require(snow_viewport_process_input_ex(runtimeHandle, viewport.get(), &move, &output,
                                           moveChange.outParam()) == SNOW_OK,
            "selection marquee move should reach the engine");

    SnowCanvasDisplayCache displayCache;
    require(displayCache.sync(runtimeHandle, viewport.get()),
            "selection marquee overlay should synchronize to the display cache");

    const SnowOverlayDisplayItem* marquee = nullptr;
    for (std::uint32_t index = 0; index < displayCache.overlayItemCount(); ++index) {
        const SnowOverlayDisplayItem& item = displayCache.overlayItems()[index];
        if (item.kind == SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT &&
            item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_MARQUEE) {
            marquee = &item;
            break;
        }
    }
    require(marquee != nullptr, "select-tool drag should expose a selection marquee overlay");
    requireNear(marquee->width, 200.0, "selection marquee width");
    requireNear(marquee->height, 120.0, "selection marquee height");
    require(sameColor(marquee->fill, SnowColorRgba8{0x40, 0x96, 0xff, 0x33}),
            "selection marquee fill should match the reference blue at 20 percent opacity");
    require(sameColor(marquee->stroke, SnowColorRgba8{0x40, 0x96, 0xff, 0xff}),
            "selection marquee stroke should match the reference blue");
    requireNear(marquee->stroke_width, 1.0, "selection marquee stroke width");

    QImage image(QSize(320, 240), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderOverlayItems(
        painter, displayCache.overlayInfo(), displayCache.overlayItems(),
        displayCache.overlayItemCount(), QRegion(image.rect()));
    painter.end();

    const QColor fillPixel = image.pixelColor(160, 130);
    require(fillPixel.red() < 230 && fillPixel.blue() > fillPixel.red(),
            "selection marquee should paint its translucent fill");
    require(imageRegionContainsSelectionBlue(image, QRect(56, 66, 9, 9)),
            "selection marquee should paint its blue outline");
}

bool isElementSelected(SnowRuntime runtime, SnowViewport viewport, SnowElementId elementId) {
    std::uint8_t selected = 0;
    require(snow_viewport_is_element_selected(runtime, viewport, elementId, &selected) == SNOW_OK,
            "selection interaction test should query the selected element");
    return selected != 0;
}

void requireSameTextSelectionControls(const std::vector<SnowOverlayDisplayItem>& actual,
                                      const std::vector<SnowOverlayDisplayItem>& expected) {
    require(actual.size() == expected.size(),
            "text selection control count should match select tool");
    for (std::size_t index = 0; index < actual.size(); ++index) {
        const SnowOverlayDisplayItem& actualItem = actual[index];
        const SnowOverlayDisplayItem& expectedItem = expected[index];
        require(actualItem.kind == expectedItem.kind,
                "text selection control kind should match select tool");
        require(actualItem.rect_kind == expectedItem.rect_kind,
                "text selection rectangle kind should match select tool");
        requireNear(actualItem.center_x, expectedItem.center_x,
                    "text selection center x should match select tool");
        requireNear(actualItem.center_y, expectedItem.center_y,
                    "text selection center y should match select tool");
        requireNear(actualItem.width, expectedItem.width,
                    "text selection width should match select tool");
        requireNear(actualItem.height, expectedItem.height,
                    "text selection height should match select tool");
        requireNear(actualItem.rotation, expectedItem.rotation,
                    "text selection rotation should match select tool");
        require(sameColor(actualItem.fill, expectedItem.fill),
                "text selection fill should match select tool");
        require(sameColor(actualItem.stroke, expectedItem.stroke),
                "text selection stroke should match select tool");
        requireNear(actualItem.stroke_width, expectedItem.stroke_width,
                    "text selection stroke width should match select tool");
        require(actualItem.fill_style == expectedItem.fill_style,
                "text selection fill style should match select tool");
        requireNear(actualItem.corner_radii.top_left, expectedItem.corner_radii.top_left,
                    "text selection top-left radius should match select tool");
        requireNear(actualItem.corner_radii.top_right, expectedItem.corner_radii.top_right,
                    "text selection top-right radius should match select tool");
        requireNear(actualItem.corner_radii.bottom_right, expectedItem.corner_radii.bottom_right,
                    "text selection bottom-right radius should match select tool");
        requireNear(actualItem.corner_radii.bottom_left, expectedItem.corner_radii.bottom_left,
                    "text selection bottom-left radius should match select tool");
    }
}

void selectionHitTestingUsesMinimumHandleHitSize() {
    const SnowOverlayDisplayItem items[] = {
        overlayRect(SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE, 0.0, 0.0, 8.0, 8.0),
    };

    require(snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteractionItems(
                items, 1, testProjection(), QPointF(105.0, 100.0)),
            "selection handle hit testing should expand small handles");
    require(!snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteractionItems(
                items, 1, testProjection(), QPointF(107.0, 100.0)),
            "selection handle hit testing should not expand beyond minimum hit size");
}

void selectionHitTestingTreatsTextFramePaddingAsMoveRing() {
    const SnowOverlayDisplayItem items[] = {
        overlayRect(SNOW_OVERLAY_RECT_SELECTION_FRAME, 0.0, 0.0, 68.0, 48.0),
        overlayRect(SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME, 0.0, 0.0, 40.0, 20.0),
    };

    require(snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteractionItems(
                items, 2, testProjection(), QPointF(100.0, 78.0)),
            "text selection padded frame should hit in the move ring");
    require(!snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteractionItems(
                items, 2, testProjection(), QPointF(100.0, 100.0)),
            "text selection move ring should not consume the actual text frame");
}

void selectionHitTestingDistinguishesMoveFromHandles() {
    using namespace snow_canvas_widget_selection_hit_testing;
    const SnowOverlayDisplayItem items[] = {
        overlayRect(SNOW_OVERLAY_RECT_SELECTION_FRAME, 0.0, 0.0, 68.0, 48.0),
        overlayRect(SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME, 0.0, 0.0, 40.0, 20.0),
        overlayRect(SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE, 0.0, -24.0, 8.0, 8.0),
    };
    require(selectionInteractionAtItems(items, 3, testProjection(), QPointF(100.0, 78.0)) ==
                SelectionInteractionTarget::Handle,
            "a handle overlapping the move ring must retain handle priority");
    require(selectionInteractionAtItems(items, 3, testProjection(), QPointF(110.0, 78.0)) ==
                SelectionInteractionTarget::Move,
            "padding away from handles must be classified as selection movement");
    require(selectionInteractionAtItems(items, 3, testProjection(), QPointF(110.0, 76.0)) ==
                SelectionInteractionTarget::Handle,
            "the outer frame edge must retain its resize behavior");
    require(selectionInteractionAtItems(items, 3, testProjection(), QPointF(100.0, 100.0)) ==
                SelectionInteractionTarget::None,
            "text interior must remain available to the editor");
}

void textEditorActivationPreservesSelectToolSelectionBox() {
    ScopedRuntimeHandle runtime;
    require(snow_runtime_create(runtime.outParam()) == SNOW_OK,
            "runtime creation should succeed for selection box consistency");

    SnowCanvasViewport viewport;
    const SnowEngineConfig config = snow_canvas_viewport::defaultEngineConfig();
    require(viewport.create(runtime.get(), config),
            "viewport creation should succeed for selection box consistency");
    require(snow_viewport_set_surface_size(runtime.get(), viewport.get(), 600, 400) == SNOW_OK,
            "selection box consistency viewport should accept its surface size");

    const QByteArray text = QByteArrayLiteral("selection reference");
    require(snow_viewport_create_text(runtime.get(), viewport.get(), 0.0, 0.0, text.constData(),
                                      static_cast<std::uint32_t>(text.size()), 260.0,
                                      84.0) == SNOW_OK,
            "selection box consistency test should create a text element");
    ScopedChangedViewportList selectToolChange;
    require(snow_viewport_set_active_tool_ex(runtime.get(), viewport.get(), SNOW_ACTIVE_TOOL_SELECT,
                                             selectToolChange.outParam()) == SNOW_OK,
            "selection box consistency test should activate the select tool");

    const std::optional<SnowTextElementInfo> target =
        snow_canvas_text_edit_target::resolveTextEditTarget(
            runtime.get(), viewport.get(), QPointF(0.0, 0.0), QFont(), SnowTextStyle{}, false);
    const SnowTextElementInfo& targetValue =
        requireValue(target, "selection box consistency test should resolve the text element");
    require(
        snow_canvas_commands::selectElement(runtime.get(), viewport.get(), targetValue.id).success,
        "selection box consistency test should select the text element");

    SnowCanvasDisplayCache displayCache;
    require(displayCache.sync(runtime.get(), viewport.get()),
            "selection box consistency test should synchronize the select-tool frame");
    const std::vector<SnowOverlayDisplayItem> selectControls = textSelectionControls(displayCache);
    require(selectControls.size() == 7, "select tool should render all text selection controls");

    ScopedChangedViewportList textToolChange;
    require(snow_viewport_set_active_tool_ex(runtime.get(), viewport.get(), SNOW_ACTIVE_TOOL_TEXT,
                                             textToolChange.outParam()) == SNOW_OK,
            "selection box consistency test should activate the text tool");
    require(displayCache.sync(runtime.get(), viewport.get()),
            "selection box consistency test should synchronize the text tool");

    QWidget editorHost;
    SnowCanvasCursorController cursorController(editorHost);
    SnowCanvasWidgetTextInteraction interaction(editorHost, cursorController);
    const SnowCanvasWidgetTextInteraction::BeginResult beginResult = interaction.beginAt(
        runtime.get(), viewport.get(), displayCache, QPointF(300.0, 200.0), SnowTextStyle{}, false);
    require(beginResult.started, "selection box consistency test should activate text editing");
    syncDisplayCacheForChangedViewport(
        displayCache, runtime.get(), viewport, beginResult.firstChangedViewports.get(),
        "selection box consistency test should synchronize the selection mutation");
    syncDisplayCacheForChangedViewport(
        displayCache, runtime.get(), viewport, beginResult.secondChangedViewports.get(),
        "selection box consistency test should synchronize the draft mutation");
    const std::vector<SnowOverlayDisplayItem> editingControls = textSelectionControls(displayCache);
    requireSameTextSelectionControls(editingControls, selectControls);

    const snow_canvas_render_geometry::ViewProjection projection =
        snow_canvas_render_geometry::overlayProjection(displayCache.overlayInfo());
    const SnowOverlayDisplayItem* selectionFrame = nullptr;
    const SnowOverlayDisplayItem* textActualFrame = nullptr;
    for (const SnowOverlayDisplayItem& control : editingControls) {
        if (control.rect_kind == SNOW_OVERLAY_RECT_SELECTION_FRAME) {
            selectionFrame = &control;
        } else if (control.rect_kind == SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME) {
            textActualFrame = &control;
        }
        if (control.rect_kind == SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE ||
            control.rect_kind == SNOW_OVERLAY_RECT_SELECTION_ROTATION_HANDLE) {
            require(snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                        displayCache, snow_canvas_render_geometry::canvasToView(
                                          projection, control.center_x, control.center_y)),
                    "all canonical text selection handles should be interactive while editing");
        }
    }
    require(selectionFrame != nullptr && textActualFrame != nullptr,
            "text editing should expose both canonical selection frames");
    const QPointF frameCenter(selectionFrame->center_x, selectionFrame->center_y);
    require(interaction.hasSelectionInteraction(),
            "an existing text draft must retain selection interaction routing");
    const QPointF frameEdgeCanvas = snow_canvas_render_geometry::rotatePoint(
        QPointF(selectionFrame->center_x - selectionFrame->width / 2.0, selectionFrame->center_y),
        frameCenter, selectionFrame->rotation);
    require(snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                displayCache, snow_canvas_render_geometry::canvasToView(
                                  projection, frameEdgeCanvas.x(), frameEdgeCanvas.y())),
            "the canonical text selection frame edge should be interactive while editing");
    const QPointF moveRingCanvas = snow_canvas_render_geometry::rotatePoint(
        QPointF(selectionFrame->center_x - (selectionFrame->width + textActualFrame->width) / 4.0,
                selectionFrame->center_y),
        frameCenter, selectionFrame->rotation);
    require(snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                displayCache, snow_canvas_render_geometry::canvasToView(
                                  projection, moveRingCanvas.x(), moveRingCanvas.y())),
            "the canonical text padding move ring should be interactive while editing");
    require(!snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                displayCache,
                snow_canvas_render_geometry::canvasToView(projection, textActualFrame->center_x,
                                                          textActualFrame->center_y)),
            "the text interior should remain available for caret placement while editing");
}

void blankCanvasPressWithSelectedTextBeginsNewDraft() {
    SnowCanvasRuntime runtime;
    require(runtime.isValid(), "blank-canvas deselect test should create a runtime");
    SnowRuntime runtimeHandle = snow_canvas_runtime::Access::handle(runtime);

    SnowCanvasViewport inspectionViewport;
    const SnowEngineConfig config = snow_canvas_viewport::defaultEngineConfig();
    require(inspectionViewport.create(runtimeHandle, config),
            "blank-canvas deselect test should create a viewport");
    require(snow_viewport_set_surface_size(runtimeHandle, inspectionViewport.get(), 600, 400) ==
                SNOW_OK,
            "blank-canvas deselect test should set the surface size");

    const QByteArray text = QByteArrayLiteral("previous text");
    require(snow_viewport_create_text(runtimeHandle, inspectionViewport.get(), 0.0, 0.0,
                                      text.constData(), static_cast<std::uint32_t>(text.size()),
                                      160.0, 50.0) == SNOW_OK,
            "blank-canvas deselect test should create the previous text");
    SnowElementId textId{};
    std::uint8_t hit = 0;
    require(snow_viewport_hit_text(runtimeHandle, inspectionViewport.get(), 0.0, 0.0, &textId,
                                   &hit) == SNOW_OK &&
                hit != 0,
            "blank-canvas deselect test should resolve the previous text");

    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 400);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "blank-canvas deselect test should configure the camera");
    require(canvas.setCanvasTool(SnowCanvasTool::Text),
            "blank-canvas deselect test should activate the text tool");
    require(snow_canvas_commands::selectElement(runtimeHandle, inspectionViewport.get(), textId)
                .success,
            "blank-canvas deselect test should select the previous text");
    require(isElementSelected(runtimeHandle, inspectionViewport.get(), textId),
            "previous text should start selected");

    const QPointF blank(500.0, 300.0);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, blank, Qt::LeftButton, Qt::LeftButton);
    require(!isElementSelected(runtimeHandle, inspectionViewport.get(), textId),
            "the first blank press should deselect the previously selected text");
    require(canvas.hasActiveTextEditing(), "the same press should open the new text editor");
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, blank, Qt::LeftButton, Qt::NoButton);
    SnowTextElementInfo draftInfo{};
    SnowTextStyle draftStyle{};
    std::uint8_t activeDraft = 0;
    require(snow_viewport_get_active_text_draft_presentation(
                runtimeHandle, inspectionViewport.get(), &draftInfo, &draftStyle, &activeDraft) ==
                    SNOW_OK &&
                activeDraft != 0,
            "the new draft should stay active after release");
}

void textFontWheelPreservesMixedSelectionStyles() {
    SnowCanvasRuntime runtime;
    const SnowRuntime handle = snow_canvas_runtime::Access::handle(runtime);
    SnowCanvasViewport inspection;
    require(inspection.create(handle, snow_canvas_viewport::defaultEngineConfig()),
            "font wheel inspection viewport should be created");
    require(snow_viewport_set_surface_size(handle, inspection.get(), 600, 400) == SNOW_OK,
            "font wheel inspection viewport should include both text elements");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 400);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "font wheel camera should be configured");

    SnowCanvasTextStyle styles[2];
    styles[0].fontSize = 24.0;
    styles[0].fontFamily = QStringLiteral("Arial");
    styles[0].color = QColor(180, 20, 30);
    styles[0].strokeWidth = 2.0;
    styles[1] = styles[0];
    styles[1].fontSize = 36.0;
    styles[1].fontFamily = QStringLiteral("Times New Roman");
    styles[1].color = QColor(20, 30, 180);
    styles[1].strokeWidth = 5.0;
    styles[1].opacity = 0.6;
    SnowElementId ids[2]{};
    for (int i = 0; i < 2; ++i) {
        SnowTextCommitDraft draft{};
        draft.auto_resize = static_cast<std::uint8_t>(i == 0);
        draft.center_x = i == 0 ? -120.0 : 120.0;
        draft.text_utf8 = "mixed fonts";
        draft.text_utf8_len = 11;
        draft.measured_layout = SnowTextLayoutSize{100.0, 50.0, 95.0, 50.0};
        draft.style = snow_canvas_types::toEngineTextStyle(styles[i]);
        ScopedChangedViewportList changed;
        require(snow_viewport_commit_text_draft_payload_ex(handle, inspection.get(), &draft,
                                                           changed.outParam()) == SNOW_OK,
                "font wheel fixture should create differently styled text");
        std::uint8_t hit = 0;
        require(snow_viewport_hit_text(handle, inspection.get(), draft.center_x, 0.0, &ids[i],
                                       &hit) == SNOW_OK &&
                    hit != 0,
                "font wheel fixture should resolve each text");
    }
    require(canvas.setCanvasTool(SnowCanvasTool::Select), "font wheel fixture should select text");
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, QPointF(20, 20), Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseMove, QPointF(580, 380), Qt::NoButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, QPointF(580, 380), Qt::LeftButton,
                         Qt::NoButton);
    std::uint32_t count = 0;
    require(snow_viewport_selected_text_count(handle, inspection.get(), &count) == SNOW_OK &&
                count == 2,
            "font wheel should start with both texts selected");
    const double nextSize = canvas.canvasStyleToolbarState().textStyle.fontSize + 1.0;
    int committed = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::styleEditCommitted, &canvas,
                     [&](const SnowCanvasStyleEdit& edit) {
                         const auto* patch = std::get_if<SnowCanvasTextEdit>(&edit);
                         require(patch != nullptr &&
                                     patch->properties == SnowCanvasTextStyleMixedFontSize,
                                 "font stepping publishes only the explicitly changed property");
                         ++committed;
                     });
    require(canvas.stepFontSize(1), "font wheel should update the selected text");
    require(committed == 1, "font step publishes one successful user commit");

    const auto verify = [&](bool stepped) {
        for (int i = 0; i < 2; ++i) {
            require(snow_canvas_commands::selectElement(handle, inspection.get(), ids[i]).success,
                    "font wheel result should be inspectable");
            SnowStyleToolbarState state{};
            require(snow_viewport_get_style_toolbar_state(handle, inspection.get(), &state) ==
                        SNOW_OK,
                    "font wheel result should expose its style");
            SnowCanvasTextStyle expected = styles[i];
            if (stepped) {
                expected.fontSize = nextSize;
            }
            require(snow_canvas_state::textStylesEqual(
                        state.text_style, snow_canvas_types::toEngineTextStyle(expected)),
                    "font wheel must change only font size, preserving each selected text style");
            SnowTextElementInfo info{};
            require(snow_runtime_get_text_element(handle, ids[i], &info) == SNOW_OK,
                    "font wheel should preserve each text element");
            require(info.auto_resize == static_cast<std::uint8_t>(i == 0),
                    "font wheel should preserve the text sizing mode");
            if (!stepped || i == 1) {
                requireNear(info.width, 100.0, "font wheel should preserve fixed text width");
            }
            if (!stepped) {
                requireNear(info.height, 50.0, "undo should restore the exact text geometry");
            }
        }
    };
    verify(true);
    require(canvas.undo(), "font wheel change should be undoable");
    verify(false);
    require(canvas.redo(), "font wheel change should be redoable");
    verify(true);

    SnowTextElementInfo info{};
    require(snow_runtime_get_text_element(handle, ids[1], &info) == SNOW_OK,
            "draft patch fixture should read the resized text");
    SnowCanvasDisplayCache cache;
    SnowCanvasCursorController cursor(canvas);
    SnowCanvasWidgetTextInteraction interaction(canvas, cursor);
    require(cache.sync(handle, inspection.get()), "draft patch fixture should refresh its cache");
    SnowCanvasTextStyle current = styles[1];
    current.fontSize = nextSize;
    SnowTextStyle currentStyle = snow_canvas_types::toEngineTextStyle(current);
    require(interaction.beginForElement(info, cache, QPointF(420, 200), &currentStyle, false),
            "draft patch fixture should begin editing existing text");
    require(snow_canvas_state::textStylesEqual(interaction.currentTextStyle(), currentStyle),
            "draft patch fixture should load the complete current text style");
    SnowTextStyle staleStyle = snow_canvas_types::toEngineTextStyle(styles[0]);
    staleStyle.stroke_width = 9.0;
    require(interaction
                .applyTextStyle(handle, inspection.get(), cache, staleStyle,
                                SNOW_TEXT_STYLE_MIXED_STROKE_WIDTH)
                .success,
            "draft patch should accept a stroke width edit from stale style data");
    currentStyle.stroke_width = 9.0;
    require(snow_canvas_state::textStylesEqual(interaction.currentTextStyle(), currentStyle),
            "the interaction layer must preserve unrequested draft properties itself");
    requireNear(interaction.previewItem()->width, info.width,
                "cosmetic draft edits should preserve text width");
    requireNear(interaction.previewItem()->height, info.height,
                "cosmetic draft edits should preserve text height");
    const auto emptyPatch =
        interaction.applyTextStyle(handle, inspection.get(), cache, staleStyle, 0);
    require(emptyPatch.success && !emptyPatch.toolbarStateChanged,
            "an empty draft patch should be a no-op");
    require(!interaction
                 .applyTextStyle(handle, inspection.get(), cache, staleStyle,
                                 SNOW_TEXT_STYLE_ALL_PROPERTIES | (1u << 31))
                 .success,
            "draft patches should reject unknown properties");
    require(snow_canvas_state::textStylesEqual(interaction.currentTextStyle(), currentStyle),
            "empty and invalid patches must leave the draft unchanged");
}

void textToolInitialSelectionFrameRendersAndResizesThroughWidgetEvents(
    bool exportWhileDragging = false) {
    SnowCanvasRuntime runtime;
    require(runtime.isValid(), "widget selection interaction runtime should be valid");
    SnowRuntime runtimeHandle = snow_canvas_runtime::Access::handle(runtime);

    SnowCanvasViewport inspectionViewport;
    const SnowEngineConfig config = snow_canvas_viewport::defaultEngineConfig();
    require(inspectionViewport.create(runtimeHandle, config),
            "widget selection interaction viewport should be created");
    require(snow_viewport_set_surface_size(runtimeHandle, inspectionViewport.get(), 600, 400) ==
                SNOW_OK,
            "widget selection interaction viewport should accept its surface size");

    const QByteArray text = QByteArrayLiteral("interactive selection");
    require(snow_viewport_create_text(runtimeHandle, inspectionViewport.get(), 0.0, 0.0,
                                      text.constData(), static_cast<std::uint32_t>(text.size()),
                                      220.0, 64.0) == SNOW_OK,
            "widget selection interaction test should create text");
    const std::optional<SnowTextElementInfo> target =
        snow_canvas_text_edit_target::resolveTextEditTarget(runtimeHandle, inspectionViewport.get(),
                                                            QPointF(0.0, 0.0), QFont(),
                                                            SnowTextStyle{}, false);
    const SnowElementId targetId =
        requireValue(target, "widget selection interaction test should resolve its text").id;

    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 400);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "widget selection interaction camera should be configured");
    require(canvas.setCanvasTool(SnowCanvasTool::Text),
            "widget selection interaction test should activate the text tool");

    const QPointF textCenter(300.0, 200.0);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, textCenter, Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, textCenter, Qt::LeftButton,
                         Qt::NoButton);
    QApplication::processEvents();
    require(isElementSelected(runtimeHandle, inspectionViewport.get(), targetId),
            "the first text-tool click should select the text before any content change");

    SnowCanvasTextStyle toolbarStyle = canvas.canvasStyleToolbarState().textStyle;
    toolbarStyle.stroke = QColor(30, 90, 150);
    require(canvas.setCanvasTextStyle(toolbarStyle),
            "the selected text should accept a non-empty stroke color");
    toolbarStyle = canvas.canvasStyleToolbarState().textStyle;
    const SnowCanvasTextStyle staleStyle = toolbarStyle;
    QObject::connect(
        &canvas, &SnowCanvasWidget::styleToolbarStateChanged, &canvas,
        [&canvas, &toolbarStyle]() { toolbarStyle = canvas.canvasStyleToolbarState().textStyle; });

    SnowCanvasDisplayCache inspectionCache;
    require(inspectionCache.sync(runtimeHandle, inspectionViewport.get()),
            "widget selection interaction test should inspect the canonical engine overlay");
    const std::vector<SnowOverlayDisplayItem> controls = textSelectionControls(inspectionCache);
    require(controls.size() == 7, "text editing should expose all canonical selection controls");

    const SnowOverlayDisplayItem* resizeHandle = nullptr;
    for (const SnowOverlayDisplayItem& control : controls) {
        if (control.rect_kind == SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE) {
            resizeHandle = &control;
            break;
        }
    }
    require(resizeHandle != nullptr, "text editing should expose a resize handle");
    const QPointF resizeHandlePosition = snow_canvas_render_geometry::canvasToView(
        snow_canvas_render_geometry::overlayProjection(inspectionCache.overlayInfo()),
        resizeHandle->center_x, resizeHandle->center_y);
    const QRect handlePaintRegion(static_cast<int>(std::floor(resizeHandlePosition.x())) - 6,
                                  static_cast<int>(std::floor(resizeHandlePosition.y())) - 6, 13,
                                  13);
    require(imageRegionContainsSelectionBlue(renderCanvasWidget(canvas), handlePaintRegion),
            "the initial text-tool selection resize handle should be rendered by the widget");

    SnowTextElementInfo beforeResize{};
    SnowTextStyle beforeStyle{};
    std::uint8_t activeDraft = 0;
    require(snow_viewport_get_active_text_draft_presentation(
                runtimeHandle, inspectionViewport.get(), &beforeResize, &beforeStyle,
                &activeDraft) == SNOW_OK &&
                activeDraft != 0,
            "widget selection interaction test should expose the active text draft");

    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, resizeHandlePosition, Qt::LeftButton,
                         Qt::LeftButton);
    require(isElementSelected(runtimeHandle, inspectionViewport.get(), targetId),
            "pressing an editing-mode resize handle should not deselect the text");
    const QPointF resizedPosition = resizeHandlePosition - QPointF(24.0, 16.0);
    sendCanvasMouseEvent(canvas, QEvent::MouseMove, resizedPosition, Qt::NoButton, Qt::LeftButton);
    if (exportWhileDragging) {
        require(runtime.prepareForImageExport(), "export should finish the active resize");
        SnowTextElementInfo committed{};
        require(snow_runtime_get_text_element(runtimeHandle, targetId, &committed) == SNOW_OK &&
                    committed.width != beforeResize.width,
                "the exported document should contain the displayed handle position");
        const auto checkpoint = runtime.documentCheckpoint();
        sendCanvasMouseEvent(canvas, QEvent::MouseMove, resizedPosition - QPointF(10, 10),
                             Qt::NoButton, Qt::LeftButton);
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, resizedPosition - QPointF(10, 10),
                             Qt::LeftButton, Qt::NoButton);
        require(runtime.documentCheckpoint() == checkpoint,
                "the physical release cannot commit a second resize");
        require(canvas.undo() &&
                    snow_runtime_get_text_element(runtimeHandle, targetId, &committed) == SNOW_OK,
                "undo should restore the size before the exported gesture");
        requireNear(committed.width, beforeResize.width, "the exported resize is one undo step");
        return;
    }
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, resizedPosition, Qt::LeftButton,
                         Qt::NoButton);
    QApplication::processEvents();

    SnowTextElementInfo afterResize{};
    SnowTextStyle afterStyle{};
    activeDraft = 0;
    require(snow_viewport_get_active_text_draft_presentation(
                runtimeHandle, inspectionViewport.get(), &afterResize, &afterStyle, &activeDraft) ==
                    SNOW_OK &&
                activeDraft != 0,
            "resizing should keep the text draft active");
    require(std::abs(afterResize.width - beforeResize.width) > 0.0001 ||
                std::abs(afterResize.height - beforeResize.height) > 0.0001 ||
                std::abs(afterResize.center_x - beforeResize.center_x) > 0.0001 ||
                std::abs(afterResize.center_y - beforeResize.center_y) > 0.0001,
            "dragging the editing-mode resize handle should transform the active text draft");
    require(std::abs(afterStyle.font_size - beforeStyle.font_size) > 0.0001,
            "the selection handle should resize the draft font");
    requireNear(toolbarStyle.fontSize, afterStyle.font_size,
                "the toolbar should receive the resized draft font size");

    SnowCanvasTextStyle strokeWidthPatch = staleStyle;
    strokeWidthPatch.strokeWidth += 2.0;
    require(canvas.setCanvasTextStyle(strokeWidthPatch, SnowCanvasTextStyleMixedStrokeWidth),
            "the Style Editor should update the selected text stroke width");
    SnowTextElementInfo afterStrokeWidth{};
    SnowTextStyle strokeStyle{};
    activeDraft = 0;
    require(snow_viewport_get_active_text_draft_presentation(
                runtimeHandle, inspectionViewport.get(), &afterStrokeWidth, &strokeStyle,
                &activeDraft) == SNOW_OK &&
                activeDraft != 0,
            "the stroke width edit should keep the text draft active");
    requireNear(afterStrokeWidth.width, afterResize.width,
                "stroke width should preserve the resized text width");
    requireNear(afterStrokeWidth.height, afterResize.height,
                "stroke width should preserve the resized text height");
    requireNear(strokeStyle.font_size, afterStyle.font_size,
                "stroke width should preserve the resized font size");
    requireNear(strokeStyle.stroke_width, strokeWidthPatch.strokeWidth,
                "the draft should receive the requested stroke width");
    require(afterResize.content_width > 0.0 && afterResize.content_height > 0.0,
            "the engine resize presentation must carry its measured content bounds");
    require(canvas.resetEditingState(), "commit the resized draft through the widget");
    SnowTextElementInfo committed{};
    require(snow_runtime_get_text_element(runtimeHandle, targetId, &committed) == SNOW_OK,
            "inspect committed resized text");
    requireNear(committed.content_width, afterResize.content_width,
                "widget commit must preserve the engine's resized content width");
    requireNear(committed.content_height, afterResize.content_height,
                "widget commit must preserve the engine's resized content height");
}

void imageExportFinishesTextInputAndOutlinePreview() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(480, 320);
    canvas.show();
    QApplication::processEvents();
    auto creation = canvas.canvasStyleToolbarState().textStyle;
    creation.stroke = QColor(40, 70, 160);
    creation.strokeWidth = 5;
    require(canvas.setCanvasTextStyle(creation), "configure the draft outline");
    beginTextDraftWithContent(canvas);
    QInputMethodEvent commit;
    const QString accepted = QStringLiteral("中文输入");
    commit.setCommitString(accepted);
    QApplication::sendEvent(&canvas, &commit);
    QInputMethodEvent preedit(QStringLiteral("pinyin"), {});
    QApplication::sendEvent(&canvas, &preedit);
    using snow_canvas_text_render::PaintCache;
    renderCanvasWidget(canvas);
    const auto editing = PaintCache::viewportStatistics(canvas);
    require(editing.previewTiles > 0, "IME composition updates the live preview");
    QElapsedTimer elapsed;
    elapsed.start();
    while (PaintCache::viewportStatistics(canvas).outlineTiles == editing.outlineTiles &&
           elapsed.elapsed() < 4000) {
        QApplication::processEvents(QEventLoop::AllEvents, 25);
        QThread::msleep(2);
    }
    require(PaintCache::viewportStatistics(canvas).outlineTiles > editing.outlineTiles,
            "a pause refines the current draft while the editor is still active");
    const auto before = runtime.documentCheckpoint();
    const auto snapshot = canvas.renderContentToImage(QSize(960, 640));
    require(!snapshot.isNull() && before == runtime.documentCheckpoint() &&
                !before.contains(accepted.toUtf8()),
            "a content snapshot is full size and leaves the draft open");
    require(runtime.prepareForImageExport(), "export should request an input-method commit");
    const auto checkpoint = runtime.documentCheckpoint();
    require(checkpoint.contains(accepted.toUtf8()) && !checkpoint.contains("pinyin"),
            "export uses the text accepted by the input method");
    const auto scene = runtime.serializeDocumentSnapshot();
    SnowCanvasRuntime exported;
    require(exported.restoreDocumentSession(scene),
            "the frozen export should restore independently");
    const QRectF world(-240, -160, 480, 320);
    const QSize target(960, 640);
    const auto image = exported.renderToImage(world, target, {});
    require(image.size() == target && image == runtime.renderToImage(world, target, {}),
            "snapshot and live export should render the same committed text at target resolution");

    // Select the existing text in the same way as the style toolbar.
    require(canvas.setCanvasTool(SnowCanvasTool::Select), "select committed text");
    const QPointF center(87, 85);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, center, Qt::LeftButton, Qt::NoButton);
    auto style = canvas.canvasStyleToolbarState().textStyle;
    require(canvas.canvasStyleToolbarState().source == SnowCanvasStyleToolbarSource::SelectedText,
            "style preview targets the committed text");
    SnowCanvasWidget peer(runtime);
    peer.resize(canvas.size());
    renderCanvasWidget(peer);
    style.strokeWidth = 9;
    style.stroke = QColor(218, 63, 30);
    const SnowCanvasTextEdit edit{style, SnowCanvasTextStyleMixedStrokeWidth |
                                             SnowCanvasTextStyleMixedStroke};
    int finished = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::textStylePreviewFinishedForExport, &canvas,
                     [&] { ++finished; });
    require(canvas.previewStyleEdit(edit), "preview an outline before a document change");
    const auto unrelated = runtime.applyAnnotationTransaction(
        R"({"version":1,"operations":[{"type":"rectangle","bounds":[10,10,50,40]}]})");
    require(!unrelated.isEmpty(), "add an unrelated annotation during the preview");
    require(canvas.canvasStyleToolbarState().source == SnowCanvasStyleToolbarSource::SelectedText,
            "the text remains selected");
    const auto original = runtime.documentCheckpoint();
    require(runtime.prepareForImageExport() && finished == 1 &&
                runtime.documentCheckpoint() == original,
            "export finishes the stale gesture and preserves the committed document");
    require(runtime.prepareForImageExport() && finished == 1,
            "export finishes each preview only once");

    require(canvas.previewStyleEdit(edit), "preview the outline slider");
    renderCanvasWidget(peer);
    require(PaintCache::viewportStatistics(peer).previewTiles > 0,
            "a second viewport uses the shared slider preview");
    const auto preview = canvas.renderContentToImage(target);
    require(runtime.prepareForImageExport() && finished == 2,
            "export should consume the displayed outline once");
    require(canvas.renderContentToImage(target) == preview &&
                runtime.documentCheckpoint() != original,
            "the export should retain the exact width and color shown in the live draft");
    require(runtime.prepareForImageExport() && finished == 2 && canvas.undo() &&
                runtime.documentCheckpoint() == original,
            "one undo restores the style before the exported slider gesture");
}

void textEditorDoesNotSynthesizeSelectionControlsWithoutEngineOverlay() {
    ScopedRuntimeHandle runtime;
    require(snow_runtime_create(runtime.outParam()) == SNOW_OK,
            "runtime creation should succeed for canonical text selection controls");

    SnowCanvasViewport viewport;
    const SnowEngineConfig config = snow_canvas_viewport::defaultEngineConfig();
    require(viewport.create(runtime.get(), config),
            "viewport creation should succeed for canonical text selection controls");
    require(snow_viewport_set_surface_size(runtime.get(), viewport.get(), 200, 200) == SNOW_OK,
            "canonical text selection viewport should accept its surface size");

    const QByteArray text = QByteArrayLiteral("selected");
    require(snow_viewport_create_text(runtime.get(), viewport.get(), 0.0, 0.0, text.constData(),
                                      static_cast<std::uint32_t>(text.size()), 40.0,
                                      20.0) == SNOW_OK,
            "canonical text selection test should create a text element");
    ScopedChangedViewportList textToolChange;
    require(snow_viewport_set_active_tool_ex(runtime.get(), viewport.get(), SNOW_ACTIVE_TOOL_TEXT,
                                             textToolChange.outParam()) == SNOW_OK,
            "canonical text selection test should activate the text tool");

    SnowCanvasDisplayCache displayCache;
    require(displayCache.sync(runtime.get(), viewport.get()),
            "canonical text selection test should synchronize the display cache");
    bool hasEngineTextSelectionFrame = false;
    for (std::uint32_t index = 0; index < displayCache.overlayItemCount(); ++index) {
        const SnowOverlayDisplayItem& item = displayCache.overlayItems()[index];
        hasEngineTextSelectionFrame =
            hasEngineTextSelectionFrame || (item.kind == SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT &&
                                            item.rect_kind == SNOW_OVERLAY_RECT_TEXT_ACTUAL_FRAME);
    }
    require(!hasEngineTextSelectionFrame,
            "canonical text selection test requires a cache without an engine selection frame");

    const std::optional<SnowTextElementInfo> target =
        snow_canvas_text_edit_target::resolveTextEditTarget(
            runtime.get(), viewport.get(), QPointF(0.0, 0.0), QFont(), SnowTextStyle{}, false);
    require(target.has_value(), "canonical text selection test should resolve the created text");

    QWidget editorHost;
    SnowCanvasCursorController cursorController(editorHost);
    SnowCanvasWidgetTextInteraction interaction(editorHost, cursorController);
    require(
        interaction.beginForElement(*target, displayCache, QPointF(100.0, 100.0), nullptr, false),
        "canonical text selection test should begin an existing text edit");
    require(!snow_canvas_widget_selection_hit_testing::pointerHitsSelectionInteraction(
                displayCache, QPointF(66.0, 76.0)),
            "text editing should not hit-test controls absent from the engine overlay");

    QImage image(QSize(200, 200), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    interaction.renderEditorOverlay(painter, QFont(), displayCache);
    painter.end();

    require(!imageRegionContainsSelectionBlue(image, image.rect()),
            "text editing should not paint selection controls absent from the engine overlay");
}

int renderedOverlayFillPixelCount(SnowFillStyle fillStyle, double strokeWidth = 0.0) {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowOverlayDisplayItem item{};
    item.kind = SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT;
    item.rect_kind = SNOW_OVERLAY_RECT_SELECTION_CANDIDATE_FRAME;
    item.width = 80.0;
    item.height = 60.0;
    item.fill = SnowColorRgba8{255, 0, 0, 255};
    item.fill_style = fillStyle;
    item.stroke_width = strokeWidth;

    OverlayDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderOverlayItems(painter, displayInfo, &item, 1, QRegion(image.rect()));
    painter.end();

    int filledPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++filledPixels;
            }
        }
    }
    return filledPixels;
}

int renderedSceneRectangleFillPixelCount(const SnowCornerRadii& cornerRadii) {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowSceneDisplayItem borrowed{};
    borrowed.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    borrowed.width = 80.0;
    borrowed.height = 60.0;
    borrowed.fill = SnowColorRgba8{255, 0, 0, 255};
    borrowed.fill_style = SNOW_FILL_STYLE_LINE;
    borrowed.corner_radii = cornerRadii;
    borrowed.opacity = 1.0;
    SnowCanvasSceneItem item(borrowed);

    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, &item, 1, QRegion(image.rect())});
    painter.end();

    int filledPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++filledPixels;
            }
        }
    }
    return filledPixels;
}

int renderedTextBackgroundPixelCount(SnowFillStyle fillStyle, double fontSize) {
    QImage image(QSize(160, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowCanvasSceneItem item;
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.width = 120.0;
    item.height = 80.0;
    item.fill = SnowColorRgba8{255, 0, 0, 255};
    item.fill_style = fillStyle;
    item.font_size = fontSize;
    item.opacity = 1.0;
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;
    item.setTextUtf8(QByteArrayLiteral("Texture"));

    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, &item, 1, QRegion(image.rect())});
    painter.end();

    int filledPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++filledPixels;
            }
        }
    }
    return filledPixels;
}

int renderedClosedLineFillPixelCount(SnowFillStyle fillStyle, bool closed) {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const SnowArrowPoint points[] = {
        {20.0, 20.0},
        {100.0, 20.0},
        {60.0, 100.0},
        {closed ? 20.0 : 30.0, closed ? 20.0 : 90.0},
    };
    SnowArrowPathCommand commands[4]{};
    commands[0].kind = SNOW_ARROW_PATH_COMMAND_MOVE_TO;
    commands[0].point = points[0];
    for (int index = 1; index < 4; ++index) {
        commands[index].kind = SNOW_ARROW_PATH_COMMAND_LINE_TO;
        commands[index].point = points[index];
    }

    SnowSceneDisplayItem borrowed{};
    borrowed.kind = SNOW_SCENE_DISPLAY_ITEM_ARROW;
    borrowed.fill = SnowColorRgba8{255, 0, 0, 255};
    borrowed.fill_style = fillStyle;
    borrowed.stroke = SnowColorRgba8{0, 0, 0, 0};
    borrowed.stroke_width = 2.0;
    borrowed.arrow_point_count = 4;
    borrowed.arrow_points = points;
    borrowed.arrow_path_command_count = 4;
    borrowed.arrow_path_commands = commands;
    borrowed.arrow_type = SNOW_ARROW_TYPE_CURVE;
    borrowed.opacity = 1.0;
    SnowCanvasSceneItem item(borrowed);

    SnowPathChunk chunk{};
    chunk.stable_id = 1;
    chunk.command_count = 4;
    chunk.min_x = 20.0;
    chunk.min_y = 20.0;
    chunk.max_x = 100.0;
    chunk.max_y = 100.0;
    SnowPathChunkRange range{};
    range.insert_chunk_count = 1;
    require(item.applyPathGeometryPatch(0, 1, &range, 1, &chunk, 1, commands, 4, closed, true),
            "Line path geometry patch should be accepted");

    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, &item, 1, QRegion(image.rect())});
    painter.end();

    int filledPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++filledPixels;
            }
        }
    }
    return filledPixels;
}

void closedLineRendererHonorsFillStyleAndExactClosure() {
    const int openPixels = renderedClosedLineFillPixelCount(SNOW_FILL_STYLE_SOLID, false);
    const int solidPixels = renderedClosedLineFillPixelCount(SNOW_FILL_STYLE_SOLID, true);
    const int linePixels = renderedClosedLineFillPixelCount(SNOW_FILL_STYLE_LINE, true);
    const int crossLinePixels = renderedClosedLineFillPixelCount(SNOW_FILL_STYLE_CROSS_LINE, true);
    require(openPixels == 0, "open Line paths must not render fill");
    require(solidPixels > 0, "closed Line paths should render solid fill");
    require(linePixels > 0, "closed Line paths should render line hatch fill");
    require(crossLinePixels > linePixels,
            "closed Line cross hatch should render both hatch directions");
}

void longOpenPathsRenderAllCommands() {
    QImage image(QSize(240, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    std::vector<SnowArrowPathCommand> commands(3001);
    commands[0].kind = SNOW_ARROW_PATH_COMMAND_MOVE_TO;
    commands[0].point = SnowArrowPoint{0.0, 0.0};
    for (std::size_t index = 1; index < commands.size(); ++index) {
        commands[index].kind = SNOW_ARROW_PATH_COMMAND_LINE_TO;
        commands[index].point = SnowArrowPoint{
            static_cast<double>(index) / 15.0,
            static_cast<double>(static_cast<int>(index % 5) - 2),
        };
    }
    const SnowArrowPoint endpoints[] = {{0.0, 0.0}, {200.0, 0.0}};
    SnowSceneDisplayItem borrowed{};
    borrowed.kind = SNOW_SCENE_DISPLAY_ITEM_ARROW;
    borrowed.stroke = SnowColorRgba8{255, 0, 0, 255};
    borrowed.stroke_width = 2.0;
    borrowed.arrow_point_count = 2;
    borrowed.arrow_points = endpoints;
    borrowed.arrow_path_command_count = static_cast<std::uint32_t>(commands.size());
    borrowed.arrow_path_commands = commands.data();
    borrowed.opacity = 1.0;
    SnowCanvasSceneItem item(borrowed);
    SceneDisplayInfo info{};
    info.item_count = 1;
    info.surface_width = image.width();
    info.surface_height = image.height();
    info.camera_center_x = 100.0;
    info.camera_zoom = 1.0;

    QPainter painter(&image);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(
        snow_canvas_renderer::SceneRenderRequest{&painter, &info, &item, 1, QRegion(image.rect())});
    painter.end();
    bool tailVisible = false;
    for (int y = 50; y < 70 && !tailVisible; ++y) {
        for (int x = 210; x < 230; ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                tailVisible = true;
                break;
            }
        }
    }
    require(tailVisible, "dynamic paths should render all path commands");
    QPainter cachedPainter(&image);
    cachedPainter.setClipRect(QRect(180, 0, 60, 120));
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &cachedPainter,
        &info,
        &item,
        1,
        QRegion(QRect(180, 0, 60, 120)),
    });
    cachedPainter.end();
}

int renderedSerialNumberBackgroundPixelCount(SnowFillStyle fillStyle, double fontSize) {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowCanvasSceneItem item;
    item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    item.width = 80.0;
    item.height = 80.0;
    item.fill = SnowColorRgba8{255, 0, 0, 255};
    item.fill_style = fillStyle;
    item.font_size = fontSize;
    item.opacity = 1.0;

    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, &item, 1, QRegion(image.rect())});
    painter.end();

    int filledPixels = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++filledPixels;
            }
        }
    }
    return filledPixels;
}

QImage renderedSerialNumberType(SnowSerialNumberType type, SnowColorRgba8 color,
                                SnowColorRgba8 fill, SnowFillStyle fillStyle, double strokeWidth,
                                double fontSize = 0.0) {
    QImage image(QSize(140, 140), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    SnowCanvasSceneItem item;
    item.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    item.width = 80.0;
    item.height = 80.0;
    item.stroke = color;
    item.text_color = color;
    item.fill = fill;
    item.fill_style = fillStyle;
    item.stroke_width = strokeWidth;
    item.serial_number_type = static_cast<std::uint8_t>(type);
    item.corner_radii = SnowCornerRadii{6.0, 6.0, 6.0, 6.0};
    item.font_size = fontSize;
    item.serial_number = 1;
    item.opacity = 1.0;

    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, &item, 1, QRegion(image.rect())});
    painter.end();
    return image;
}

QRect visiblePixelBounds(const QImage& image) {
    QRect bounds;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() == 0) {
                continue;
            }
            bounds = bounds.isNull() ? QRect(x, y, 1, 1) : bounds.united(QRect(x, y, 1, 1));
        }
    }
    return bounds;
}

void circleRendersFillAndStrokeWithoutNumber() {
    const SnowColorRgba8 red{255, 0, 0, 255};
    const SnowColorRgba8 green{0, 255, 0, 255};
    const SnowColorRgba8 transparent{0, 0, 0, 0};
    const QImage circle = renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_CIRCLE, red, transparent,
                                                   SNOW_FILL_STYLE_SOLID, 6.0, 24.0);
    const QImage unlabeledOutline = renderedSerialNumberType(
        SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, red, transparent, SNOW_FILL_STYLE_SOLID, 6.0);
    require(circle == unlabeledOutline, "Circle should paint only its outline, with no number");
    require(circle.pixelColor(70, 70).alpha() == 0,
            "transparent Circle should have an empty center");
    const QImage filled = renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_CIRCLE, red, green,
                                                   SNOW_FILL_STYLE_SOLID, 6.0, 24.0);
    require(filled.pixelColor(70, 70) == QColor(0, 255, 0),
            "Circle should use its independently configured fill color");
    for (SnowFillStyle style : {SNOW_FILL_STYLE_LINE, SNOW_FILL_STYLE_CROSS_LINE}) {
        const QImage patterned =
            renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_CIRCLE, red, green, style, 6.0, 24.0);
        require(patterned != filled && patterned != circle,
                "Circle should support each existing patterned fill");
    }
}

void serialNumberTypesRenderExpectedSilhouettesAndSolidSemantics() {
    const SnowColorRgba8 red{255, 0, 0, 255};
    const SnowColorRgba8 transparent{0, 0, 0, 0};
    const QImage outlineCircle = renderedSerialNumberType(
        SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, red, transparent, SNOW_FILL_STYLE_SOLID, 8.0);
    const QImage solidCircle = renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, red,
                                                        transparent, SNOW_FILL_STYLE_LINE, 8.0);
    const QImage outlineSquare = renderedSerialNumberType(
        SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE, red, transparent, SNOW_FILL_STYLE_SOLID, 8.0);
    const QImage solidSquare =
        renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE, red,
                                 SnowColorRgba8{0, 255, 0, 255}, SNOW_FILL_STYLE_CROSS_LINE, 8.0);

    require(visiblePixelBounds(outlineCircle).size() == visiblePixelBounds(solidCircle).size(),
            "solid and outlined circles should have the same outer size");
    require(visiblePixelBounds(outlineSquare).size() == visiblePixelBounds(solidSquare).size(),
            "solid and outlined squares should have the same outer size");
    require(outlineCircle.pixelColor(30, 30).alpha() == 0,
            "outlined circles should retain circular corners");
    require(outlineSquare.pixelColor(34, 34).alpha() > 0,
            "outlined squares should extend into rounded-square corners");
    require(solidCircle.pixelColor(70, 70).red() > 240 &&
                solidCircle.pixelColor(70, 70).green() < 10,
            "solid circles should use the sequence-number color as their fill");
    require(solidSquare.pixelColor(70, 70).red() > 240 &&
                solidSquare.pixelColor(70, 70).green() < 10,
            "solid squares should ignore stored fill color and fill style");
}

void solidSerialNumberChoosesFixedContrastLabelColors() {
    const QImage dark =
        renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SnowColorRgba8{0, 0, 0, 255},
                                 SnowColorRgba8{}, SNOW_FILL_STYLE_SOLID, 4.0, 36.0);
    const QImage bright = renderedSerialNumberType(
        SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SnowColorRgba8{255, 255, 255, 255}, SnowColorRgba8{},
        SNOW_FILL_STYLE_SOLID, 4.0, 36.0);
    const QImage saturated = renderedSerialNumberType(
        SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SnowColorRgba8{255, 0, 0, 255}, SnowColorRgba8{},
        SNOW_FILL_STYLE_SOLID, 4.0, 36.0);
    const QImage transparentDark =
        renderedSerialNumberType(SNOW_SERIAL_NUMBER_TYPE_SOLID_CIRCLE, SnowColorRgba8{0, 0, 0, 0},
                                 SnowColorRgba8{}, SNOW_FILL_STYLE_SOLID, 4.0, 36.0);
    bool foundOpaqueWhite = false;
    bool foundBlackAlpha224 = false;
    bool foundSaturatedWhite = false;
    bool foundTransparentDarkWhite = false;
    for (int y = 40; y < 100; ++y) {
        for (int x = 40; x < 100; ++x) {
            const QColor darkPixel = dark.pixelColor(x, y);
            const QColor brightPixel = bright.pixelColor(x, y);
            const QColor saturatedPixel = saturated.pixelColor(x, y);
            const QColor transparentDarkPixel = transparentDark.pixelColor(x, y);
            foundOpaqueWhite = foundOpaqueWhite || darkPixel == QColor(255, 255, 255, 255);
            foundBlackAlpha224 = foundBlackAlpha224 || brightPixel == QColor(31, 31, 31, 255);
            foundSaturatedWhite =
                foundSaturatedWhite || saturatedPixel == QColor(255, 255, 255, 255);
            foundTransparentDarkWhite =
                foundTransparentDarkWhite || transparentDarkPixel == QColor(255, 255, 255, 255);
        }
    }
    require(foundOpaqueWhite, "dark solid fills should render an opaque white label");
    require(foundBlackAlpha224,
            "bright solid fills should render the fixed black label alpha of 224");
    require(foundSaturatedWhite,
            "saturated red fills should choose white through WCAG contrast comparison");
    require(foundTransparentDarkWhite,
            "solid label contrast should ignore the sequence color's source alpha");
}

void overlayRectangleRendererHonorsFillStyle() {
    const std::size_t cacheEntriesBefore =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int linePixels = renderedOverlayFillPixelCount(SNOW_FILL_STYLE_LINE);
    const std::size_t cacheEntriesAfterLine =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int crossLinePixels = renderedOverlayFillPixelCount(SNOW_FILL_STYLE_CROSS_LINE);
    const std::size_t cacheEntriesAfterCross =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int solidPixels = renderedOverlayFillPixelCount(SNOW_FILL_STYLE_SOLID);

    require(linePixels > 0, "line fill preview should render hatch pixels");
    require(crossLinePixels > linePixels,
            "cross-line fill preview should render both hatch directions");
    require(solidPixels > crossLinePixels,
            "non-solid fill previews should retain transparent gaps");
    require(cacheEntriesAfterLine <= cacheEntriesBefore + 1,
            "line fill should create at most one semantic hatch texture");
    require(cacheEntriesAfterCross == cacheEntriesAfterLine,
            "cross-line fill should reuse the line texture for its mirrored pass");
}

void textHoverUnderlineRendererDrawsOnlyTheUnderline() {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowOverlayDisplayItem item =
        overlayRect(SNOW_OVERLAY_RECT_TEXT_HOVER_UNDERLINE, 0.0, 0.0, 80.0, 40.0);
    item.stroke = SnowColorRgba8{0x40, 0x96, 0xff, 0xff};
    item.stroke_width = 1.5;

    OverlayDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderOverlayItems(painter, displayInfo, &item, 1, QRegion(image.rect()));
    painter.end();

    require(imageRegionContainsSelectionBlue(image, QRect(18, 78, 84, 5)),
            "text hover feedback should render a blue underline");
    require(!imageRegionContainsSelectionBlue(image, QRect(18, 17, 84, 5)),
            "text hover feedback should not render a top selection-frame edge");
    require(!imageRegionContainsSelectionBlue(image, QRect(18, 19, 5, 38)),
            "text hover feedback should not render a side selection-frame edge");
}

void hatchTextureCacheReusesSaturatedStrokeWidths() {
    const std::size_t cacheEntriesBefore =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    require(renderedOverlayFillPixelCount(SNOW_FILL_STYLE_LINE, 10.0) > 0,
            "wide-stroke line fill should render hatch pixels");
    const std::size_t cacheEntriesAfterFirstWideStroke =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();

    for (double strokeWidth : {20.0, 100.0, 999.0}) {
        require(renderedOverlayFillPixelCount(SNOW_FILL_STYLE_LINE, strokeWidth) > 0,
                "saturated line fill should render hatch pixels");
    }
    const std::size_t cacheEntriesAfterAllWideStrokes =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();

    require(cacheEntriesAfterFirstWideStroke <= cacheEntriesBefore + 1,
            "the first saturated stroke width should create at most one hatch texture");
    require(cacheEntriesAfterAllWideStrokes == cacheEntriesAfterFirstWideStroke,
            "stroke widths above the hatch-spacing limit should share one cached texture");
}

void bindSerialToTextPreview(SnowSceneDisplayItem& serial, const SnowElementId& textId) {
    serial.bound_text_element_index = textId.index;
    serial.bound_text_element_generation = textId.generation;
    serial.has_bound_text_element = 1;
}

void textEditorConnectorBuildsSerialBoundConnector() {
    SnowSceneDisplayItem preview{};
    preview.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    preview.element_id = SnowElementId{42, 7};
    preview.center_x = 0.0;
    preview.center_y = -60.0;
    preview.width = 40.0;
    preview.height = 20.0;

    SnowSceneDisplayItem serial{};
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = SnowElementId{3, 11};
    serial.center_x = 0.0;
    serial.center_y = 0.0;
    serial.width = 20.0;
    serial.height = 20.0;
    serial.stroke_width = 2.0;
    serial.stroke = SnowColorRgba8{1, 2, 3, 255};
    serial.opacity = 0.75;
    bindSerialToTextPreview(serial, preview.element_id);

    SnowCanvasSceneItem connector;
    require(snow_canvas_text_editor_connector::itemBindsPreview(serial, &preview),
            "serial item should decode bound text preview id");
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview, &connector),
            "serial-bound preview should create a connector item");
    require(connector.kind == SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER_CONNECTOR,
            "serial-bound preview connector should use connector scene item kind");
    require(connector.element_id.index == serial.element_id.index,
            "connector should keep serial id index");
    require(connector.element_id.generation == serial.element_id.generation,
            "connector should keep serial id generation");
    requireNear(connector.center_x, 0.0, "connector start x");
    requireNear(connector.center_y, -18.0, "connector start y");
    requireNear(connector.width, 0.0, "connector end x");
    requireNear(connector.height, -49.0, "connector end y");
    require(connector.arrow_point_count == 0,
            "centered connector should not add a baseline segment");
    requireNear(connector.stroke_width, 2.0, "connector should inherit serial stroke width");
    requireNear(connector.opacity, 0.75, "connector should inherit serial opacity");

    preview.center_x = 60.0;
    preview.center_y = -60.0;
    preview.width = 20.0;
    preview.height = 20.0;
    SnowCanvasSceneItem circleConnector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview,
                                                                       &circleConnector),
            "diagonal circle preview should create a connector item");

    serial.serial_number_type = SNOW_SERIAL_NUMBER_TYPE_OUTLINED_SQUARE;
    serial.corner_radii = SnowCornerRadii{2.0, 2.0, 2.0, 2.0};
    SnowCanvasSceneItem squareConnector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview,
                                                                       &squareConnector),
            "diagonal square preview should create a connector item");
    require(std::hypot(squareConnector.center_x, squareConnector.center_y) >
                std::hypot(circleConnector.center_x, circleConnector.center_y),
            "live-preview square connector should anchor at the rounded-square edge");

    serial.serial_number_type = SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE;
    SnowCanvasSceneItem solidSquareConnector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview,
                                                                       &solidSquareConnector),
            "diagonal solid-square preview should create a connector item");
    require(std::hypot(solidSquareConnector.center_x, solidSquareConnector.center_y) >
                std::hypot(squareConnector.center_x, squareConnector.center_y),
            "solid square connector should include the reserved stroke footprint");
}

// Canvas-space text paint bounds, straight from the engine's published paint
// contract — the same bounds dirty regions derive from. Production code
// currently has no canvas-space caller, so the helper lives with its only
// consumer.
QRectF textItemCanvasBounds(const SnowSceneDisplayItem& item) {
    const SnowTextPaintBounds bounds = snow_scene_text_paint_bounds(&item);
    return QRectF(QPointF(bounds.min_x, bounds.min_y), QPointF(bounds.max_x, bounds.max_y));
}

void textEditorConnectorAnchorsAtInkEdgeRegardlessOfFill() {
    const char* text = "note";
    SnowSceneDisplayItem preview{};
    preview.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    preview.element_id = SnowElementId{42, 7};
    preview.center_x = 130.0;
    preview.center_y = 10.0;
    preview.width = 80.0;
    preview.height = 40.0;
    preview.font_size = 40.0;
    preview.fill = SnowColorRgba8{0xff, 0xff, 0xff, 0xff};
    preview.text_utf8 = text;
    preview.text_utf8_len = 4;

    SnowSceneDisplayItem serial{};
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = SnowElementId{3, 11};
    serial.center_x = 0.0;
    serial.center_y = 0.0;
    serial.width = 24.0;
    serial.height = 24.0;
    serial.stroke_width = 2.0;
    bindSerialToTextPreview(serial, preview.element_id);

    SnowCanvasSceneItem connector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview, &connector),
            "filled bound text preview should create a connector item");
    require(connector.arrow_point_count == 2,
            "side-attached connector should add a baseline segment");

    // The underline belongs on the text's aligned ink edge; the background fill
    // padding moves the painted pill, never the connector geometry.
    const double left = preview.center_x - preview.width / 2.0;
    const double right = preview.center_x + preview.width / 2.0;
    const double bottom = preview.center_y + preview.height / 2.0;
    const QRectF paintedBounds = textItemCanvasBounds(preview);
    require(paintedBounds.width() > preview.width &&
                paintedBounds.bottom() > preview.center_y + preview.height / 2.0,
            "filled text paint bounds should extend past the raw item rectangle");
    requireNear(connector.arrow_points[0].x, left, "baseline start x");
    requireNear(connector.arrow_points[0].y, bottom, "baseline start y");
    requireNear(connector.arrow_points[1].x, right, "baseline end x");
    requireNear(connector.arrow_points[1].y, bottom, "baseline end y");

    // A dominant text stroke widens the stroke-inclusive bounds used for dirty
    // regions but must not move the connector off the ink edge.
    preview.stroke = SnowColorRgba8{0, 0, 0, 0xff};
    preview.stroke_width = 40.0;
    const SnowTextPaintOutset paintOutset = snow_scene_text_paint_outset(&preview);
    const SnowTextPaintOutset fillOutset = snow_scene_text_fill_outset(&preview);
    require(paintOutset.y > fillOutset.y,
            "dominant stroke should widen the dirty-region outset beyond the pill padding");
    SnowCanvasSceneItem strokedConnector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview,
                                                                       &strokedConnector),
            "stroked bound text preview should still create a connector item");
    requireNear(strokedConnector.arrow_points[0].y, bottom, "stroked baseline start y");
    requireNear(strokedConnector.arrow_points[1].y, bottom, "stroked baseline end y");
    const QRectF strokedPaintBounds = textItemCanvasBounds(preview);
    require(strokedPaintBounds.bottom() > bottom,
            "dirty-region bounds should still cover the stroke halo");
}

void textEditorConnectorUnderlinesWrappedInkNotWrapRectangle() {
    // A width-resized bound label: the wrap rectangle stays wide, but the
    // aligned ink block hugs the narrower wrapped ink on the left and top.
    SnowSceneDisplayItem preview{};
    preview.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    preview.element_id = SnowElementId{42, 7};
    preview.center_x = 130.0;
    preview.center_y = 10.0;
    preview.width = 160.0;
    preview.height = 40.0;
    preview.content_width = 60.0;
    preview.content_height = 20.0;
    preview.font_size = 40.0;
    preview.fill = SnowColorRgba8{0xff, 0xff, 0xff, 0xff};
    preview.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    preview.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_TOP;
    preview.text_utf8 = "note";
    preview.text_utf8_len = 4;

    SnowSceneDisplayItem serial{};
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = SnowElementId{3, 11};
    serial.center_x = 0.0;
    serial.center_y = 0.0;
    serial.width = 24.0;
    serial.height = 24.0;
    serial.stroke_width = 2.0;
    bindSerialToTextPreview(serial, preview.element_id);

    SnowCanvasSceneItem connector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, preview, &connector),
            "wrapped bound text preview should create a connector item");
    require(connector.arrow_point_count == 2,
            "side-attached connector should add a baseline segment");

    // Left-aligned ink: the underline starts at the wrap rectangle's left edge.
    const double inkLeft = preview.center_x - preview.width / 2.0;
    // Top-aligned ink: the underline bottom is the item top plus the ink height.
    const double inkBottom = preview.center_y - preview.height / 2.0 + preview.content_height;
    requireNear(connector.arrow_points[0].x, inkLeft, "wrapped baseline start x");
    requireNear(connector.arrow_points[1].x, inkLeft + preview.content_width,
                "wrapped baseline end x");
    requireNear(connector.arrow_points[0].y, inkBottom, "wrapped baseline start y");
    requireNear(connector.arrow_points[1].y, inkBottom, "wrapped baseline end y");
    // The underline must not reach the wrap rectangle's right edge.
    require(connector.arrow_points[1].x <
                preview.center_x + preview.width / 2.0 - preview.content_width / 2.0,
            "underline must span the ink block, not the wrap rectangle");
}

void paintBoundsFollowAlignedWrappedInk() {
    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.element_id = SnowElementId{42, 7};
    item.center_x = 200.0;
    item.center_y = 150.0;
    item.width = 160.0;
    item.height = 80.0;
    item.content_width = 60.0;
    item.content_height = 30.0;
    item.font_size = 40.0;
    item.fill = SnowColorRgba8{0xff, 0xff, 0xff, 0xff};
    item.stroke = SnowColorRgba8{0, 0, 0, 0xff};
    item.stroke_width = 30.0;
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT;
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_BOTTOM;
    item.text_utf8 = "note";
    item.text_utf8_len = 4;

    const double lineHeight = qMax(1.0, item.font_size) * 1.2;
    const double padX = lineHeight * 0.32;
    const double padY = lineHeight * 0.1;
    // Right/bottom-aligned ink: the pill block hugs the wrap rectangle's
    // bottom-right corner.
    const double pillRight = item.center_x + item.width / 2.0 + padX;
    const double pillBottom = item.center_y + item.height / 2.0 + padY;
    // The conservative paint bounds take the larger of fill padding and the
    // stroke halo per axis: horizontally the fill padding (15.36) dominates
    // the 15.0 halo, vertically the halo dominates the 4.8 padding.
    const double halo = item.stroke_width / 2.0;

    const QRectF bounds = textItemCanvasBounds(item);
    requireNear(bounds.right(), pillRight, "paint bounds right edge follows aligned ink");
    requireNear(bounds.bottom(), pillBottom + (halo - padY),
                "paint bounds bottom edge covers the dominant stroke halo");
    require(bounds.bottom() > pillBottom, "paint bounds should extend past the pill edge");
    require(bounds.width() < item.width + 2.0 * (padX + halo) + 1.0,
            "paint bounds should track the narrower ink box, not the wrap rectangle");
}

QRect alphaPixelBounds(const QImage& image) {
    QRect bounds;
    bool hasPixel = false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() == 0) {
                continue;
            }
            const QRect pixelRect(x, y, 1, 1);
            bounds = hasPixel ? bounds.united(pixelRect) : pixelRect;
            hasPixel = true;
        }
    }
    return bounds;
}

void connectorAnchorIgnoresPillEdgeAtZoom(double zoom) {
    const QString text = QStringLiteral("note");
    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.element_id = SnowElementId{42, 7};
    item.font_size = 40.0;
    item.fill = SnowColorRgba8{0xff, 0x10, 0x10, 0xff};
    // A dominant stroke proves the pill edge and the anchor stay put even when
    // the stroke-inclusive dirty-region outset is much larger.
    item.stroke = SnowColorRgba8{0, 0, 0, 0xff};
    item.stroke_width = 30.0;
    item.text_utf8 = "note";
    item.text_utf8_len = 4;

    const QFont baseFont = QApplication::font();
    const QSizeF measured = snow_canvas_text_layout::measureNaturalText(text, baseFont, item);
    item.width = measured.width();
    item.height = measured.height();
    item.center_x = 200.0;
    item.center_y = 150.0;

    const SnowTextPaintOutset fillOutset = snow_scene_text_fill_outset(&item);
    const double contractBottom = item.center_y + item.height / 2.0 + fillOutset.y;
    const double contractLeft = item.center_x - item.width / 2.0 - fillOutset.x;
    const double inkBottom = item.center_y + item.height / 2.0;

    SnowSceneDisplayItem serial{};
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = SnowElementId{3, 11};
    serial.center_x = 0.0;
    serial.center_y = 150.0;
    serial.width = 24.0;
    serial.height = 24.0;
    serial.stroke_width = 2.0;
    bindSerialToTextPreview(serial, item.element_id);
    SnowCanvasSceneItem connector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, item, &connector),
            "side-bound serial should attach to the preview text");
    require(connector.arrow_point_count == 2, "side attachment should emit a baseline segment");
    requireNear(connector.arrow_points[0].y, inkBottom,
                "connector baseline should sit on the ink bottom edge, ignoring the fill padding");

    const QSize imageSize(qCeil((item.center_x + item.width / 2.0 + fillOutset.x) * zoom) + 2,
                          qCeil(contractBottom * zoom) + 2);
    QImage image(imageSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setFont(baseFont);
        const double width = item.width * zoom;
        const double height = item.height * zoom;
        const QRectF localRect(item.center_x * zoom - width / 2.0,
                               item.center_y * zoom - height / 2.0, width, height);
        snow_canvas_text_render::drawBackground(painter, item, baseFont, localRect, zoom);
    }

    const QRect painted = alphaPixelBounds(image);
    require(!painted.isEmpty(), "background pill should paint visible pixels");
    // Pixel edges are inclusive row/column indices; the continuous edge sits
    // within one pixel of the last painted row. The right edge is skipped:
    // natural-width measurement adds a small safety margin the pill does not.
    const double tolerance = 2.0;
    const double paintedBottom = static_cast<double>(painted.bottom()) + 1.0;
    const double paintedLeft = static_cast<double>(painted.left());
    require(std::abs(paintedBottom - contractBottom * zoom) <= tolerance,
            "painted pill bottom must match the published fill-padding contract");
    require(std::abs(paintedLeft - contractLeft * zoom) <= tolerance,
            "painted pill left must match the published fill-padding contract");
    require(std::abs(paintedBottom - connector.arrow_points[0].y * zoom) > tolerance,
            "connector baseline must stay off the padded pill edge the painter paints");
}

void connectorAnchorIgnoresPillEdge() {
    connectorAnchorIgnoresPillEdgeAtZoom(1.0);
    connectorAnchorIgnoresPillEdgeAtZoom(2.5);
    connectorAnchorIgnoresPillEdgeAtZoom(snow_canvas_viewport::defaultEngineConfig().max_zoom);
}

void wrappedConnectorAnchorIgnoresPillEdge() {
    // A width-resized label wraps inside an item rectangle wider than the ink.
    // Top-aligned wrapped ink must keep the underline on the ink block's bottom
    // edge, not on the wrap rectangle's bottom or the padded pill edge.
    const QString text = QStringLiteral("a wrapped annotation note");
    SnowSceneDisplayItem item{};
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.element_id = SnowElementId{42, 7};
    item.font_size = 32.0;
    item.fill = SnowColorRgba8{0xff, 0x10, 0x10, 0xff};
    item.text_utf8 = "a wrapped annotation note";
    item.text_utf8_len =
        static_cast<std::uint32_t>(QStringLiteral("a wrapped annotation note").size());
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_TOP;
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;

    const QFont baseFont = QApplication::font();
    // Wrap at the item width; the wrapped lines are narrower than the wrap
    // rectangle, which is exactly the state a width-resized label paints.
    item.width = 240.0;
    const snow_canvas_text_layout::TextMeasuredLayout wrapped =
        snow_canvas_text_layout::measureWrappedTextLayout(text, baseFont, item, item.width);
    item.height = wrapped.layout.height();
    item.content_width = wrapped.content.width();
    item.content_height = wrapped.content.height();
    require(wrapped.content.width() < item.width,
            "fixture must wrap into ink narrower than the wrap rectangle");
    item.center_x = 260.0;
    item.center_y = 200.0;

    const SnowTextPaintOutset fillOutset = snow_scene_text_fill_outset(&item);
    const double contractBottom =
        item.center_y - item.height / 2.0 + item.content_height + fillOutset.y;
    const double contractLeft = item.center_x - item.width / 2.0 - fillOutset.x;
    const double inkBottom = item.center_y - item.height / 2.0 + item.content_height;

    SnowSceneDisplayItem serial{};
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = SnowElementId{3, 11};
    serial.center_x = 0.0;
    serial.center_y = 200.0;
    serial.width = 24.0;
    serial.height = 24.0;
    serial.stroke_width = 2.0;
    bindSerialToTextPreview(serial, item.element_id);
    SnowCanvasSceneItem connector;
    require(snow_canvas_text_editor_connector::connectorItemForPreview(serial, item, &connector),
            "wrapped serial-bound text should attach to the preview text");
    requireNear(connector.arrow_points[0].y, inkBottom,
                "wrapped connector baseline must sit on the top-aligned ink bottom edge");

    const double zoom = 1.0;
    const QSize imageSize(720, 480);
    QImage image(imageSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setFont(baseFont);
        const double width = item.width * zoom;
        const double height = item.height * zoom;
        const QRectF localRect(item.center_x * zoom - width / 2.0,
                               item.center_y * zoom - height / 2.0, width, height);
        snow_canvas_text_render::drawBackground(painter, item, baseFont, localRect, zoom);
    }

    const QRect painted = alphaPixelBounds(image);
    require(!painted.isEmpty(), "wrapped background pills should paint visible pixels");
    const double tolerance = 2.0;
    const double paintedBottom = static_cast<double>(painted.bottom()) + 1.0;
    const double paintedLeft = static_cast<double>(painted.left());
    require(std::abs(paintedBottom - contractBottom * zoom) <= tolerance,
            "painted wrapped pill bottom must match the aligned ink contract");
    require(std::abs(paintedLeft - contractLeft * zoom) <= tolerance,
            "painted wrapped pill left must match the aligned ink contract");
    require(std::abs(paintedBottom - connector.arrow_points[0].y * zoom) > tolerance,
            "wrapped connector baseline must stay off the padded pill edge");
}

void widgetPointerFlowPlansSuppressedTextCreate() {
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            false,
            false,
            SnowCanvasTool::Text,
            Qt::LeftButton,
            Qt::NoModifier,
            false,
            true,
            false,
        });

    require(plan.shouldBeginText, "suppressed text press should still try to begin existing text");
    require(!plan.allowCreateText, "suppressed text press should disable new text creation");
    require(plan.suppressedTextCreateForPress,
            "suppressed text press should be recorded in the plan");
    require(plan.shouldAcceptSuppressedTextCreate,
            "suppressed text press should accept when no existing text begins");
}

void widgetPointerFlowDispatchesShiftClickInTextToolToEngine() {
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            false,
            false,
            SnowCanvasTool::Text,
            Qt::LeftButton,
            Qt::ShiftModifier,
            false,
            false,
            false,
        });

    require(!plan.shouldBeginText,
            "shift-click in the text tool should not start inline text editing");
    require(plan.shouldDispatchToEngine,
            "shift-click in the text tool should reach engine selection handling");
}

void widgetPointerFlowDispatchesTextToolSelectionPressWithoutCommit() {
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            true,
            false,
            SnowCanvasTool::Text,
            Qt::LeftButton,
            Qt::NoModifier,
            true,
            true,
            true,
        });

    require(!plan.shouldHandleEditorPress,
            "text selection interaction press should not be consumed as caret placement");
    require(!plan.shouldCommitTextEditor,
            "active text selection press should keep the draft active");
    require(plan.shouldDispatchToEngine,
            "text selection interaction press should dispatch to engine-owned selection geometry");
    require(!plan.shouldAcceptIfTextBeginFails,
            "text selection interaction press should not be consumed by editor commit");
    require(
        !plan.dispatchAfterCommitRequiresRestoredSelection,
        "selection press should not require restored selection because it does not commit first");
    require(plan.suppressedTextCreateRestoredSelection,
            "planner should carry restored selection from suppressed text create state");
}

void widgetPointerFlowDispatchesSelectToolSelectionPressWithoutCommit() {
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            true,
            false,
            SnowCanvasTool::Select,
            Qt::LeftButton,
            Qt::NoModifier,
            true,
            false,
            false,
        });

    require(!plan.shouldHandleEditorPress,
            "select tool selection press should not be consumed as caret placement");
    require(!plan.shouldCommitTextEditor,
            "select tool selection press should keep the active draft");
    require(plan.shouldDispatchToEngine, "select tool selection interaction press should dispatch "
                                         "to engine-owned selection geometry");
    require(!plan.shouldAcceptIfTextBeginFails,
            "select tool selection interaction press should not be consumed by editor commit");
    require(!plan.dispatchAfterCommitRequiresRestoredSelection,
            "select tool selection press should not require restored selection");
}

void widgetPointerFlowDispatchesAnyToolSelectionPressWithoutCommit() {
    const snow_canvas_widget_pointer_flow::PressPlan plan =
        snow_canvas_widget_pointer_flow::planPress(snow_canvas_widget_pointer_flow::PressRequest{
            true,
            true,
            false,
            SnowCanvasTool::Arrow,
            Qt::LeftButton,
            Qt::NoModifier,
            true,
            false,
            false,
        });

    require(!plan.shouldHandleEditorPress,
            "selection interaction press should not be consumed as caret placement");
    require(!plan.shouldCommitTextEditor,
            "selection interaction press should keep the active draft");
    require(plan.shouldDispatchToEngine, "selection interaction press should dispatch to "
                                         "engine-owned selection geometry for any active tool");
    require(
        !plan.shouldAcceptIfTextBeginFails,
        "selection interaction press should not be consumed by editor commit for any active tool");
    require(
        !plan.dispatchAfterCommitRequiresRestoredSelection,
        "selection interaction press should not require restored selection for any active tool");
}

void requireSelectedTextCopyOwnsPress(const snow_canvas_widget_pointer_flow::PressPlan& plan,
                                      bool editorActive) {
    require(!plan.shouldHandleEditorPress, "selected-text copy must not enter the text editor");
    require(plan.shouldCommitTextEditor == editorActive,
            "selected-text copy commits only an active draft");
    require(plan.shouldRestoreSelectionOnCommit == editorActive,
            "selected-text copy restores selection after committing a draft");
    require(plan.dispatchAfterCommitRequiresRestoredSelection == editorActive,
            "selected-text copy dispatches only after restored selection");
    require(plan.shouldDispatchToEngine, "selected-text copy must reach engine duplication");
    require(!plan.shouldBeginText, "selected-text copy must not create text");
    require(!plan.shouldBeginSelectedText, "selected-text copy must not reopen the editor");
    require(!plan.allowCreateText, "selected-text copy must not create a new text draft");
}

void widgetPointerFlowDetectsSelectedTextCopyGesture() {
    require(
        snow_canvas_widget_pointer_flow::isSelectedTextCopyGesture(Qt::LeftButton, Qt::AltModifier),
        "Alt left-press without Shift is the selected-text copy gesture");
    require(!snow_canvas_widget_pointer_flow::isSelectedTextCopyGesture(
                Qt::LeftButton, Qt::AltModifier | Qt::ShiftModifier),
            "Shift+Alt is not a selected-text copy gesture");
    require(
        !snow_canvas_widget_pointer_flow::isSelectedTextCopyGesture(Qt::LeftButton, Qt::NoModifier),
        "unmodified left-press is not a selected-text copy gesture");
    require(!snow_canvas_widget_pointer_flow::isSelectedTextCopyGesture(Qt::RightButton,
                                                                        Qt::AltModifier),
            "Alt right-press is not a selected-text copy gesture");
}

void widgetPointerFlowGivesSelectedTextCopyExclusiveOwnership() {
    for (const auto tool : {SnowCanvasTool::Select, SnowCanvasTool::Text}) {
        const snow_canvas_widget_pointer_flow::PressPlan idlePlan =
            snow_canvas_widget_pointer_flow::planPress(
                snow_canvas_widget_pointer_flow::PressRequest{
                    true,
                    false,
                    false,
                    tool,
                    Qt::LeftButton,
                    Qt::AltModifier,
                    false,
                    false,
                    false,
                    true,
                });
        requireSelectedTextCopyOwnsPress(idlePlan, false);

        const snow_canvas_widget_pointer_flow::PressPlan editingPlan =
            snow_canvas_widget_pointer_flow::planPress(
                snow_canvas_widget_pointer_flow::PressRequest{
                    true,
                    true,
                    true,
                    tool,
                    Qt::LeftButton,
                    Qt::AltModifier,
                    false,
                    false,
                    false,
                    true,
                });
        requireSelectedTextCopyOwnsPress(editingPlan, true);
    }
}

void widgetPointerFlowResolvesCopyFromHitTargetAndModifiers() {
    using namespace snow_canvas_widget_pointer_flow;
    using snow_canvas_widget_selection_hit_testing::SelectionInteractionTarget;
    for (const auto tool : {SnowCanvasTool::Select, SnowCanvasTool::Text}) {
        PressRequest request;
        request.hasEvent = true;
        request.textEditorActive = true;
        request.canvasTool = tool;
        request.button = Qt::LeftButton;
        request.modifiers = Qt::AltModifier;
        request.pointerOverSelectionInteraction = true;
        request.selectionTarget = SelectionInteractionTarget::Move;
        requireSelectedTextCopyOwnsPress(planPress(request), true);

        // A text hit can overlap a handle's tolerance. The handle must still win.
        request.pointerHitsSelectedText = true;
        request.selectionTarget = SelectionInteractionTarget::Handle;
        const auto handlePlan = planPress(request);
        require(!handlePlan.shouldCommitTextEditor && handlePlan.shouldDispatchToEngine,
                "Alt on a selection handle must preserve the draft and reach the engine");
        require(!handlePlan.shouldHandleEditorPress && !handlePlan.shouldBeginText,
                "Alt on a selection handle must not activate caret placement or create text");

        request.selectionTarget = SelectionInteractionTarget::None;
        request.pointerOverSelectionInteraction = false;
        request.pointerInsideTextEditor = true;
        for (const auto modifiers : {Qt::KeyboardModifiers(Qt::NoModifier),
                                     Qt::KeyboardModifiers(Qt::AltModifier | Qt::ShiftModifier)}) {
            request.modifiers = modifiers;
            const auto editorPlan = planPress(request);
            require(editorPlan.shouldHandleEditorPress && !editorPlan.shouldCommitTextEditor &&
                        !editorPlan.shouldDispatchToEngine,
                    "ordinary and Shift+Alt text presses must remain editor interactions");
        }
    }
}

void widgetPointerFlowLetsEditorOwnPressInsideDraft() {
    for (const auto tool : {SnowCanvasTool::Select, SnowCanvasTool::Text}) {
        const snow_canvas_widget_pointer_flow::PressPlan plan =
            snow_canvas_widget_pointer_flow::planPress(
                snow_canvas_widget_pointer_flow::PressRequest{
                    true,
                    true,
                    true,
                    tool,
                    Qt::LeftButton,
                    Qt::NoModifier,
                    false,
                    false,
                    false,
                    false,
                });

        require(plan.shouldHandleEditorPress,
                "left-press inside an active draft belongs to caret selection");
        require(!plan.shouldCommitTextEditor,
                "caret press inside an active draft must not commit the editor");
        require(!plan.shouldBeginText, "caret press inside an active draft must not create text");
        require(!plan.shouldBeginSelectedText,
                "caret press inside an active draft must not reopen the editor");
        require(!plan.shouldDispatchToEngine,
                "caret press inside an active draft must not reach the engine");
    }
}

void textEditorWheelPlansFontSizeStepping() {
    const snow_canvas_text_editor_input::FontSizeWheelPlan angleWheel =
        snow_canvas_text_editor_input::planFontSizeWheel(
            snow_canvas_text_editor_input::FontSizeWheelRequest{
                true,
                SnowCanvasTool::Text,
                Qt::NoModifier,
                0,
                120,
            });

    require(angleWheel.matchedToolWheel, "text tool wheel should be owned by font-size policy");
    require(angleWheel.shouldStepFontSize, "non-zero text wheel delta should step font size");
    require(angleWheel.increase, "positive angle delta should increase font size");

    const snow_canvas_text_editor_input::FontSizeWheelPlan pixelWheel =
        snow_canvas_text_editor_input::planFontSizeWheel(
            snow_canvas_text_editor_input::FontSizeWheelRequest{
                true,
                SnowCanvasTool::Text,
                Qt::NoModifier,
                -1,
                120,
            });

    require(pixelWheel.shouldStepFontSize, "pixel wheel delta should step font size");
    require(!pixelWheel.increase, "negative pixel delta should decrease font size");

    const snow_canvas_text_editor_input::FontSizeWheelPlan zoomWheel =
        snow_canvas_text_editor_input::planFontSizeWheel(
            snow_canvas_text_editor_input::FontSizeWheelRequest{
                true,
                SnowCanvasTool::Text,
                Qt::ControlModifier,
                0,
                -120,
            });

    require(!zoomWheel.matchedToolWheel,
            "modified wheel should remain available for generic viewport input");

    const snow_canvas_text_editor_input::FontSizeWheelPlan zeroDelta =
        snow_canvas_text_editor_input::planFontSizeWheel(
            snow_canvas_text_editor_input::FontSizeWheelRequest{
                true,
                SnowCanvasTool::Text,
                Qt::NoModifier,
                0,
                0,
            });

    require(zeroDelta.matchedToolWheel,
            "zero-delta text wheel should still match font-size policy");
    require(!zeroDelta.shouldStepFontSize,
            "zero-delta text wheel should not request a font-size mutation");

    const snow_canvas_text_editor_input::FontSizeWheelPlan serialWheel =
        snow_canvas_text_editor_input::planFontSizeWheel(
            snow_canvas_text_editor_input::FontSizeWheelRequest{
                true,
                SnowCanvasTool::SerialNumber,
                Qt::NoModifier,
                0,
                -120,
            });
    require(serialWheel.matchedToolWheel,
            "serial-number tool wheel should be owned by font-size policy");
    require(serialWheel.shouldStepFontSize, "serial-number tool wheel should step font size");
    require(!serialWheel.increase, "negative serial-number wheel delta should decrease font size");

    requireNear(snow_canvas_text_measurement::steppedFontSize(21.0, true), 22.0,
                "text wheel increase should use a one-pixel step");
    requireNear(snow_canvas_text_measurement::steppedFontSize(21.0, false), 20.0,
                "text wheel decrease should use a one-pixel step");
    requireNear(snow_canvas_text_measurement::steppedFontSize(6.0, false), 6.0,
                "text wheel decrease should stop at the minimum font size");
    requireNear(snow_canvas_text_measurement::steppedFontSize(256.0, true), 256.0,
                "text wheel increase should stop at the maximum font size");
}

void sceneRectangleRendererBuildsFillPathForEveryCornerStyle() {
    require(renderedSceneRectangleFillPixelCount(SnowCornerRadii{}) > 0,
            "square scene rectangles should render patterned fills");
    require(renderedSceneRectangleFillPixelCount(SnowCornerRadii{6.0, 6.0, 6.0, 6.0}) > 0,
            "uniformly rounded scene rectangles should render patterned fills");
}

void textBackgroundUsesRectangleHatchTexture() {
    constexpr double fontSize = 30.0;
    const std::size_t cacheEntriesBefore =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int linePixels = renderedTextBackgroundPixelCount(SNOW_FILL_STYLE_LINE, fontSize);
    const std::size_t cacheEntriesAfterText =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int crossLinePixels =
        renderedTextBackgroundPixelCount(SNOW_FILL_STYLE_CROSS_LINE, fontSize);

    require(linePixels > 0, "line text fill should render hatch pixels");
    require(crossLinePixels > linePixels,
            "cross-line text fill should render both hatch directions");
    require(cacheEntriesAfterText <= cacheEntriesBefore + 1,
            "text fill should create at most one semantic hatch texture");

    require(renderedOverlayFillPixelCount(SNOW_FILL_STYLE_LINE, fontSize / 24.0) > 0,
            "equivalent rectangle stroke width should render hatch pixels");
    require(snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread() ==
                cacheEntriesAfterText,
            "twenty-four pixels of text size should share one rectangle stroke-width texture");
}

void serialNumberBackgroundUsesTextHatchTexture() {
    constexpr double fontSize = 30.0;
    renderedTextBackgroundPixelCount(SNOW_FILL_STYLE_LINE, fontSize);
    const std::size_t cacheEntriesAfterText =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int linePixels = renderedSerialNumberBackgroundPixelCount(SNOW_FILL_STYLE_LINE, fontSize);
    const std::size_t cacheEntriesAfterSerialNumber =
        snow_canvas_renderer::hatchTextureCacheEntryCountForCurrentThread();
    const int crossLinePixels =
        renderedSerialNumberBackgroundPixelCount(SNOW_FILL_STYLE_CROSS_LINE, fontSize);
    const int solidPixels =
        renderedSerialNumberBackgroundPixelCount(SNOW_FILL_STYLE_SOLID, fontSize);

    require(linePixels > 0, "line serial-number fill should render hatch pixels");
    require(crossLinePixels > linePixels,
            "cross-line serial-number fill should render both hatch directions");
    require(solidPixels > crossLinePixels,
            "non-solid serial-number fills should retain transparent gaps");
    require(cacheEntriesAfterSerialNumber == cacheEntriesAfterText,
            "serial-number and text backgrounds should share one hatch texture");
}

void textDecorationsFollowAlignedLines() {
    const QFont baseFont = QApplication::font();
    for (const auto alignment : {SNOW_TEXT_HORIZONTAL_ALIGN_LEFT, SNOW_TEXT_HORIZONTAL_ALIGN_CENTER,
                                 SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT}) {
        for (const double zoom : {0.75, 1.0, 2.5}) {
            for (const QString& text : {QStringLiteral("ABB231\nADFA233213121231321"),
                                        QStringLiteral("short words wrap across several lines")}) {
                SnowCanvasSceneItem item;
                item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
                item.font_size = 24.0;
                item.width = 280.0;
                item.height = 180.0;
                item.fill = SnowColorRgba8{255, 180, 180, 255};
                item.fill_style = SNOW_FILL_STYLE_SOLID;
                item.corner_radii = {};
                item.text_horizontal_align = alignment;
                item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;
                snow_canvas_text::copyTextToSceneItem(item, text);
                const QRectF localRect(50.0, 50.0, item.width * zoom, item.height * zoom);
                auto layout = snow_canvas_text_layout::createDocumentLayout(item, baseFont, zoom,
                                                                            text, false);
                QImage background(900, 650, QImage::Format_ARGB32_Premultiplied);
                QImage underline(background.size(), background.format());
                background.fill(Qt::transparent);
                underline.fill(Qt::transparent);
                {
                    QPainter painter(&background);
                    snow_canvas_text_render::drawBackground(painter, item, baseFont, localRect,
                                                            zoom);
                }
                {
                    QPainter painter(&underline);
                    snow_canvas_text_render::drawHoverUnderlines(painter, item, baseFont, localRect,
                                                                 zoom, Qt::blue, 1.0);
                }
                const auto outset = snow_scene_text_fill_outset(&item);
                const double scale = layout.documentToViewScale();
                auto& document = layout.textDocument();
                for (auto block = document.begin(); block.isValid(); block = block.next()) {
                    const auto blockRect = document.documentLayout()->blockBoundingRect(block);
                    for (int index = 0; index < block.layout()->lineCount(); ++index) {
                        const auto line = block.layout()->lineAt(index);
                        // Cursor positions independently locate the aligned text, including
                        // the last short line of a wrapped paragraph.
                        int end = line.textStart() + line.textLength();
                        while (end > line.textStart() && block.text().at(end - 1).isSpace()) {
                            --end;
                        }
                        const double left =
                            localRect.left() +
                            (blockRect.left() + line.cursorToX(line.textStart())) * scale;
                        const double right =
                            localRect.left() + (blockRect.left() + line.cursorToX(end)) * scale;
                        const double top = localRect.top() + layout.topOffset +
                                           (blockRect.top() + line.y()) * scale;
                        const int middle = qRound(top + line.height() * scale / 2.0);
                        const QRect fillPixels = alphaPixelBounds(
                            background.copy(QRect(0, middle, background.width(), 1)));
                        require(std::abs(fillPixels.left() - (left - outset.x * zoom)) <= 2.0 &&
                                    std::abs(fillPixels.right() + 1.0 -
                                             (right + outset.x * zoom)) <= 2.0,
                                "each background must follow its aligned text line");
                        // QTextLine::height() rounds up in document units. Project the
                        // fractional font metrics before rounding to a viewport pixel.
                        const int bottom = qRound(top + (line.ascent() + line.descent()) * scale);
                        const QRect underlinePixels = alphaPixelBounds(
                            underline.copy(QRect(0, bottom - 2, underline.width(), 5)));
                        require(!underlinePixels.isEmpty() &&
                                    std::abs(underlinePixels.left() - left) <= 2.0 &&
                                    std::abs(underlinePixels.right() - right) <= 2.0,
                                "each hover underline must follow its aligned text line");
                    }
                }
            }
        }
    }
}

void multilineTextHoverRendererDrawsEveryLineUnderline() {
    QImage image(QSize(160, 160), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowCanvasSceneItem textItem;
    textItem.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    textItem.center_x = 0.0;
    textItem.center_y = 0.0;
    textItem.width = 100.0;
    textItem.height = 90.0;
    textItem.font_size = 18.0;
    textItem.opacity = 1.0;
    textItem.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT;
    textItem.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_TOP;
    snow_canvas_text::copyTextToSceneItem(textItem, QStringLiteral("a\nb\nc"));

    SnowCanvasOverlayItem hoverItem;
    hoverItem.kind = SNOW_OVERLAY_DISPLAY_ITEM_DRAW_RECT;
    hoverItem.rect_kind = SNOW_OVERLAY_RECT_TEXT_HOVER_UNDERLINE;
    hoverItem.center_x = textItem.center_x;
    hoverItem.center_y = textItem.center_y;
    hoverItem.width = textItem.width;
    hoverItem.height = textItem.height;
    hoverItem.rotation = textItem.rotation;
    hoverItem.stroke = SnowColorRgba8{0x40, 0x96, 0xff, 0xff};
    hoverItem.stroke_width = 1.5;

    SceneDisplayInfo sceneInfo{};
    sceneInfo.item_count = 1;
    sceneInfo.surface_width = image.width();
    sceneInfo.surface_height = image.height();
    sceneInfo.camera_zoom = 1.0;
    OverlayDisplayInfo overlayInfo{};
    overlayInfo.item_count = 1;
    overlayInfo.surface_width = image.width();
    overlayInfo.surface_height = image.height();
    overlayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderOverlayItems(painter, overlayInfo, &hoverItem, 1,
                                             QRegion(image.rect()), &sceneInfo, &textItem, 1);
    painter.end();

    int underlineRows = 0;
    bool previousRowContainsBlue = false;
    for (int y = 0; y < image.height(); ++y) {
        const bool rowContainsBlue =
            imageRegionContainsSelectionBlue(image, QRect(0, y, image.width(), 1));
        if (rowContainsBlue && !previousRowContainsBlue) {
            ++underlineRows;
        }
        previousRowContainsBlue = rowContainsBlue;
    }
    require(underlineRows == 3,
            "multiline text hover feedback should draw one underline for every text line");
}

void compactSceneItemsOwnBorrowedPatchData() {
    QByteArray text = QByteArrayLiteral("owned text");
    std::vector<SnowArrowPoint> points{{1.0, 2.0}, {3.0, 4.0}};
    SnowSceneDisplayItem borrowed{};
    borrowed.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    borrowed.text_utf8 = text.constData();
    borrowed.text_utf8_len = static_cast<std::uint32_t>(text.size());
    borrowed.arrow_points = points.data();
    borrowed.arrow_point_count = static_cast<std::uint32_t>(points.size());

    SnowCanvasSceneItem owned(borrowed);
    text.fill('x');
    points.clear();

    require(snow_canvas_text::textFromSceneItem(owned) == QStringLiteral("owned text"),
            "owned scene item should outlive borrowed UTF-8 storage");
    require(owned.arrow_point_count == 2, "owned scene item should retain borrowed arrow points");
    requireNear(owned.arrow_points[1].x, 3.0, "owned arrow point x");
}

void adaptiveRepaintKeepsSparseRegionsSeparate() {
    const QRect clip(0, 0, 1000, 1000);
    QRegion sparse(QRect(10, 10, 20, 20));
    sparse += QRect(900, 900, 20, 20);
    const QRegion adaptive = snow_canvas_widget_repaint::adaptiveUpdateRegion(sparse, clip);
    require(adaptive.rectCount() > 1, "distant dirty regions should remain separate");
    require(!adaptive.contains(QPoint(500, 500)), "sparse repaint should not cover the gap");

    QRegion nearby(QRect(10, 10, 20, 20));
    nearby += QRect(32, 10, 20, 20);
    const QRegion coalesced = snow_canvas_widget_repaint::adaptiveUpdateRegion(nearby, clip);
    require(coalesced.rectCount() == 1, "nearby dirty regions should use their bounding rect");
}

void filterRendererClipsEffectAndPreservesContentAboveIt() {
    QImage image(QSize(100, 100), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowSceneDisplayItem below{};
    below.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    below.width = 80.0;
    below.height = 80.0;
    below.fill = SnowColorRgba8{255, 0, 0, 255};
    below.fill_style = SNOW_FILL_STYLE_SOLID;
    below.opacity = 1.0;

    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.opacity = 1.0;

    SnowSceneDisplayItem above = below;
    above.width = 10.0;
    above.height = 10.0;
    above.fill = SnowColorRgba8{0, 255, 0, 255};

    const SnowCanvasSceneItem items[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(filter),
        SnowCanvasSceneItem(above),
    };
    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 3;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        items,
        3,
        QRegion(image.rect()),
        nullptr,
        0,
    });
    painter.end();

    require(image.pixelColor(60, 50) == QColor(0, 255, 255),
            "inversion should affect content below inside the filter clip");
    require(image.pixelColor(85, 50) == QColor(255, 0, 0),
            "filter should not affect pixels outside its bounds");
    require(image.pixelColor(50, 50) == QColor(0, 255, 0),
            "content above the filter should remain unchanged");
}

void filterRendererAppliesToBackgroundContent() {
    QImage image(QSize(100, 100), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QImage background(image.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(255, 0, 0));

    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.opacity = 1.0;

    const SnowCanvasSceneItem items[] = {SnowCanvasSceneItem(filter)};
    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 1;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        items,
        1,
        QRegion(image.rect()),
        nullptr,
        0,
        &background,
    });
    painter.end();

    require(image.pixelColor(50, 50) == QColor(0, 255, 255),
            "a filter-only scene should transform its background content");
    require(image.pixelColor(85, 50) == QColor(255, 0, 0),
            "background content outside the filter should remain unchanged");
}

void adjacentSameTypeFiltersShareTheirPreGroupScene() {
    QImage image(QSize(80, 80), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowSceneDisplayItem below{};
    below.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    below.width = 60.0;
    below.height = 60.0;
    below.fill = SnowColorRgba8{255, 0, 0, 255};
    below.fill_style = SNOW_FILL_STYLE_SOLID;
    below.opacity = 1.0;
    SnowSceneDisplayItem inversion{};
    inversion.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    inversion.width = 40.0;
    inversion.height = 40.0;
    inversion.filter = snow_filter_render_spec_resolve(3, 1.0);
    inversion.opacity = 1.0;

    const SnowCanvasSceneItem items[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(inversion),
        SnowCanvasSceneItem(inversion),
    };
    SceneDisplayInfo displayInfo{};
    displayInfo.item_count = 3;
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    painter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, items, 3, QRegion(image.rect()), nullptr, 0});
    painter.end();

    require(image.pixelColor(40, 40) == QColor(0, 255, 255),
            "overlapping adjacent same-type filters should sample one pre-group scene");
    const snow_canvas_renderer::FilterRenderDiagnostics grouped =
        snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(grouped.recorderCount == 1 && grouped.filterLayerCount == 1 &&
                grouped.originalFilterCount == 2 && grouped.effectDispatchCount == 1 &&
                grouped.batchedFilterCount == 1 && grouped.maskPixelCount == 0 &&
                grouped.opaqueRectDispatchCount == 1,
            "same-effect filters should share one direct effect dispatch");
    image.fill(Qt::transparent);
    QPainter cachedPainter(&image);
    cachedPainter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &cachedPainter, &displayInfo, items, 3, QRegion(image.rect()), nullptr, 0});
    cachedPainter.end();
    const snow_canvas_renderer::FilterRenderDiagnostics cached =
        snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(cached.usedFilterPath && cached.workingSurfacePixelCount <= 80u * 80u,
            "an unchanged filter render should stay within the exposed surface bounds");

    SnowSceneDisplayItem offscreen = inversion;
    offscreen.center_x = 5000.0;
    const SnowCanvasSceneItem culledItems[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(offscreen),
    };
    image.fill(Qt::transparent);
    QPainter culledPainter(&image);
    culledPainter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &culledPainter,
        &displayInfo,
        culledItems,
        2,
        QRegion(image.rect()),
        nullptr,
        0,
    });
    culledPainter.end();
    const snow_canvas_renderer::FilterRenderDiagnostics culled =
        snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(culled.recorderCount == 0 && culled.layerCount == 0 && culled.filterPassCount == 0,
            "a wholly offscreen filter should stay on the zero-pass direct path");

    SnowSceneDisplayItem mosaic = inversion;
    mosaic.filter = snow_filter_render_spec_resolve(0, 0.5);
    const SnowCanvasSceneItem mosaicItems[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(mosaic),
    };
    image.fill(Qt::transparent);
    QPainter mosaicPainter(&image);
    mosaicPainter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &mosaicPainter,
        &displayInfo,
        mosaicItems,
        2,
        QRegion(image.rect()),
        nullptr,
        0,
    });
    mosaicPainter.end();
    require(image.pixelColor(40, 40) == QColor(255, 0, 0),
            "the CPU mosaic fallback should preserve visible uniform source content");
    require(snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread().filterPassCount == 1,
            "the CPU mosaic fallback should report one completed filter pass");

    SnowSceneDisplayItem shiftedMosaic = mosaic;
    shiftedMosaic.center_x = 100.0;
    shiftedMosaic.center_y = 100.0;
    SnowSceneDisplayItem shiftedBelow = below;
    shiftedBelow.center_x = 100.0;
    shiftedBelow.center_y = 100.0;
    const SnowCanvasSceneItem shiftedMosaicItems[] = {
        SnowCanvasSceneItem(shiftedBelow),
        SnowCanvasSceneItem(shiftedMosaic),
    };
    SceneDisplayInfo shiftedDisplayInfo = displayInfo;
    shiftedDisplayInfo.camera_center_x = 100.0;
    shiftedDisplayInfo.camera_center_y = 100.0;
    image.fill(Qt::transparent);
    QPainter shiftedMosaicPainter(&image);
    shiftedMosaicPainter.setClipRect(image.rect());
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &shiftedMosaicPainter,
        &shiftedDisplayInfo,
        shiftedMosaicItems,
        2,
        QRegion(image.rect()),
        nullptr,
        0,
    });
    shiftedMosaicPainter.end();
    require(snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread().filterPassCount == 1,
            "mosaic rendering should tolerate a negative tile origin");
}

bool hasVisiblePixel(const QImage& image) {
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(image.pixel(x, y)) > 0) {
                return true;
            }
        }
    }
    return false;
}

void watermarkRendererIsViewportAnchoredAndSkipsLowAlpha() {
    snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    const std::size_t buildsBefore =
        snow_canvas_renderer::watermarkLayoutCacheBuildCountForCurrentThread();
    WatermarkDisplayInfo info{};
    info.surface_width = 320;
    info.surface_height = 180;
    info.watermark_color = SnowColorRgba8{20, 40, 60, 255};
    const QByteArray text("DRAFT");
    std::copy(text.begin(), text.end(), info.watermark_text.begin());
    info.watermark_text_len = static_cast<std::uint16_t>(text.size());
    info.watermark_font_size = 21;
    info.watermark_gap = 40;
    info.watermark_angle = 30;
    info.watermark_opacity = 0.5;
    QImage first(320, 180, QImage::Format_ARGB32_Premultiplied);
    first.fill(Qt::transparent);
    QPainter firstPainter(&first);
    snow_canvas_renderer::renderWatermark(firstPainter, info);
    firstPainter.end();
    const std::size_t buildsAfterFirst =
        snow_canvas_renderer::watermarkLayoutCacheBuildCountForCurrentThread();
    require(buildsAfterFirst == buildsBefore + 1,
            "first visible watermark render should build its text layout and tile once");
    const snow_canvas_renderer::WatermarkRenderDiagnostics firstDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(firstDiagnostics.renderCallCount == 1 && firstDiagnostics.shapeMissCount == 1 &&
                firstDiagnostics.unitMissCount == 1 && firstDiagnostics.tintBuildCount == 1 &&
                firstDiagnostics.selectedStrategy ==
                    snow_canvas_renderer::WatermarkRenderStrategy::SparseImage &&
                firstDiagnostics.submittedFragmentCount > 0 &&
                firstDiagnostics.fallbackGlyphDrawCount == 0,
            "a cold watermark render should report shaping, rasterization, tint, and composition");

    WatermarkDisplayInfo secondCanvasInfo = info;
    secondCanvasInfo.surface_width = 640;
    secondCanvasInfo.surface_height = 360;
    QImage secondCanvas(640, 360, QImage::Format_ARGB32_Premultiplied);
    secondCanvas.fill(Qt::transparent);
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QPainter secondCanvasPainter(&secondCanvas);
    snow_canvas_renderer::renderWatermark(secondCanvasPainter, secondCanvasInfo);
    secondCanvasPainter.end();
    const snow_canvas_renderer::WatermarkRenderDiagnostics reusedDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(reusedDiagnostics.shapeHitCount == 1 && reusedDiagnostics.unitHitCount == 1 &&
                reusedDiagnostics.shapeMissCount == 0 && reusedDiagnostics.unitMissCount == 0 &&
                reusedDiagnostics.tintBuildCount == 0,
            "multiple canvases should reuse the process-wide shaped and tinted unit");
    const QRect partialArea(90, 50, 140, 80);
    QImage partial(320, 180, QImage::Format_ARGB32_Premultiplied);
    partial.fill(Qt::transparent);
    QPainter partialPainter(&partial);
    snow_canvas_renderer::renderWatermark(partialPainter, info, partialArea);
    partialPainter.end();
    require(hasVisiblePixel(partial.copy(partialArea)),
            "a partial watermark area should contain visible watermark pixels");
    QImage outsidePartial = partial;
    {
        QPainter outsidePainter(&outsidePartial);
        outsidePainter.setCompositionMode(QPainter::CompositionMode_Source);
        outsidePainter.fillRect(partialArea, Qt::transparent);
    }
    require(!hasVisiblePixel(outsidePartial),
            "a partial watermark area must clip every watermark pixel outside it");

    info.camera_center_x = 1000;
    info.camera_center_y = -500;
    QImage second(320, 180, QImage::Format_ARGB32_Premultiplied);
    second.fill(Qt::transparent);
    QPainter secondPainter(&second);
    snow_canvas_renderer::renderWatermark(secondPainter, info);
    secondPainter.end();
    require(first == second, "camera pan must not move the selection-anchored watermark");
    require(snow_canvas_renderer::watermarkLayoutCacheBuildCountForCurrentThread() ==
                buildsAfterFirst,
            "camera changes should not rebuild viewport-anchored watermark text layout");

    info.watermark_color = SnowColorRgba8{180, 30, 90, 255};
    info.watermark_angle = -48;
    info.watermark_opacity = 0.7;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage retinted(320, 180, QImage::Format_ARGB32_Premultiplied);
    retinted.fill(Qt::transparent);
    QPainter retintedPainter(&retinted);
    snow_canvas_renderer::renderWatermark(retintedPainter, info);
    retintedPainter.end();
    require(
        snow_canvas_renderer::watermarkLayoutCacheBuildCountForCurrentThread() == buildsAfterFirst,
        "color, opacity, and angle changes should reuse watermark text layout and tile geometry");
    const snow_canvas_renderer::WatermarkRenderDiagnostics retintDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(retintDiagnostics.shapeHitCount == 1 && retintDiagnostics.unitHitCount == 1 &&
                retintDiagnostics.unitMissCount == 0 && retintDiagnostics.tintBuildCount == 1 &&
                retintDiagnostics.selectedStrategy !=
                    snow_canvas_renderer::WatermarkRenderStrategy::None,
            "color and opacity changes should rebuild only the tinted watermark unit");

    info.watermark_angle = 12;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage rerotated(320, 180, QImage::Format_ARGB32_Premultiplied);
    rerotated.fill(Qt::transparent);
    QPainter rerotatedPainter(&rerotated);
    snow_canvas_renderer::renderWatermark(rerotatedPainter, info);
    rerotatedPainter.end();
    const snow_canvas_renderer::WatermarkRenderDiagnostics angleDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(angleDiagnostics.shapeHitCount == 1 && angleDiagnostics.unitHitCount == 1 &&
                angleDiagnostics.unitMissCount == 0 && angleDiagnostics.tintBuildCount == 0 &&
                angleDiagnostics.selectedStrategy !=
                    snow_canvas_renderer::WatermarkRenderStrategy::None,
            "angle-only changes should reuse every watermark cache layer");

    info.watermark_gap = 120;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage regapped(320, 180, QImage::Format_ARGB32_Premultiplied);
    regapped.fill(Qt::transparent);
    QPainter regappedPainter(&regapped);
    snow_canvas_renderer::renderWatermark(regappedPainter, info);
    regappedPainter.end();
    const auto gapDiagnostics = snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(gapDiagnostics.unitHitCount == 1 && gapDiagnostics.unitMissCount == 0 &&
                gapDiagnostics.tintBuildCount == 0,
            "gap-only changes should reuse shaping, alpha, and tint unit data");

    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage dprImage(QSize(480, 270), QImage::Format_ARGB32_Premultiplied);
    dprImage.setDevicePixelRatio(1.5);
    dprImage.fill(Qt::transparent);
    QPainter dprPainter(&dprImage);
    snow_canvas_renderer::renderWatermark(dprPainter, info);
    dprPainter.end();
    const auto dprDiagnostics = snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(dprDiagnostics.shapeHitCount == 1 && dprDiagnostics.unitMissCount == 1,
            "fractional DPR should reuse shaping while building a distinct physical unit");

    const std::size_t fallbacksBefore =
        snow_canvas_renderer::watermarkDirectFallbackCountForCurrentThread();
    const QByteArray oversizedText(255, 'W');
    std::copy(oversizedText.begin(), oversizedText.end(), info.watermark_text.begin());
    info.watermark_text_len = static_cast<std::uint16_t>(oversizedText.size());
    info.watermark_font_size = 42;
    info.watermark_gap = 10;
    info.watermark_angle = 0;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage oversized(320, 180, QImage::Format_ARGB32_Premultiplied);
    oversized.fill(Qt::transparent);
    QPainter oversizedPainter(&oversized);
    snow_canvas_renderer::renderWatermark(oversizedPainter, info);
    oversizedPainter.end();
    const snow_canvas_renderer::WatermarkRenderDiagnostics segmentedDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(snow_canvas_renderer::watermarkDirectFallbackCountForCurrentThread() ==
                    fallbacksBefore &&
                segmentedDiagnostics.selectedStrategy ==
                    snow_canvas_renderer::WatermarkRenderStrategy::SegmentedSparse &&
                segmentedDiagnostics.segmentedChunkCount > 0,
            "a wide unit should render as bounded overlapping chunks without glyph fallback");

    info.watermark_text.fill(0);
    info.watermark_text[0] = 'W';
    info.watermark_text_len = 1;
    info.watermark_font_size = 2000;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage fallback(320, 180, QImage::Format_ARGB32_Premultiplied);
    fallback.fill(Qt::transparent);
    QPainter fallbackPainter(&fallback);
    snow_canvas_renderer::renderWatermark(fallbackPainter, info);
    fallbackPainter.end();
    const auto fallbackDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(snow_canvas_renderer::watermarkDirectFallbackCountForCurrentThread() ==
                    fallbacksBefore + 1 &&
                fallbackDiagnostics.selectedStrategy ==
                    snow_canvas_renderer::WatermarkRenderStrategy::GlyphFallback &&
                fallbackDiagnostics.fallbackGlyphDrawCount > 0,
            "a glyph exceeding the chunk dimension should use clipped glyph-run fallback");
    info.watermark_opacity = 0.003;
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    QImage hidden(320, 180, QImage::Format_ARGB32_Premultiplied);
    hidden.fill(Qt::transparent);
    QPainter hiddenPainter(&hidden);
    snow_canvas_renderer::renderWatermark(hiddenPainter, info);
    hiddenPainter.end();
    require(!hasVisiblePixel(hidden),
            "effective alpha below the visibility threshold should render nothing");
    const snow_canvas_renderer::WatermarkRenderDiagnostics hiddenDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(hiddenDiagnostics.renderCallCount == 1 && hiddenDiagnostics.earlyExitCount == 1 &&
                hiddenDiagnostics.selectedStrategy ==
                    snow_canvas_renderer::WatermarkRenderStrategy::None,
            "hidden watermarks should report a cheap early exit");

    snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
    snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
    for (int index = 0; index < 24; ++index) {
        WatermarkDisplayInfo cacheEntryInfo = info;
        const QByteArray cacheText = QStringLiteral("CACHE %1").arg(index).toUtf8();
        std::copy(cacheText.begin(), cacheText.end(), cacheEntryInfo.watermark_text.begin());
        cacheEntryInfo.watermark_text_len = static_cast<std::uint16_t>(cacheText.size());
        cacheEntryInfo.watermark_font_size = 18;
        cacheEntryInfo.watermark_opacity = 0.5;
        QImage cacheImage(96, 64, QImage::Format_ARGB32_Premultiplied);
        cacheImage.fill(Qt::transparent);
        QPainter cachePainter(&cacheImage);
        snow_canvas_renderer::renderWatermark(cachePainter, cacheEntryInfo);
        cachePainter.end();
    }
    const snow_canvas_renderer::WatermarkRenderDiagnostics evictionDiagnostics =
        snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
    require(evictionDiagnostics.cacheEvictionCount > 0 &&
                snow_canvas_renderer::watermarkPatternCacheEntryCountForCurrentThread() <= 8 &&
                snow_canvas_renderer::watermarkPatternCacheBytesForCurrentThread() <=
                    16u * 1024u * 1024u,
            "watermark pattern cache should evict within its entry and byte bounds");
}

void watermarkPreviewCoalescesAndCommitCancelsQueuedPreview() {
    SnowCanvasWidget canvas;
    int appliedCount = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::watermarkPreviewApplied,
                     [&appliedCount]() { ++appliedCount; });

    SnowCanvasWatermarkConfig first;
    first.text = QStringLiteral("FIRST");
    SnowCanvasWatermarkConfig latest = first;
    latest.text = QStringLiteral("LATEST");
    latest.angle = 72.0;
    canvas.previewCanvasWatermarkConfig(first);
    require(appliedCount == 1, "the first watermark preview should apply synchronously");
    canvas.previewCanvasWatermarkConfig(latest);
    canvas.previewCanvasWatermarkConfig(latest);
    require(appliedCount == 1,
            "later preview writes should coalesce until the refresh-paced callback");
    QElapsedTimer previewWait;
    previewWait.start();
    while (appliedCount < 2 && previewWait.elapsed() < 100) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    require(appliedCount == 2,
            "the refresh-paced callback should deliver the latest pending preview once");

    SnowCanvasWatermarkConfig stale = latest;
    stale.text = QStringLiteral("STALE");
    SnowCanvasWatermarkConfig committed = latest;
    committed.text = QStringLiteral(" COMMITTED ");
    canvas.previewCanvasWatermarkConfig(stale);
    require(canvas.setCanvasWatermarkConfig(committed),
            "watermark commit should succeed while a preview is queued");
    QCoreApplication::processEvents();
    require(appliedCount == 2,
            "a persistent watermark commit should cancel its queued transient preview");
    require(canvas.canvasWatermarkConfig().text == QStringLiteral("COMMITTED"),
            "the committed normalized watermark should remain authoritative");

    {
        auto destroyedWithPendingPreview = std::make_unique<SnowCanvasWidget>();
        destroyedWithPendingPreview->previewCanvasWatermarkConfig(first);
        destroyedWithPendingPreview->previewCanvasWatermarkConfig(latest);
        destroyedWithPendingPreview.reset();
        QElapsedTimer destructionWait;
        destructionWait.start();
        while (destructionWait.elapsed() < 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
    }
}

void watermarkWorkerRenderingMatchesGuiWithColdCache() {
    WatermarkDisplayInfo info{};
    info.surface_width = 640;
    info.surface_height = 360;
    info.watermark_color = SnowColorRgba8{20, 80, 140, 255};
    info.watermark_font_size = 72;
    info.watermark_gap = 56;
    info.watermark_angle = 24;
    info.watermark_opacity = 0.5;

    const auto render = [&](snow_canvas_renderer::WatermarkRenderPurpose purpose) {
        QImage image(1280, 720, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.scale(2.0, 2.0);
        snow_canvas_renderer::WatermarkPatternRenderer::render(
            painter, {info, QRectF(0, 0, 640, 360), QRectF(0, 0, 640, 360),
                      QRegion(QRect(0, 0, 640, 360)), painter.deviceTransform(), purpose});
        painter.end();
        return image;
    };
    const QByteArray tallWatermark = QByteArrayLiteral("Tall\n\nSecond\n\nThird\n\nFourth\n\nEnd");
    const QByteArray oversizedWatermark = QByteArrayLiteral("WWWWWWWWWW\n").repeated(20);
    for (const QByteArray& text :
         {QByteArrayLiteral("EXPORT"), tallWatermark, oversizedWatermark}) {
        std::copy(text.begin(), text.end(), info.watermark_text.begin());
        info.watermark_text_len = static_cast<std::uint16_t>(text.size());
        const bool multiline = text.contains('\n');
        info.watermark_font_size = text == oversizedWatermark ? 180.0 : 72.0;
        info.watermark_bold = multiline;
        info.watermark_italic = multiline;
        info.watermark_horizontal_align =
            multiline ? SNOW_WATERMARK_ALIGN_RIGHT : SNOW_WATERMARK_ALIGN_CENTER;
        snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
        snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
        const QImage expected = render(snow_canvas_renderer::WatermarkRenderPurpose::Widget);
        if (text == tallWatermark) {
            const auto diagnostics =
                snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
            require(diagnostics.selectedStrategy ==
                        snow_canvas_renderer::WatermarkRenderStrategy::SegmentedSparse,
                    "a tall watermark should use raster chunks");
        } else if (text == oversizedWatermark) {
            const auto diagnostics =
                snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
            require(diagnostics.selectedStrategy ==
                            snow_canvas_renderer::WatermarkRenderStrategy::GlyphFallback &&
                        diagnostics.tintBuildCount == 0 &&
                        snow_canvas_renderer::watermarkPatternCacheBytesForCurrentThread() == 0,
                    "a watermark exceeding the raster budget should draw without cached images");
            snow_canvas_renderer::resetWatermarkRenderDiagnosticsForCurrentThread();
            require(render(snow_canvas_renderer::WatermarkRenderPurpose::Widget) == expected,
                    "repainting an oversized watermark should produce the same pixels");
            const auto repaint = snow_canvas_renderer::watermarkRenderDiagnosticsForCurrentThread();
            require(repaint.unitHitCount == 1 && repaint.unitMissCount == 0,
                    "repainting an oversized watermark should reuse its cached layout");
        }
        snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
        QImage actual;
        std::atomic<bool> completed{false};
        std::thread worker([&]() {
            actual = render(snow_canvas_renderer::WatermarkRenderPurpose::ImageExport);
            completed.store(true, std::memory_order_release);
        });
        while (!completed.load(std::memory_order_acquire)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QThread::msleep(1);
        }
        worker.join();
        require(hasVisiblePixel(expected) && actual == expected,
                "cold-cache worker export must preserve the GUI watermark's size and appearance");
    }
}

void watermarkAlignsLinesWithinTheBlock() {
    const QSize size(360, 240);
    WatermarkDisplayInfo info;
    info.surface_width = size.width();
    info.surface_height = size.height();
    info.watermark_color = SnowColorRgba8{0, 0, 0, 255};
    info.watermark_font_size = 22.0;
    info.watermark_opacity = 1.0;
    info.watermark_angle = 0.0;
    info.watermark_gap = 200.0;
    const QByteArray text("MMMMM\n\nM");
    std::copy(text.begin(), text.end(), info.watermark_text.begin());
    info.watermark_text_len = static_cast<std::uint16_t>(text.size());
    const auto render = [&] {
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        snow_canvas_renderer::renderWatermark(painter, info);
        painter.end();
        return image;
    };
    const auto lineBounds = [](const QImage& image) {
        QVector<QRect> lines;
        bool newLine = true;
        for (int y = image.height() / 2; y < image.height(); ++y) {
            QRect row;
            for (int x = image.width() / 2; x < image.width(); ++x) {
                if (qAlpha(image.pixel(x, y)) > 32) {
                    row = row.united(QRect(x, y, 1, 1));
                }
            }
            if (row.isEmpty()) {
                newLine = true;
            } else if (newLine) {
                lines.append(row);
                newLine = false;
            } else {
                lines.last() = lines.last().united(row);
            }
        }
        require(lines.size() == 2 && lines[1].top() - lines[0].bottom() > 20,
                "the repeated watermark block should contain two ink lines with a blank line");
        return lines;
    };
    info.watermark_horizontal_align = SNOW_WATERMARK_ALIGN_LEFT;
    const auto left = lineBounds(render());
    require(qAbs(left[0].left() - left[1].left()) <= 1, "left alignment should align line starts");
    info.watermark_horizontal_align = SNOW_WATERMARK_ALIGN_CENTER;
    const QImage regular = render();
    const auto center = lineBounds(regular);
    require(qAbs(center[0].center().x() - center[1].center().x()) <= 1,
            "center alignment should center the shorter line");
    info.watermark_horizontal_align = SNOW_WATERMARK_ALIGN_RIGHT;
    const auto right = lineBounds(render());
    require(qAbs(right[0].right() - right[1].right()) <= 1,
            "right alignment should align line ends");

    info.watermark_horizontal_align = SNOW_WATERMARK_ALIGN_CENTER;
    info.watermark_bold = true;
    const QImage bold = render();
    info.watermark_italic = true;
    const QImage boldItalic = render();
    require(bold != regular && boldItalic != bold && hasVisiblePixel(boldItalic),
            "font emphasis should change the glyphs and invalidate the cached layout");
}

void watermarkDraftPreviewUsesResolvedTemplateText() {
    SnowCanvasWidget canvas;
    canvas.resize(320, 200);
    canvas.show();
    QCoreApplication::processEvents();
    SnowCanvasWatermarkConfig committed;
    committed.text = QStringLiteral("Original");
    committed.templateValue = QStringLiteral("Header\n{text}↵{YYYY}");
    committed.templateApplicationTime = SnowCanvasWatermarkTemplateApplicationTime{2026, 1, 1};
    committed.angle = 0.0;
    committed.opacity = 1.0;
    committed.fontSize = 28.0;
    committed.bold = true;
    committed.italic = true;
    require(canvas.setCanvasWatermarkConfig(committed), "set a templated watermark");
    const QImage before = canvas.grab().toImage();

    auto draft = committed;
    draft.text = QStringLiteral("Draft\nLine 2");
    canvas.previewCanvasWatermarkConfig(draft);
    const QImage preview = canvas.grab().toImage();
    require(canvas.canvasWatermarkConfig() == committed && preview != before,
            "draft preview should paint the edited text without committing it");
    canvas.previewCanvasWatermarkConfig(committed);
    require(canvas.grab().toImage() == before, "reverting a draft should clear its preview");
    require(canvas.commitStyleEdit(SnowCanvasWatermarkEdit{draft, SnowCanvasWatermarkText, true}) &&
                canvas.grab().toImage() == preview,
            "the draft and committed watermark should use identical template text and styling");
}

void watermarkPreviewMatchesExportAtDisplayScale() {
    WatermarkDisplayInfo info{};
    info.watermark_color = SnowColorRgba8{20, 80, 140, 255};
    const QByteArray text("EXPORT");
    std::copy(text.begin(), text.end(), info.watermark_text.begin());
    info.watermark_text_len = static_cast<std::uint16_t>(text.size());
    info.watermark_font_size = 72;
    info.watermark_gap = 56;
    info.watermark_angle = 24;
    info.watermark_opacity = 0.5;
    const auto render = [&](double displayScale,
                            snow_canvas_renderer::WatermarkRenderPurpose purpose, bool offset) {
        const QRect selection(offset ? QPoint(80, 60) : QPoint(), QSize(640, 360));
        QImage image(offset ? QSize(800, 480) : selection.size(),
                     QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.scale(displayScale, displayScale);
        info.camera_zoom = 1.0 / displayScale;
        const QRectF surface(0, 0, image.width() / displayScale, image.height() / displayScale);
        const QRectF bounds(QPointF(selection.topLeft()) / displayScale,
                            QSizeF(selection.size()) / displayScale);
        snow_canvas_renderer::WatermarkPatternRenderer::render(
            painter, {info, surface, bounds, QRegion(bounds.toAlignedRect()),
                      painter.deviceTransform(), purpose});
        painter.end();
        return image.copy(selection);
    };
    for (double fontSize : {12.0, 36.0, 72.0}) {
        info.watermark_font_size = fontSize;
        for (double gap : {10.0, 56.0, 200.0}) {
            info.watermark_gap = gap;
            for (double angle : {0.0, 24.0, -48.0}) {
                info.watermark_angle = angle;
                for (bool offset : {false, true}) {
                    const QImage expected = render(
                        1.0, snow_canvas_renderer::WatermarkRenderPurpose::ImageExport, offset);
                    if (offset && angle == 0.0) {
                        require(
                            expected ==
                                render(1.0,
                                       snow_canvas_renderer::WatermarkRenderPurpose::ImageExport,
                                       false),
                            "moving the selection must preserve watermark anchoring and clipping");
                    }
                    for (double displayScale : {0.5, 1.0, 1.25, 1.5, 2.0}) {
                        const QImage actual =
                            render(displayScale,
                                   snow_canvas_renderer::WatermarkRenderPurpose::Widget, offset);
                        require(actual == expected, "preview and export must retain watermark size "
                                                    "and spacing across DPI and zoom");
                    }
                }
            }
        }
    }
}

void watermarkCacheSupportsConcurrentImagesAndGuiPixmapLifecycle() {
    snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread();
    WatermarkDisplayInfo info{};
    info.surface_width = 320;
    info.surface_height = 180;
    info.watermark_color = SnowColorRgba8{20, 80, 140, 255};
    const QByteArray text("CONCURRENT");
    std::copy(text.begin(), text.end(), info.watermark_text.begin());
    info.watermark_text_len = static_cast<std::uint16_t>(text.size());
    info.watermark_font_size = 20;
    info.watermark_gap = 32;
    info.watermark_angle = 24;
    info.watermark_opacity = 0.5;

    std::atomic<bool> rendered{true};
    std::atomic<int> completedWorkers{0};
    std::vector<std::thread> workers;
    workers.reserve(4);
    for (int workerIndex = 0; workerIndex < 4; ++workerIndex) {
        workers.emplace_back([info, workerIndex, &rendered, &completedWorkers]() mutable {
            info.watermark_angle += workerIndex;
            for (int iteration = 0; iteration < 12; ++iteration) {
                QImage image(320, 180, QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                snow_canvas_renderer::renderWatermark(painter, info);
                painter.end();
                bool visible = false;
                for (int y = 0; y < image.height() && !visible; ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        if (qAlpha(image.pixel(x, y)) != 0) {
                            visible = true;
                            break;
                        }
                    }
                }
                if (!visible) {
                    rendered.store(false, std::memory_order_relaxed);
                }
            }
            completedWorkers.fetch_add(1, std::memory_order_release);
        });
    }
    while (completedWorkers.load(std::memory_order_acquire) < 4) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    require(rendered.load(std::memory_order_relaxed) &&
                snow_canvas_renderer::watermarkPatternCacheEntryCountForCurrentThread() <= 8 &&
                snow_canvas_renderer::watermarkPatternCacheBytesForCurrentThread() <=
                    16u * 1024u * 1024u,
            "concurrent image rendering should share a bounded, complete process cache");

    QImage widgetTarget(320, 180, QImage::Format_ARGB32_Premultiplied);
    widgetTarget.fill(Qt::transparent);
    QPainter widgetPainter(&widgetTarget);
    snow_canvas_renderer::WatermarkPatternRenderer::render(
        widgetPainter, snow_canvas_renderer::WatermarkRenderRequest{
                           info,
                           QRectF(0, 0, 320, 180),
                           QRectF(0, 0, 320, 180),
                           QRegion(QRect(0, 0, 320, 180)),
                           widgetPainter.deviceTransform(),
                           snow_canvas_renderer::WatermarkRenderPurpose::Widget,
                       });
    widgetPainter.end();
    std::thread eviction(
        []() { snow_canvas_renderer::resetWatermarkRenderCacheForCurrentThread(); });
    eviction.join();
    QCoreApplication::processEvents();
    require(snow_canvas_renderer::watermarkPatternCacheEntryCountForCurrentThread() == 0,
            "worker eviction should release GUI mirrors through the GUI event queue");
}

void watermarkIsIncludedInRuntimeExport() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    SnowCanvasWatermarkConfig config;
    config.text = QStringLiteral("EXPORT");
    config.color = Qt::black;
    config.fontSize = 18.0;
    config.angle = 0.0;
    config.gap = 10.0;
    config.opacity = 1.0;
    require(canvas.setCanvasWatermarkConfig(config),
            "the export test should configure a visible watermark");

    const QRectF selection(-60.0, -40.0, 120.0, 80.0);
    QImage background(120, 80, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    const QImage output = runtime.renderToImage(selection, background.size(),
                                                {CanvasExportSource{background, selection}});
    require(!output.isNull(), "a valid runtime export should produce an image");
    require(output.format() == QImage::Format_ARGB32_Premultiplied,
            "runtime export should return its premultiplied working surface directly");

    bool hasWatermarkPixel = false;
    for (int y = 0; y < output.height() && !hasWatermarkPixel; ++y) {
        for (int x = 0; x < output.width(); ++x) {
            if (output.pixelColor(x, y).lightness() < 240) {
                hasWatermarkPixel = true;
                break;
            }
        }
    }
    require(hasWatermarkPixel,
            "runtime export should composite the configured watermark over its sources");

    QByteArray encoded;
    QBuffer buffer(&encoded);
    require(buffer.open(QIODevice::WriteOnly) && output.save(&buffer, "PNG"),
            "callers should be able to save the premultiplied export without conversion");
    const QImage decoded = QImage::fromData(encoded, "PNG");
    require(!decoded.isNull() && decoded.size() == output.size(),
            "a saved premultiplied export should decode with its dimensions intact");

    QImage pinned = output;
    const QColor originalCorner = output.pixelColor(0, 0);
    {
        QPainter stylePainter(&pinned);
        stylePainter.fillRect(QRect(0, 0, 4, 4), Qt::red);
    }
    require(output.pixelColor(0, 0) == originalCorner && pinned.pixelColor(0, 0) != originalCorner,
            "styling a pinned export copy should detach without mutating the returned image");
    QImage repainted(output.size(), QImage::Format_ARGB32_Premultiplied);
    repainted.fill(Qt::transparent);
    {
        QPainter repaintPainter(&repainted);
        repaintPainter.drawImage(QPoint(0, 0), output);
    }
    require(!repainted.isNull() && repainted.pixelColor(0, 0).alpha() > 0,
            "the returned premultiplied export should repaint through a normal Qt painter");
}

void freeDrawMoveBurstsAreFrameBounded() {
    SnowCanvasWidget canvas;
    canvas.resize(320, 240);
    require(canvas.setCanvasTool(SnowCanvasTool::FreeDraw),
            "free-draw batching test should activate the tool");
    quint32 observedInputCount = 0;
    quint32 observedDispatchCount = 0;
    int batchCount = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::freeDrawMoveBatchProcessed,
                     [&observedInputCount, &observedDispatchCount,
                      &batchCount](quint32 inputCount, quint32 dispatchedCount) {
                         observedInputCount = inputCount;
                         observedDispatchCount = dispatchedCount;
                         ++batchCount;
                     });

    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, QPointF(20.0, 120.0), Qt::LeftButton,
                         Qt::LeftButton);
    for (int index = 0; index < 240; ++index) {
        sendCanvasMouseEvent(canvas, QEvent::MouseMove, QPointF(20.0 + index, 120.0 + (index % 7)),
                             Qt::NoButton, Qt::LeftButton,
                             (index >= 80 && index < 160) ? Qt::ShiftModifier : Qt::NoModifier);
    }
    require(batchCount == 0,
            "free-draw move bursts should remain queued until the event-loop frame boundary");
    QElapsedTimer batchWait;
    batchWait.start();
    while (batchCount == 0 && batchWait.elapsed() < 100) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    require(batchCount == 1 && observedInputCount == 240 && observedDispatchCount == 96,
            "one free-draw frame should uniformly reduce a burst to the 96-sample cap");

    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, QPointF(280.0, 120.0), Qt::LeftButton,
                         Qt::NoButton);
}

void eraserMoveBurstsUseTheLatestSamplePerFrame() {
    SnowCanvasWidget canvas;
    canvas.resize(320, 240);
    require(canvas.setCanvasTool(SnowCanvasTool::Eraser),
            "eraser frame test should activate the tool");
    int processedFrames = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::eraserMoveFrameProcessed,
                     [&processedFrames]() { ++processedFrames; });

    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, QPointF(20.0, 120.0), Qt::LeftButton,
                         Qt::LeftButton);
    for (int index = 0; index < 120; ++index) {
        sendCanvasMouseEvent(canvas, QEvent::MouseMove, QPointF(20.0 + index, 120.0), Qt::NoButton,
                             Qt::LeftButton);
    }
    require(processedFrames == 0,
            "eraser move bursts should wait for the frame-aligned dispatcher");
    QCoreApplication::processEvents();
    require(processedFrames == 1,
            "one event-loop frame should process only the latest queued eraser move");
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, QPointF(160.0, 120.0), Qt::LeftButton,
                         Qt::NoButton);
}

// Keep this reference independent of the retained renderer.
void drawUncachedTextPhase(QPainter& painter, const SnowSceneDisplayItem& item,
                           const QFont& baseFont, const QRectF& localRect, double zoom, int phase) {
    const QString text = snow_canvas_text::textFromSceneItem(item);
    auto layout =
        snow_canvas_text_layout::createDocumentLayout(item, baseFont, zoom, text, phase == 0);
    auto& document = layout.textDocument();
    std::optional<QTextCursor> cursor;
    if (phase != 0) {
        cursor.emplace(&document);
        cursor->select(QTextCursor::Document);
        QTextCharFormat format;
        if (phase == 1) {
            format.setForeground(QBrush(QColor(item.text_color.r, item.text_color.g,
                                               item.text_color.b, item.text_color.a)));
        } else {
            QPen outline(QColor(item.stroke.r, item.stroke.g, item.stroke.b, item.stroke.a),
                         item.stroke_width / layout.documentToCanvasScale, Qt::SolidLine,
                         Qt::RoundCap, Qt::RoundJoin);
            outline.setMiterLimit(2.0);
            format.setTextOutline(outline);
            format.setForeground(QBrush(Qt::transparent));
        }
        cursor->mergeCharFormat(format);
    }
    painter.save();
    painter.translate(localRect.left(), localRect.top() + layout.topOffset);
    painter.scale(layout.documentToViewScale(), layout.documentToViewScale());
    if (phase == 0) {
        const auto outset = snow_scene_text_fill_outset(&item);
        const double scale = 1.0 / layout.documentToCanvasScale;
        const double radius =
            qMax(qMax(item.corner_radii.top_left, item.corner_radii.top_right),
                 qMax(item.corner_radii.bottom_left, item.corner_radii.bottom_right)) *
            scale;
        painter.setPen(Qt::NoPen);
        for (auto block = document.begin(); block.isValid(); block = block.next()) {
            const auto* lines = block.layout();
            if (lines == nullptr) {
                continue;
            }
            const auto blockRect = document.documentLayout()->blockBoundingRect(block);
            for (int index = 0; index < lines->lineCount(); ++index) {
                const auto line = lines->lineAt(index);
                if (!line.isValid()) {
                    continue;
                }
                auto rect = line.naturalTextRect().translated(blockRect.topLeft());
                rect.setWidth(qMax(1.0, rect.width()));
                const double bottom = index + 1 == lines->lineCount()
                                          ? blockRect.bottom()
                                          : blockRect.top() + lines->lineAt(index + 1).y();
                rect.setBottom(qMax(rect.top() + 1.0, bottom));
                rect.adjust(-outset.x * scale, -outset.y * scale, outset.x * scale,
                            outset.y * scale);
                QPainterPath path;
                const double clamped = qMin(radius, qMin(rect.width(), rect.height()) / 2.0);
                if (clamped > 0.0) {
                    path.addRoundedRect(rect, clamped, clamped);
                } else {
                    path.addRect(rect);
                }
                snow_canvas_fill_render::drawTextBackgroundFill(
                    painter, path, item.fill, item.fill_style, item.font_size, scale);
            }
        }
    } else {
        QAbstractTextDocumentLayout::PaintContext context;
        painter.save();
        // Glyphs and outlines may extend past every document edge. Let Qt paint
        // their complete footprint, independently of the production draw helper.
        document.documentLayout()->draw(&painter, context);
        painter.restore();
    }
    painter.restore();
}

QImage renderTextCacheSample(const SnowSceneDisplayItem& item, const QFont& font, double zoom,
                             bool cached, bool strips, qreal dpr = 1.0,
                             const QPointF& position = QPointF(350.0, 220.0),
                             const QRegion& exposed = QRegion()) {
    QImage image(QSize(qRound(960 * dpr), qRound(720 * dpr)), QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(QColor(63, 73, 83));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(font);
    if (strips) {
        painter.setClipRegion(QRegion(QRect(0, 210, 960, 7)) | QRect(345, 0, 5, 720));
    }
    if (!exposed.isEmpty()) {
        painter.setClipRegion(exposed, Qt::IntersectClip);
    }
    painter.translate(position);
    painter.rotate(item.rotation * 180.0 / 3.14159265358979323846);
    painter.setOpacity(item.opacity);
    const QRectF local(-item.width * zoom / 2.0, -item.height * zoom / 2.0, item.width * zoom,
                       item.height * zoom);
    for (const int phase : {0, 2, 1}) {
        if (!cached) {
            drawUncachedTextPhase(painter, item, font, local, zoom, phase);
        } else if (phase == 0) {
            snow_canvas_text_render::drawBackground(painter, item, font, local, zoom);
        } else if (phase == 1) {
            snow_canvas_text_render::drawContents(painter, item, font, local, zoom);
        } else {
            snow_canvas_text_render::drawStroke(painter, item, font, local, zoom);
        }
    }
    painter.end();
    return image;
}

SnowCanvasSceneItem textCacheSampleItem() {
    SnowCanvasSceneItem item;
    item.kind = SNOW_SCENE_DISPLAY_ITEM_TEXT;
    item.width = 260.0;
    item.height = 180.0;
    item.font_size = 24.0;
    item.opacity = 0.75;
    item.fill = SnowColorRgba8{150, 210, 255, 180};
    item.stroke = SnowColorRgba8{200, 40, 30, 200};
    item.text_color = SnowColorRgba8{30, 100, 190, 220};
    item.stroke_width = 2.25;
    item.corner_radii = SnowCornerRadii{5.0, 5.0, 5.0, 5.0};
    item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_CENTER;
    item.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;
    snow_canvas_text::copyTextToSceneItem(
        item, QStringLiteral("Alpha beta wraps across several lines.\nSecond paragraph."));
    return item;
}

void preparedTextLayoutsMatchUncachedPixelsAndTrackPaintInputs() {
    using namespace snow_canvas_text_render;
    clearRenderCacheForCurrentThread();
    const auto base = textCacheSampleItem();
    const QFont baseFont = QApplication::font();
    const auto verify = [&](const SnowCanvasSceneItem& item, const QFont& font, double zoom,
                            qreal dpr = 1.0) {
        for (const bool strips : {false, true}) {
            const auto beforeReference = renderCacheDiagnosticsForCurrentThread();
            // Qt's first glyph rasterization can differ by a color level from subsequent draws.
            // Warm it through Qt directly, independently of our retained cache.
            static_cast<void>(renderTextCacheSample(item, font, zoom, false, strips, dpr));
            const auto secondReference =
                renderTextCacheSample(item, font, zoom, false, strips, dpr);
            const auto reference = renderTextCacheSample(item, font, zoom, false, strips, dpr);
            const auto afterReference = renderCacheDiagnosticsForCurrentThread();
            require(secondReference == reference,
                    "independent Qt text rendering must become pixel stable before comparison");
            require(beforeReference.hits == afterReference.hits &&
                        beforeReference.builds == afterReference.builds &&
                        beforeReference.entries == afterReference.entries,
                    "independent Qt renders must not access the prepared text cache");
            const auto cold = renderTextCacheSample(item, font, zoom, true, strips, dpr);
            const auto beforeWarm = renderCacheDiagnosticsForCurrentThread();
            const auto warm = renderTextCacheSample(item, font, zoom, true, strips, dpr);
            const auto afterWarm = renderCacheDiagnosticsForCurrentThread();
            if (cold != reference || warm != reference) {
                std::cerr << "text cache mismatch: width=" << item.width
                          << ", height=" << item.height << ", fontSize=" << item.font_size
                          << ", strokeWidth=" << item.stroke_width << ", zoom=" << zoom
                          << ", dpr=" << dpr << ", strips=" << strips
                          << ", rotation=" << item.rotation
                          << ", text=" << snow_canvas_text::textFromSceneItem(item).toStdString()
                          << ", cold=" << (cold == reference) << ", warm=" << (warm == reference)
                          << ", coldWarm=" << (cold == warm) << '\n';
            }
            require(cold == reference && warm == reference,
                    "cold and retained text layouts must match unclipped Qt pixels exactly");
            require(afterWarm.builds == beforeWarm.builds && afterWarm.hits == beforeWarm.hits + 3,
                    "guide-only repaints must reuse every prepared text phase");
        }
    };
    verify(base, baseFont, 1.0);
    for (int variant = 1; variant < 4; ++variant) {
        auto emphasized = base;
        emphasized.text_bold = static_cast<std::uint8_t>(variant & 1);
        emphasized.text_italic = static_cast<std::uint8_t>((variant >> 1) & 1);
        verify(emphasized, baseFont, 1.0);
    }
    auto changed = base;
    snow_canvas_text::copyTextToSceneItem(changed, QStringLiteral("Changed text\nA new paragraph"));
    verify(changed, baseFont, 1.0);
    changed = base;
    changed.width = 170.0;
    changed.height = 240.0;
    verify(changed, baseFont, 1.0);
    for (const auto alignment :
         {SNOW_TEXT_HORIZONTAL_ALIGN_LEFT, SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT}) {
        changed = base;
        changed.text_horizontal_align = alignment;
        changed.text_vertical_align = SNOW_TEXT_VERTICAL_ALIGN_BOTTOM;
        verify(changed, baseFont, 1.0);
    }
    changed = base;
    changed.font_size = 31.5;
    verify(changed, baseFont, 1.0);
    QFont bold = baseFont;
    bold.setBold(true);
    bold.setItalic(true);
    verify(base, bold, 1.0);
    changed = base;
    changed.setFontFamilyUtf8(QByteArray("monospace"));
    verify(changed, baseFont, 1.0);
    changed = base;
    changed.stroke = SnowColorRgba8{10, 230, 50, 220};
    changed.stroke_width = 5.0;
    changed.text_color = SnowColorRgba8{240, 180, 30, 160};
    verify(changed, baseFont, 1.0);
    changed.stroke_width = 48.0;
    verify(changed, bold, 1.0);
    changed = base;
    snow_canvas_text::copyTextToSceneItem(changed, QStringLiteral("Wj\nMW"));
    changed.font_size = 31.5;
    changed.text_italic = 1;
    const auto measured = snow_canvas_text_layout::measureNaturalTextLayout(
        snow_canvas_text::textFromSceneItem(changed), baseFont, changed);
    changed.width = measured.layout.width();
    changed.height = measured.layout.height();
    changed.content_width = measured.content.width();
    changed.content_height = measured.content.height();
    changed.text_ink_reserve = snow_canvas_text_layout::measureGraphemeMetrics(
                                   snow_canvas_text::textFromSceneItem(changed), baseFont, changed)
                                   .inkReserve;
    for (const auto alignment : {SNOW_TEXT_HORIZONTAL_ALIGN_LEFT, SNOW_TEXT_HORIZONTAL_ALIGN_CENTER,
                                 SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT}) {
        changed.text_horizontal_align = alignment;
        for (double strokeWidth : {16.0, 64.0}) {
            changed.stroke_width = strokeWidth;
            for (double rotation : {0.0, 0.31}) {
                changed.rotation = rotation;
                verify(changed, baseFont, 0.75);
                verify(changed, baseFont, 1.25, 1.5);
                // The engine's stroke-inclusive bounds must cover the full
                // rasterized outline when used as an actual repaint clip.
                auto outline = changed;
                outline.fill.a = 0;
                outline.text_color.a = 0;
                const QRectF bounds = textItemCanvasBounds(outline);
                const QPointF position(350.0, 220.0);
                const QRectF viewBounds(bounds.topLeft() * 1.25 + position, bounds.size() * 1.25);
                const QRegion exposed(viewBounds.adjusted(-1.0, -1.0, 1.0, 1.0).toAlignedRect());
                const auto clipped = renderTextCacheSample(outline, baseFont, 1.25, true, false,
                                                           1.5, position, exposed);
                const auto complete =
                    renderTextCacheSample(outline, baseFont, 1.25, false, false, 1.5);
                if (clipped != complete) {
                    std::cerr << "stroke bounds mismatch: align=" << alignment
                              << ", stroke=" << strokeWidth << ", rotation=" << rotation << '\n';
                }
                require(clipped == complete,
                        "stroke-inclusive dirty bounds must preserve every outline pixel");
            }
        }
    }
    changed = base;
    changed.fill_style = SNOW_FILL_STYLE_CROSS_LINE;
    changed.fill = SnowColorRgba8{50, 200, 80, 160};
    changed.corner_radii = SnowCornerRadii{12.0, 12.0, 12.0, 12.0};
    verify(changed, baseFont, 1.0);
    changed = base;
    changed.rotation = 0.31;
    changed.opacity = 0.45;
    verify(changed, baseFont, 0.75);
    verify(changed, baseFont, 2.0, 2.0);
    const auto beforeTranslate = renderCacheDiagnosticsForCurrentThread();
    const auto moved = renderTextCacheSample(changed, baseFont, 2.0, true, true, 2.0, {430, 260});
    require(moved == renderTextCacheSample(changed, baseFont, 2.0, false, true, 2.0, {430, 260}),
            "translated text must preserve original clipped rendering");
    const auto afterTranslate = renderCacheDiagnosticsForCurrentThread();
    require(afterTranslate.builds == beforeTranslate.builds &&
                afterTranslate.hits == beforeTranslate.hits + 3,
            "translation must reuse layouts without creating new cache entries");
}

void preparedTextLayoutsAreBoundedAndReleasedWithRenderingState() {
    using namespace snow_canvas_text_render;
    clearRenderCacheForCurrentThread();
    QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    auto item = textCacheSampleItem();
    const QFont font = QApplication::font();
    const QRectF local(0, 0, item.width, item.height);
    for (std::size_t index = 0; index < kRenderCacheEntryLimit + 20; ++index) {
        snow_canvas_text::copyTextToSceneItem(item, QStringLiteral("entry %1").arg(index));
        drawContents(painter, item, font, local, 1.0);
    }
    auto diagnostics = renderCacheDiagnosticsForCurrentThread();
    require(diagnostics.entries == kRenderCacheEntryLimit && diagnostics.evictions > 0 &&
                diagnostics.retainedCharacters <= kRenderCacheCharacterLimit &&
                diagnostics.estimatedBytes <= kRenderCacheByteLimit,
            "prepared text cache must enforce its entry bound");
    item.width = 10000000.0;
    for (int index = 0; index < 40; ++index) {
        snow_canvas_text::copyTextToSceneItem(item, QString(8192, QLatin1Char('x')) +
                                                        QString::number(index));
        drawContents(painter, item, font, local, 1.0);
    }
    diagnostics = renderCacheDiagnosticsForCurrentThread();
    require(diagnostics.entries < kRenderCacheEntryLimit &&
                diagnostics.retainedCharacters <= kRenderCacheCharacterLimit &&
                diagnostics.estimatedBytes <= kRenderCacheByteLimit,
            "prepared text cache must enforce its character and estimated memory bounds");
    const auto beforeByteOversized = diagnostics;
    snow_canvas_text::copyTextToSceneItem(
        item, QString(static_cast<qsizetype>(kRenderCacheByteLimit / 64u + 1), QLatin1Char('x')));
    drawContents(painter, item, font, local, 1.0);
    diagnostics = renderCacheDiagnosticsForCurrentThread();
    require(diagnostics.entries == beforeByteOversized.entries &&
                diagnostics.retainedCharacters == beforeByteOversized.retainedCharacters &&
                diagnostics.estimatedBytes == beforeByteOversized.estimatedBytes &&
                diagnostics.builds == beforeByteOversized.builds + 1,
            "text exceeding the memory budget must render without entering the retained cache");
    const auto beforeOversized = diagnostics;
    snow_canvas_text::copyTextToSceneItem(
        item, QString(static_cast<qsizetype>(kRenderCacheCharacterLimit + 1), QLatin1Char('x')));
    drawContents(painter, item, font, local, 1.0);
    diagnostics = renderCacheDiagnosticsForCurrentThread();
    require(diagnostics.entries == beforeOversized.entries &&
                diagnostics.retainedCharacters == beforeOversized.retainedCharacters &&
                diagnostics.builds == beforeOversized.builds + 1,
            "oversized text must render without entering the retained cache");
    painter.end();
    SnowCanvasRuntime runtime;
    runtime.clearRenderState();
    diagnostics = renderCacheDiagnosticsForCurrentThread();
    require(diagnostics.entries == 0 && diagnostics.retainedCharacters == 0 &&
                diagnostics.estimatedBytes == 0,
            "clearing runtime rendering state must release prepared text layouts");
}

void preparedTextLayoutsStayOnTheirThreadAndFollowFontDatabaseChanges() {
    using namespace snow_canvas_text_render;
    clearRenderCacheForCurrentThread();
    const auto item = textCacheSampleItem();
    const QFont font = QApplication::font();
    const auto expected = renderTextCacheSample(item, font, 1.0, true, false);
    require(renderCacheDiagnosticsForCurrentThread().entries == 3,
            "GUI text cache must contain its three prepared phases");
    std::promise<void> workerReady;
    auto ready = workerReady.get_future();
    std::promise<void> fontsChanged;
    auto changed = fontsChanged.get_future();
    std::atomic<bool> workerPassed = false;
    std::thread worker([&] {
        clearRenderCacheForCurrentThread();
        const auto cold = renderTextCacheSample(item, font, 1.0, true, false);
        const auto first = renderCacheDiagnosticsForCurrentThread();
        workerReady.set_value();
        changed.wait();
        const auto rebuilt = renderTextCacheSample(item, font, 1.0, true, false);
        const auto after = renderCacheDiagnosticsForCurrentThread();
        workerPassed = cold == expected && rebuilt == expected && first.builds == 3 &&
                       first.hits == 0 && after.builds == 3 && after.hits == 0;
        clearRenderCacheForCurrentThread();
    });
    ready.wait();
    require(renderCacheDiagnosticsForCurrentThread().entries == 3,
            "worker rendering must not reuse or mutate GUI-owned QTextDocuments");
    require(QMetaObject::invokeMethod(qGuiApp, "fontDatabaseChanged", Qt::DirectConnection),
            "font database invalidation signal must be invokable");
    require(renderCacheDiagnosticsForCurrentThread().entries == 0,
            "font database changes must invalidate GUI layouts");
    fontsChanged.set_value();
    worker.join();
    require(workerPassed, "font database changes must invalidate worker layouts on their thread");
}

SnowTextStyle
wrappingTextStyle(SnowTextHorizontalAlign alignment = SNOW_TEXT_HORIZONTAL_ALIGN_LEFT) {
    SnowTextStyle style{};
    style.font_size = 24.0;
    style.color = SnowColorRgba8{20, 20, 20, 255};
    style.opacity = 1.0;
    style.horizontal_align = alignment;
    style.vertical_align = SNOW_TEXT_VERTICAL_ALIGN_CENTER;
    return style;
}

SceneDisplayInfo wrappingSceneInfo() {
    SceneDisplayInfo info{};
    info.camera_zoom = 1.0;
    info.surface_width = 640;
    info.surface_height = 480;
    return info;
}

void sendWrappingKey(SnowCanvasTextEditorSession& session, int key,
                     Qt::KeyboardModifiers modifiers = Qt::NoModifier,
                     const QString& text = QString()) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
    require(session.handleKeyPress(&event, QApplication::font(), wrappingSceneInfo()).handled,
            "the wrapping editor should handle text commands");
}

void replaceWrappingText(SnowCanvasTextEditorSession& session, const QString& text) {
    sendWrappingKey(session, Qt::Key_A, Qt::ControlModifier);
    QInputMethodEvent event;
    event.setCommitString(text);
    require(session.handleInputMethodEvent(&event, QApplication::font()),
            "the wrapping editor should accept committed replacement text");
}

void automaticTextKeepsItsLineBreaksAcrossZoom() {
    const QFont font = QApplication::font();
    const QString text = QStringLiteral("Snow Shot annotation preview");
    SnowTextStyle style = wrappingTextStyle();
    style.font_size = 14.0;
    for (const bool constrainWidth : {false, true}) {
        SnowCanvasTextEditorSession session;
        const double availableWidth = constrainWidth ? 90.0 : 360.0;
        session.setTextEditingBounds(QRectF(0.0, 0.0, availableWidth, 240.0), font);
        require(session.begin(snow_canvas_text::newTextInfoAt(QPointF(0.0, 30.0), font, style),
                              nullptr, font, &style),
                "begin a 14 px text draft inside the canvas bounds");
        replaceWrappingText(session, text);
        const auto* preview = session.previewItem();
        require(preview != nullptr, "the 14 px draft should expose a preview");

        const auto native =
            snow_canvas_text_layout::createDocumentLayout(*preview, font, 1.0, text, false);
        const int lineCount = native.textDocument().begin().layout()->lineCount();
        require(constrainWidth ? lineCount > 1 : lineCount == 1,
                "the fixture should only wrap when the canvas width requires it");
        const int end = static_cast<int>(text.size());
        const auto nativeRanges =
            snow_canvas_text_layout::rangeRectsInDocument(native.textDocument(), 0, end);
        for (const double zoom : {0.03, 0.5, 0.75, 1.37, 2.0}) {
            const auto layout =
                snow_canvas_text_layout::createDocumentLayout(*preview, font, zoom, text, false);
            require(layout.textDocument().begin().layout()->lineCount() == lineCount,
                    "zooming the canvas must preserve the draft's line breaks");
            require(snow_canvas_text_layout::rangeRectsInDocument(layout.textDocument(), 0, end) ==
                        nativeRanges,
                    "zooming the canvas must preserve text selection geometry in document units");
            const auto transform =
                snow_canvas_text_layout::documentToViewTransform(*preview, QPointF(), layout);
            requireNear(layout.textDocument().size().height() * transform.m22(),
                        preview->height * zoom, "the painted draft height must match measurement");
            const int cursorPosition = end - 2;
            const QRectF caret = snow_canvas_text_edit_geometry::cursorRectForTextPosition(
                *preview, font, QPointF(), zoom, text, cursorPosition);
            require(snow_canvas_text_edit_geometry::cursorPositionForViewPoint(
                        *preview, font, QPointF(), zoom, caret.center(), text) == cursorPosition,
                    "clicking the zoomed draft must resolve to the painted cursor position");
        }
    }
}

void restoredLegacyTextUsesCanvasLayoutThroughoutHistory() {
    SnowCanvasRuntime source;
    const SnowRuntime sourceHandle = snow_canvas_runtime::Access::handle(source);
    SnowCanvasViewport viewport;
    require(viewport.create(sourceHandle, snow_canvas_viewport::defaultEngineConfig()),
            "create the legacy document's viewport");

    const QByteArray text("Snow Shot annotation preview");
    SnowTextCommitDraft draft{};
    draft.center_x = 100.0;
    draft.center_y = 100.0;
    draft.text_utf8 = text.constData();
    draft.text_utf8_len = static_cast<std::uint32_t>(text.size());
    // Reproduce a saved one-line height with a width that needs more lines at
    // canvas font size, regardless of the platform's default typeface.
    draft.measured_layout = {80.0, 16.0, 79.0, 16.0};
    draft.style = wrappingTextStyle();
    draft.style.font_size = 14.0;
    ScopedChangedViewportList changes;
    require(snow_viewport_commit_text_draft_payload_ex(sourceHandle, viewport.get(), &draft,
                                                       changes.outParam()) == SNOW_OK,
            "commit text with legacy metrics");
    SnowElementId id{};
    std::uint8_t hit = 0;
    require(snow_viewport_hit_text(sourceHandle, viewport.get(), draft.center_x, draft.center_y,
                                   &id, &hit) == SNOW_OK &&
                hit != 0,
            "resolve the legacy text");
    SnowTextElementInfo original{};
    require(snow_runtime_get_text_element(sourceHandle, id, &original) == SNOW_OK,
            "read the legacy text geometry");
    const auto item = snow_canvas_text::defaultPreviewItem(original);
    const auto measured = snow_canvas_text_layout::measureWrappedTextLayout(
        QString::fromUtf8(text), QFont(), item, original.width);
    require(measured.layout.height() > original.height, "the legacy box should be too short");

    const auto legacyPayload = [](const QByteArray& bytes) {
        QJsonObject root = QJsonDocument::fromJson(bytes).object();
        QJsonObject document = root.value(QStringLiteral("document")).toObject();
        require(document.take(QStringLiteral("canvas_text_layouts")).toBool(),
                "remove the layout marker");
        root.insert(QStringLiteral("document"), document);
        return QJsonDocument(root).toJson(QJsonDocument::Compact);
    };
    const auto requireMigrated = [&](const SnowCanvasRuntime& runtime) {
        SnowTextElementInfo restored{};
        require(snow_runtime_get_text_element(snow_canvas_runtime::Access::handle(runtime), id,
                                              &restored) == SNOW_OK,
                "read the restored annotation");
        requireNear(restored.width, original.width, "migration should preserve the wrap width");
        requireNear(restored.height, measured.layout.height(),
                    "migration should update the height");
        requireNear(restored.content_width, measured.content.width(), "update the ink width");
        requireNear(restored.content_height, measured.content.height(), "update the ink height");
        requireNear(restored.center_x, original.center_x, "preserve the saved horizontal position");
        requireNear(restored.center_y, original.center_y, "preserve the saved vertical position");
    };

    SnowCanvasRuntime restored;
    require(restored.restoreDocumentSession(legacyPayload(source.serializeDocumentSession())),
            "restore the legacy session and its undo history");
    requireMigrated(restored);
    require(restored.undo() && restored.redo(), "undo and redo the migrated text");
    requireMigrated(restored);
    require(restored.restoreDocumentSession(restored.serializeDocumentSnapshot()),
            "round-trip the migrated snapshot");
    requireMigrated(restored);

    require(source.undo(), "create a legacy redo entry");
    const auto history = legacyPayload(source.serializeDocumentHistory());
    require(restored.restoreDocumentHistory(history) && restored.redo(),
            "recover and replay legacy drawing history");
    requireMigrated(restored);
    require(restored.restoreDocumentHistoryPreservingEditorStyles(history) && restored.redo(),
            "apply legacy history to a live runtime");
    requireMigrated(restored);
}

void requireWrappedPreview(const SnowCanvasTextEditorSession& session, double width,
                           const char* message) {
    const auto* preview = session.previewItem();
    require(preview != nullptr, "the wrapping editor should expose its preview");
    requireNear(preview->width, width, message);
    const auto measured = snow_canvas_text_layout::measureWrappedTextLayout(
        session.presentationText(), QApplication::font(), *preview, width);
    requireNear(preview->height, measured.layout.height(),
                "wrapped preview height should follow the exact text layout");
    requireNear(preview->content_width, measured.content.width(),
                "wrapped preview should publish the measured ink width");
    requireNear(preview->content_height, measured.content.height(),
                "wrapped preview should publish the measured ink height");
    require(session.activeDraftAutoResize(), "wrapping must retain automatic width");
}

void automaticTextWrappingCapsAllAlignmentsAndShrinks() {
    const QFont font = QApplication::font();
    const QRectF bounds(-50.0, 0.0, 200.0, 80.0);
    const QString longText =
        QStringLiteral("word wrapping keeps text inside the screenshot ").repeated(4);
    for (const auto alignment : {SNOW_TEXT_HORIZONTAL_ALIGN_LEFT, SNOW_TEXT_HORIZONTAL_ALIGN_CENTER,
                                 SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT}) {
        SnowCanvasTextEditorSession session;
        require(!session.setTextEditingBounds(bounds, font),
                "setting idle wrapping bounds should not report an active relayout");
        const SnowTextStyle style = wrappingTextStyle(alignment);
        const auto info = snow_canvas_text::newTextInfoAt(QPointF(25.0, 40.0), font, style);
        require(session.begin(info, nullptr, font, &style), "begin the automatic-width draft");
        const QPointF anchor =
            snow_canvas_text_edit_geometry::topAnchorForItem(*session.previewItem());
        replaceWrappingText(session, QStringLiteral("a"));
        const auto natural = snow_canvas_text_layout::measureNaturalTextLayout(
            session.presentationText(), font, *session.previewItem());
        requireNear(session.previewItem()->width, natural.layout.width(),
                    "text below its cap should retain natural width");
        replaceWrappingText(session, longText);
        const double cap = alignment == SNOW_TEXT_HORIZONTAL_ALIGN_LEFT     ? 125.0
                           : alignment == SNOW_TEXT_HORIZONTAL_ALIGN_CENTER ? 150.0
                                                                            : 75.0;
        requireWrappedPreview(session, cap, "automatic text width should stop at its aligned edge");
        const QPointF wrappedAnchor =
            snow_canvas_text_edit_geometry::topAnchorForItem(*session.previewItem());
        requireNear(wrappedAnchor.x(), anchor.x(),
                    "wrapping should preserve the horizontal anchor");
        requireNear(wrappedAnchor.y(), anchor.y(), "wrapping should preserve the top anchor");
        require(session.previewItem()->height > bounds.height(),
                "automatic wrapping should allow text to grow vertically");
        replaceWrappingText(session, QStringLiteral("a"));
        requireNear(session.previewItem()->width, natural.layout.width(),
                    "deleting wrapped text should restore natural width");
        sendWrappingKey(session, Qt::Key_Z, Qt::ControlModifier);
        requireWrappedPreview(session, cap, "draft undo should restore the wrapped width");
        sendWrappingKey(session, Qt::Key_Y, Qt::ControlModifier);
        requireNear(session.previewItem()->width, natural.layout.width(),
                    "draft redo should restore the shrunken natural width");
        session.finish(font);
        require(session.textEditingBounds() == std::optional<QRectF>(bounds),
                "finishing an edit should retain the configured wrapping bounds");
    }
}

void automaticTextWrappingHandlesTypingPasteAndInputMethods() {
    const QFont font = QApplication::font();
    const QRectF bounds(0.0, -100.0, 120.0, 200.0);
    const QString text = QStringLiteral("typing and pasting wrap every complete segment");
    const SnowTextStyle style = wrappingTextStyle();
    SnowCanvasTextEditorSession session;
    session.setTextEditingBounds(bounds, font);
    require(session.begin(snow_canvas_text::newTextInfoAt(QPointF(0.0, 0.0), font, style), nullptr,
                          font, &style),
            "begin the wrapping input draft");
    for (const QChar character : text) {
        sendWrappingKey(session, Qt::Key_unknown, Qt::NoModifier, QString(character));
    }
    requireWrappedPreview(session, 120.0, "typing should constrain the automatic width");

    const QString originalClipboard = QApplication::clipboard()->text();
    QApplication::clipboard()->setText(text + QStringLiteral(" from the clipboard"));
    sendWrappingKey(session, Qt::Key_A, Qt::ControlModifier);
    sendWrappingKey(session, Qt::Key_V, Qt::ControlModifier);
    require(session.presentationText().endsWith(QStringLiteral("from the clipboard")),
            "the wrapping draft should receive pasted text");
    requireWrappedPreview(session, 120.0, "pasted text should use the same width cap");
    QApplication::clipboard()->setText(originalClipboard);

    sendWrappingKey(session, Qt::Key_A, Qt::ControlModifier);
    sendWrappingKey(session, Qt::Key_Backspace);
    QInputMethodEvent preedit(text, {});
    require(session.handleInputMethodEvent(&preedit, font),
            "preedit should update the wrapping draft");
    requireWrappedPreview(session, 120.0, "input-method preedit should wrap before commitment");
    QInputMethodEvent commit;
    commit.setCommitString(text);
    require(session.handleInputMethodEvent(&commit, font), "commit the wrapped input-method text");
    requireWrappedPreview(session, 120.0,
                          "input-method commitment should preserve the wrapped layout");
    const auto finished = session.finish(font);
    require(finished.text == text && finished.autoResize,
            "the committed draft should retain all text and automatic-width intent");

    require(session.begin(snow_canvas_text::newTextInfoAt(QPointF(0.0, 0.0), font, style), nullptr,
                          font, &style),
            "begin a preedit-only draft");
    QInputMethodEvent transientPreedit(text, {});
    session.handleInputMethodEvent(&transientPreedit, font);
    const auto transient = session.finish(font);
    const auto emptyNatural = snow_canvas_text_layout::measureNaturalTextLayout(
        QString(), font,
        snow_canvas_text::defaultPreviewItem(
            snow_canvas_text::newTextInfoAt(QPointF(), font, style)));
    require(transient.text.isEmpty(), "finishing must not commit unaccepted preedit");
    requireNear(transient.measuredLayout.width, emptyNatural.layout.width(),
                "discarding preedit should shrink the finished draft to natural empty width");
}

void automaticTextWrappingReflowsStyleAndBoundsChanges() {
    const QFont font = QApplication::font();
    SnowCanvasTextEditorSession session;
    const QRectF bounds(-100.0, -100.0, 300.0, 200.0);
    session.setTextEditingBounds(bounds, font);
    SnowTextStyle style = wrappingTextStyle();
    require(session.begin(snow_canvas_text::newTextInfoAt(QPointF(20.0, 0.0), font, style), nullptr,
                          font, &style),
            "begin the wrapping style draft");
    replaceWrappingText(
        session, QStringLiteral("font and alignment changes should keep automatic text wrapped"));
    requireWrappedPreview(session, 180.0, "initial automatic width should use the right boundary");
    style.font_size = 40.0;
    session.applyTextStyle(style, font, wrappingSceneInfo());
    requireWrappedPreview(session, 180.0,
                          "larger text should retain its available automatic width");
    std::memcpy(style.font_family_utf8, "monospace", 9);
    style.font_family_utf8_len = 9;
    session.applyTextStyle(style, font, wrappingSceneInfo());
    requireWrappedPreview(session, 180.0,
                          "changing font family should retain the automatic width cap");
    require(snow_canvas_text::fontFamilyFromSceneItem(*session.previewItem()) ==
                QStringLiteral("monospace"),
            "the wrapped draft should retain its requested font family");
    style.horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT;
    session.applyTextStyle(style, font, wrappingSceneInfo());
    requireWrappedPreview(session, 300.0,
                          "alignment changes should reflow against the newly pinned edge");
    require(session.setTextEditingBounds(QRectF(50.0, -100.0, 150.0, 200.0), font),
            "changed bounds should immediately reflow an active automatic-width draft");
    requireWrappedPreview(session, 150.0, "changed bounds should use the new available width");
    require(!session.setTextEditingBounds(QRectF(50.0, -100.0, 150.0, 200.0), font),
            "setting the same bounds should be a no-op");
    require(session.setTextEditingBounds(std::nullopt, font),
            "clearing bounds should reflow the active draft");
    const auto natural = snow_canvas_text_layout::measureNaturalTextLayout(
        session.presentationText(), font, *session.previewItem());
    requireNear(session.previewItem()->width, natural.layout.width(),
                "clearing bounds should restore unrestricted automatic width");
    session.cancel();
    session.setTextEditingBounds(QRectF(200.0, 80.0, -150.0, -60.0), font);
    require(session.textEditingBounds() == std::optional<QRectF>(QRectF(50.0, 20.0, 150.0, 60.0)),
            "reversed wrapping bounds should be normalized");
    session.cancel();
    require(session.textEditingBounds() == std::optional<QRectF>(QRectF(50.0, 20.0, 150.0, 60.0)),
            "canceling an edit should retain its configured wrapping bounds");
    session.setTextEditingBounds(QRectF(0.0, 0.0, 0.0, 20.0), font);
    require(!session.textEditingBounds().has_value(), "empty wrapping bounds should be discarded");
    session.setTextEditingBounds(QRectF(0.0, 0.0, std::numeric_limits<double>::quiet_NaN(), 20.0),
                                 font);
    require(!session.textEditingBounds().has_value(),
            "nonfinite wrapping bounds should be discarded");

    style = wrappingTextStyle();
    session.setTextEditingBounds(QRectF(0.0, -100.0, 100.0, 200.0), font);
    require(session.begin(snow_canvas_text::newTextInfoAt(QPointF(100.0, 0.0), font, style),
                          nullptr, font, &style),
            "begin text with no remaining horizontal room");
    const QString completeText = QStringLiteral("every character remains editable");
    replaceWrappingText(session, completeText);
    requireWrappedPreview(session, 1.0,
                          "insufficient available width should clamp to one canvas unit");
    const auto finished = session.finish(font);
    require(finished.text == completeText,
            "a minimal width cap must retain every entered character without truncation");
}

void automaticTextWrappingPreservesExistingAndExcludedDrafts() {
    const QFont font = QApplication::font();
    const SnowTextStyle style = wrappingTextStyle();
    const QString text =
        QStringLiteral("existing text remains untouched until an actual input change");
    for (const bool automatic : {true, false}) {
        SnowTextElementInfo info = snow_canvas_text::newTextInfoAt(QPointF(0.0, 0.0), font, style);
        info.id = SnowElementId{1, 1};
        info.width = 250.0;
        info.height = 70.0;
        info.auto_resize = static_cast<std::uint8_t>(automatic);
        auto item = snow_canvas_text::defaultPreviewItem(info);
        snow_canvas_text::applyTextStyleToSceneItem(item, style);
        snow_canvas_text::copyTextToSceneItem(item, text);
        SnowCanvasTextEditorSession session;
        session.setTextEditingBounds(QRectF(-125.0, -100.0, 200.0, 200.0), font);
        require(session.begin(info, &item, font, nullptr, &text),
                "open existing text under wrapping bounds");
        requireNear(session.previewItem()->width, info.width,
                    "opening an existing edit should preserve saved width");
        requireNear(session.previewItem()->height, info.height,
                    "opening an existing edit should preserve saved height");
        const auto unchanged = session.finish(font);
        requireNear(unchanged.measuredLayout.width, info.width,
                    "untouched existing commits should preserve width");
        requireNear(unchanged.measuredLayout.height, info.height,
                    "untouched existing commits should preserve height");
        require(session.begin(info, &item, font, nullptr, &text),
                "reopen the existing draft for input");
        replaceWrappingText(session, text + QStringLiteral(" now edited"));
        requireNear(session.previewItem()->width, automatic ? 200.0 : 250.0,
                    "only automatic-width existing text should receive the new constraint");
        require(session.activeDraftAutoResize() == automatic,
                "wrapping should preserve the saved sizing mode");
    }

    SnowTextElementInfo rotated = snow_canvas_text::newTextInfoAt(QPointF(), font, style);
    rotated.id = SnowElementId{2, 1};
    rotated.rotation = 0.4;
    auto rotatedItem = snow_canvas_text::defaultPreviewItem(rotated);
    SnowCanvasTextEditorSession rotatedSession;
    rotatedSession.setTextEditingBounds(QRectF(-20.0, -20.0, 40.0, 40.0), font);
    require(rotatedSession.begin(rotated, &rotatedItem, font), "begin rotated automatic text");
    replaceWrappingText(rotatedSession, text);
    const auto rotatedNatural = snow_canvas_text_layout::measureNaturalTextLayout(
        text, font, *rotatedSession.previewItem());
    requireNear(rotatedSession.previewItem()->width, rotatedNatural.layout.width(),
                "rotated text should retain its existing automatic layout behavior");

    SnowTextElementInfo arrow = snow_canvas_text::newTextInfoAt(QPointF(), font, style);
    arrow.arrow_id = SnowElementId{3, 1};
    arrow.arrow_width = 1000.0;
    SnowCanvasTextEditorSession arrowSession;
    arrowSession.setTextEditingBounds(QRectF(-20.0, -20.0, 40.0, 40.0), font);
    require(arrowSession.begin(arrow, nullptr, font, &style), "begin an attached arrow label");
    replaceWrappingText(arrowSession, text.repeated(3));
    requireNear(arrowSession.previewItem()->width, 700.0,
                "attached arrow labels should retain their existing arrow-width constraint");
}

void automaticTextWrappingPublishesBoundsAndPreservesHistory() {
    SnowCanvasRuntime runtime;
    const SnowRuntime handle = snow_canvas_runtime::Access::handle(runtime);
    SnowCanvasViewport inspection;
    require(inspection.create(handle, snow_canvas_viewport::defaultEngineConfig()),
            "create the wrapping inspection viewport");
    require(snow_viewport_set_surface_size(handle, inspection.get(), 640, 480) == SNOW_OK,
            "configure the wrapping inspection viewport");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(640, 480);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "configure the wrapping canvas camera");
    const QRectF bounds(-150.0, -150.0, 300.0, 300.0);
    canvas.setTextEditingBounds(bounds);
    require(canvas.textEditingBounds() == std::optional<QRectF>(bounds),
            "the widget should expose its canvas-space bounds");
    require(canvas.setCanvasTool(SnowCanvasTool::Text), "activate the wrapping text tool");
    const QPointF position = canvas.canvasToViewTransform().map(QPointF(-100.0, 0.0));
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, position, Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, position, Qt::LeftButton,
                         Qt::NoButton);
    QKeyEvent insert(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier,
                     QStringLiteral("wrapping words stay inside the selected screenshot"));
    QApplication::sendEvent(&canvas, &insert);
    const auto activeInfo = [&]() {
        SnowTextElementInfo info{};
        SnowTextStyle draftStyle{};
        std::uint8_t active = 0;
        require(snow_viewport_get_active_text_draft_presentation(handle, inspection.get(), &info,
                                                                 &draftStyle, &active) == SNOW_OK &&
                    active != 0,
                "automatic text layout should be published to every viewport");
        return info;
    };
    requireNear(activeInfo().width, 250.0, "the widget should publish its initial cap");
    canvas.setTextEditingBounds(QRectF(-150.0, -150.0, 125.0, 300.0));
    requireNear(activeInfo().width, 75.0,
                "changing widget bounds should publish the new wrapped width");
    require(!canvas.canvasHistoryState().canUndo, "bounds changes should not create draft history");
    require(canvas.setViewportCamera(20.0, 10.0, 1.5),
            "camera synchronization should preserve wrapped draft geometry");
    const auto wrapped = activeInfo();
    requireNear(wrapped.width, 75.0, "engine presentation synchronization should retain the cap");
    require(wrapped.auto_resize != 0, "published wrapping should retain automatic-width intent");
    require(canvas.resetEditingState(), "commit the wrapped text");
    SnowElementId id{};
    std::uint8_t hit = 0;
    require(snow_viewport_hit_text(handle, inspection.get(), wrapped.center_x, wrapped.center_y,
                                   &id, &hit) == SNOW_OK &&
                hit != 0,
            "resolve the committed wrapped text");
    SnowTextElementInfo committed{};
    require(snow_runtime_get_text_element(handle, id, &committed) == SNOW_OK,
            "read the committed wrapped text");
    requireNear(committed.width, wrapped.width, "commit should preserve the capped width");
    requireNear(committed.height, wrapped.height, "commit should preserve the wrapped height");
    require(canvas.undo(), "wrapped creation should be undoable");
    require(snow_runtime_get_text_element(handle, id, &committed) != SNOW_OK,
            "undo should remove the created wrapped text");
    require(canvas.redo(), "wrapped creation should be redoable");
    require(snow_runtime_get_text_element(handle, id, &committed) == SNOW_OK,
            "redo should restore the wrapped text");
    requireNear(committed.width, wrapped.width, "redo should restore the exact cap");
    requireNear(committed.height, wrapped.height, "redo should restore the exact wrapped height");

    require(canvas.setCanvasTool(SnowCanvasTool::Text),
            "reopen the wrapped text with the text tool");
    const QPointF textPosition =
        canvas.canvasToViewTransform().map(QPointF(committed.center_x, committed.center_y));
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, textPosition, Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, textPosition, Qt::LeftButton,
                         Qt::NoButton);
    require(canvas.hasActiveTextEditing(), "the committed wrapped text should reopen for editing");
    requireNear(activeInfo().width, wrapped.width, "reopening should preserve saved wrapped width");
    require(canvas.resetEditingState(), "finish an untouched reopened text edit");
    require(canvas.undo(), "untouched reopening should leave creation as the last history entry");
    require(snow_runtime_get_text_element(handle, id, &committed) != SNOW_OK,
            "opening and committing without input should not add a layout history entry");

    require(canvas.redo(), "restore wrapped text for corner resizing");
    require(canvas.setCanvasTool(SnowCanvasTool::Text), "reopen wrapped text for corner resizing");
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, textPosition, Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, textPosition, Qt::LeftButton,
                         Qt::NoButton);
    require(canvas.hasActiveTextEditing(), "reopen the restored wrapped text for corner resizing");
    const QString resizedText =
        QStringLiteral("Long wrapping drafts keep every character. ").repeated(40);
    QKeyEvent selectAll(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    QApplication::sendEvent(&canvas, &selectAll);
    QInputMethodEvent replace;
    replace.setCommitString(resizedText);
    QApplication::sendEvent(&canvas, &replace);
    const auto beforeResize = activeInfo();
    require(beforeResize.text_truncated != 0,
            "the active resize fixture should exceed the compact ABI text buffer");
    require(snow_viewport_set_camera(handle, inspection.get(), 20.0, 10.0, 1.5) == SNOW_OK,
            "inspect resize controls with the same camera as the interacting canvas");
    SnowCanvasDisplayCache inspectionCache;
    require(inspectionCache.sync(handle, inspection.get()), "inspect wrapped text resize controls");
    const auto controls = textSelectionControls(inspectionCache);
    const auto resizeHandle = std::find_if(controls.begin(), controls.end(), [](const auto& item) {
        return item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_RESIZE_HANDLE;
    });
    require(resizeHandle != controls.end(), "wrapped text should expose a corner resize handle");
    const QPointF handlePosition =
        canvas.canvasToViewTransform().map(QPointF(resizeHandle->center_x, resizeHandle->center_y));
    const QPointF centerPosition =
        canvas.canvasToViewTransform().map(QPointF(beforeResize.center_x, beforeResize.center_y));
    const QPointF resizedPosition = handlePosition + (centerPosition - handlePosition) * 0.2;
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, handlePosition, Qt::LeftButton,
                         Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseMove, resizedPosition, Qt::NoButton, Qt::LeftButton);
    sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, resizedPosition, Qt::LeftButton,
                         Qt::NoButton);
    require(canvas.hasActiveTextEditing(), "corner resizing should keep the wrapped draft active");
    const auto afterResize = activeInfo();
    require(afterResize.auto_resize != 0 && afterResize.width < beforeResize.width &&
                afterResize.height > afterResize.font_size * 2.0,
            "corner resizing should scale wrapped automatic text without unwrapping it");
    const auto resizedLayout = snow_canvas_text_layout::measureWrappedTextLayout(
        resizedText, canvas.font(), snow_canvas_text::defaultPreviewItem(afterResize),
        afterResize.width);
    requireNear(afterResize.height, resizedLayout.layout.height(),
                "resizing should measure the complete unsaved draft instead of committed text");
    require(canvas.resetEditingState(), "commit the resized automatic text");
    require(canvas.undo(), "undo the wrapped text corner resize");
    require(snow_runtime_get_text_element(handle, id, &committed) == SNOW_OK,
            "read the restored text after resize undo");
    requireNear(committed.width, wrapped.width, "resize undo should restore the wrap width");
    requireNear(committed.height, wrapped.height, "resize undo should restore the wrap height");
}

void automaticTextWrappingSurvivesSelectedStyleChanges() {
    for (const auto alignment :
         {SnowCanvasTextHorizontalAlign::Left, SnowCanvasTextHorizontalAlign::Center,
          SnowCanvasTextHorizontalAlign::Right}) {
        SnowCanvasRuntime runtime;
        const SnowRuntime handle = snow_canvas_runtime::Access::handle(runtime);
        SnowCanvasViewport inspection;
        require(inspection.create(handle, snow_canvas_viewport::defaultEngineConfig()),
                "create the selected wrapping inspection viewport");
        require(snow_viewport_set_surface_size(handle, inspection.get(), 640, 480) == SNOW_OK,
                "configure the selected wrapping inspection viewport");
        SnowCanvasWidget canvas(runtime);
        canvas.resize(640, 480);
        canvas.show();
        QApplication::processEvents();
        require(canvas.setViewportCamera(0.0, 0.0, 1.0), "configure the selected wrapping camera");
        const QRectF bounds(-150.0, -150.0, 300.0, 300.0);
        canvas.setTextEditingBounds(bounds);
        SnowCanvasTextStyle style;
        style.fontSize = 24.0;
        style.horizontalAlign = alignment;
        require(canvas.setCanvasTextStyle(style) && canvas.setCanvasTool(SnowCanvasTool::Text),
                "configure the selected wrapping text style");
        const double anchorX = alignment == SnowCanvasTextHorizontalAlign::Left    ? -100.0
                               : alignment == SnowCanvasTextHorizontalAlign::Right ? 100.0
                                                                                   : 0.0;
        const double cap = alignment == SnowCanvasTextHorizontalAlign::Center ? 300.0 : 250.0;
        const QPointF position = canvas.canvasToViewTransform().map(QPointF(anchorX, -70.0));
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, position, Qt::LeftButton,
                             Qt::LeftButton);
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, position, Qt::LeftButton,
                             Qt::NoButton);
        const QString text = QStringLiteral("wrapping words stay inside the selected screenshot");
        QInputMethodEvent insert;
        insert.setCommitString(text);
        QApplication::sendEvent(&canvas, &insert);
        SnowTextElementInfo draft{};
        SnowTextStyle draftStyle{};
        std::uint8_t active = 0;
        require(snow_viewport_get_active_text_draft_presentation(handle, inspection.get(), &draft,
                                                                 &draftStyle, &active) == SNOW_OK &&
                    active != 0,
                "inspect the wrapping text before commitment");
        require(canvas.resetEditingState(), "commit the selected wrapping text");
        SnowElementId id{};
        std::uint8_t hit = 0;
        require(snow_viewport_hit_text(handle, inspection.get(), draft.center_x, draft.center_y,
                                       &id, &hit) == SNOW_OK &&
                    hit != 0,
                "resolve the selected wrapping text");
        const auto readText = [&] {
            SnowTextElementInfo info{};
            require(snow_runtime_get_text_element(handle, id, &info) == SNOW_OK,
                    "read the selected wrapping text");
            return info;
        };
        const auto original = readText();
        const QPointF textPosition =
            canvas.canvasToViewTransform().map(QPointF(original.center_x, original.center_y));
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, textPosition, Qt::LeftButton,
                             Qt::LeftButton);
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, textPosition, Qt::LeftButton,
                             Qt::NoButton);
        require(!canvas.hasActiveTextEditing() && isElementSelected(handle, inspection.get(), id),
                "select wrapped text without reopening its editor");
        require(canvas.setViewportCamera(1200.0, 0.0, 1.0),
                "move selected text outside the display cache");
        const auto verifyLayout = [&](double maximumWidth, SnowCanvasTextHorizontalAlign align) {
            const auto info = readText();
            auto item = snow_canvas_text::defaultPreviewItem(info);
            item.text_horizontal_align = static_cast<SnowTextHorizontalAlign>(align);
            const auto natural =
                snow_canvas_text_layout::measureNaturalTextLayout(text, canvas.font(), item);
            const double expectedWidth = qMin(maximumWidth, natural.layout.width());
            const auto measured = natural.layout.width() <= maximumWidth
                                      ? natural
                                      : snow_canvas_text_layout::measureWrappedTextLayout(
                                            text, canvas.font(), item, maximumWidth);
            requireNear(info.width, expectedWidth, "selected text should retain its width cap");
            requireNear(info.height, measured.layout.height(),
                        "selected text should publish its exact wrapped height");
            requireNear(info.content_width, measured.content.width(),
                        "selected text should publish its exact wrapped ink width");
            requireNear(info.content_height, measured.content.height(),
                        "selected text should publish its exact wrapped ink height");
            require(info.auto_resize != 0 &&
                        info.center_x - info.width / 2.0 >= bounds.left() - 0.0001 &&
                        info.center_x + info.width / 2.0 <= bounds.right() + 0.0001,
                    "selected text should retain automatic sizing inside its bounds");
            requireNear(info.center_y - info.height / 2.0,
                        original.center_y - original.height / 2.0,
                        "font changes should keep the painted top edge pinned");
            return info;
        };
        style.fontSize = 30.0;
        require(canvas.setCanvasTextStyle(style, SnowCanvasTextStyleMixedFontSize),
                "change the font size of offscreen wrapped text");
        verifyLayout(cap, alignment);
        require(canvas.undo(), "undo the selected wrapping font change");
        requireNear(readText().width, original.width, "undo should restore the wrapped width");
        requireNear(readText().height, original.height, "undo should restore the wrapped height");
        require(canvas.redo(), "redo the selected wrapping font change");
        verifyLayout(cap, alignment);
        style.fontFamily = QStringLiteral("monospace");
        require(canvas.setCanvasTextStyle(style, SnowCanvasTextStyleMixedFontFamily),
                "change the font family of offscreen wrapped text");
        verifyLayout(cap, alignment);
        const auto nextAlignment = alignment == SnowCanvasTextHorizontalAlign::Left
                                       ? SnowCanvasTextHorizontalAlign::Right
                                       : SnowCanvasTextHorizontalAlign::Left;
        style.horizontalAlign = nextAlignment;
        require(canvas.setCanvasTextStyle(style, SnowCanvasTextStyleMixedHorizontalAlign),
                "change the alignment of offscreen wrapped text");
        verifyLayout(300.0, nextAlignment);
        style.fontSize = 6.0;
        require(canvas.setCanvasTextStyle(style, SnowCanvasTextStyleMixedFontSize),
                "shrink the selected wrapping font below its cap");
        require(verifyLayout(300.0, nextAlignment).width < 300.0,
                "selected automatic text should shrink back to its natural width");

        style.fontSize = 30.0;
        require(canvas.setCanvasTextStyle(style, SnowCanvasTextStyleMixedFontSize),
                "restore wrapped text before rotating it");
        const auto beforeRotation = verifyLayout(300.0, nextAlignment);
        require(canvas.setViewportCamera(0.0, 0.0, 1.0), "show wrapped text rotation controls");
        SnowCanvasDisplayCache inspectionCache;
        require(inspectionCache.sync(handle, inspection.get()), "inspect text rotation controls");
        const auto controls = textSelectionControls(inspectionCache);
        const auto rotationHandle =
            std::find_if(controls.begin(), controls.end(), [](const auto& item) {
                return item.rect_kind == SNOW_OVERLAY_RECT_SELECTION_ROTATION_HANDLE;
            });
        require(rotationHandle != controls.end(), "wrapped text should expose a rotation handle");
        const QPointF rotationPosition = canvas.canvasToViewTransform().map(
            QPointF(rotationHandle->center_x, rotationHandle->center_y));
        const QPointF centerPosition = canvas.canvasToViewTransform().map(
            QPointF(beforeRotation.center_x, beforeRotation.center_y));
        const QPointF delta = rotationPosition - centerPosition;
        constexpr double angle = 0.4;
        const QPointF rotatedPosition =
            centerPosition + QPointF(delta.x() * std::cos(angle) - delta.y() * std::sin(angle),
                                     delta.x() * std::sin(angle) + delta.y() * std::cos(angle));
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonPress, rotationPosition, Qt::LeftButton,
                             Qt::LeftButton);
        sendCanvasMouseEvent(canvas, QEvent::MouseMove, rotatedPosition, Qt::NoButton,
                             Qt::LeftButton);
        sendCanvasMouseEvent(canvas, QEvent::MouseButtonRelease, rotatedPosition, Qt::LeftButton,
                             Qt::NoButton);
        const auto rotated = readText();
        requireNear(rotated.rotation, angle, "rotate the automatic wrapped text");
        require(canvas.setViewportCamera(1200.0, 0.0, 1.0),
                "move rotated text outside the display cache");
        const auto verifyRotatedGeometry = [&] {
            const auto info = readText();
            requireNear(info.width, rotated.width, "alignment should preserve rotated wrap width");
            requireNear(info.height, rotated.height,
                        "alignment should preserve rotated wrap height");
            requireNear(info.content_width, rotated.content_width,
                        "alignment should preserve rotated ink width");
            requireNear(info.content_height, rotated.content_height,
                        "alignment should preserve rotated ink height");
            requireNear(info.center_x, rotated.center_x,
                        "alignment should preserve rotated text horizontal position");
            requireNear(info.center_y, rotated.center_y,
                        "alignment should preserve rotated text vertical position");
            requireNear(info.rotation, rotated.rotation, "alignment should preserve text rotation");
            require(info.auto_resize != 0, "alignment should preserve automatic sizing intent");
            return info;
        };
        style.horizontalAlign = alignment;
        const quint32 alignmentProperties = alignment == SnowCanvasTextHorizontalAlign::Left
                                                ? SnowCanvasTextStyleAllProperties
                                                : SnowCanvasTextStyleMixedHorizontalAlign;
        require(canvas.setCanvasTextStyle(style, alignmentProperties),
                "change rotated text alignment without changing its typography");
        require(verifyRotatedGeometry().horizontal_align ==
                    static_cast<SnowTextHorizontalAlign>(alignment),
                "the rotated text alignment should still change");
        require(canvas.undo(), "undo the rotated text alignment change");
        require(verifyRotatedGeometry().horizontal_align ==
                    static_cast<SnowTextHorizontalAlign>(nextAlignment),
                "undo should restore the previous rotated text alignment");
        require(canvas.redo(), "redo the rotated text alignment change");
        require(verifyRotatedGeometry().horizontal_align ==
                    static_cast<SnowTextHorizontalAlign>(alignment),
                "redo should restore the updated rotated text alignment");
    }
}

void automaticTextWrappingMeasurementsPreserveExcludedPoliciesAndCompleteText() {
    const QFont font = QApplication::font();
    SnowTextStyle style = wrappingTextStyle();
    style.font_size = 30.0;
    SnowTextElementInfo infos[4]{};
    infos[0] = snow_canvas_text::newTextInfoAt(QPointF(35.0, 0.0), font, style);
    infos[0].font_size = 24.0;
    infos[0].width = 50.0;
    const QByteArray text = QByteArrayLiteral("a wrapping note with several complete words");
    std::memcpy(infos[0].text_utf8, text.constData(), static_cast<std::size_t>(text.size()));
    infos[0].text_utf8_len = static_cast<std::uint32_t>(text.size());
    for (int index = 1; index < 4; ++index) {
        infos[index] = infos[0];
    }
    for (std::uint32_t index = 0; index < 4; ++index) {
        infos[index].id = SnowElementId{index + 10, 1};
    }
    infos[1].arrow_id = SnowElementId{1, 1};
    infos[2].rotation = 0.4;
    infos[3].auto_resize = 0;
    const QRectF bounds(0.0, -100.0, 200.0, 200.0);
    const auto layouts = snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(
        infos, 4, style, font, SNOW_TEXT_STYLE_MIXED_FONT_SIZE, bounds);
    require(layouts.success && layouts.layouts.size() == 4, "measure the wrapping sizing policies");
    requireNear(layouts.layouts[0].size.width, 190.0, "automatic selected text should use its cap");
    const auto item = snow_canvas_text::defaultPreviewItem(infos[0]);
    auto styledItem = item;
    styledItem.font_size = style.font_size;
    const auto natural = snow_canvas_text_layout::measureNaturalTextLayout(QString::fromUtf8(text),
                                                                           font, styledItem);
    requireNear(layouts.layouts[1].size.width, natural.layout.width(),
                "selected arrow labels should retain their sizing policy");
    requireNear(layouts.layouts[2].size.width, natural.layout.width(),
                "selected rotated text should retain its sizing policy");
    requireNear(layouts.layouts[3].size.width, 50.0,
                "selected fixed-width text should keep its width");

    style.font_size = infos[0].font_size;
    style.horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT;
    const auto alignmentLayouts = snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(
        infos, 4, style, font, SNOW_TEXT_STYLE_ALL_PROPERTIES, bounds);
    require(alignmentLayouts.success && alignmentLayouts.layouts.size() == 1,
            "unchanged font properties should only reflow bounded automatic text on alignment");
    require(snow_canvas_element_id::sameElementId(alignmentLayouts.layouts[0].id, infos[0].id),
            "only the eligible automatic text should receive an alignment layout override");
    requireNear(alignmentLayouts.layouts[0].size.width, 60.0,
                "alignment reflow should use the newly aligned edge");
    const auto unboundedAlignment = snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(
        infos, 4, style, font, SNOW_TEXT_STYLE_MIXED_HORIZONTAL_ALIGN);
    require(unboundedAlignment.success && unboundedAlignment.layouts.empty(),
            "unbounded alignment changes should preserve existing layouts");
    style.horizontal_align = infos[0].horizontal_align;
    const auto unchanged = snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(
        infos, 4, style, font, SNOW_TEXT_STYLE_ALL_PROPERTIES, bounds);
    require(unchanged.success && unchanged.layouts.empty(),
            "unchanged typography and alignment should preserve all measured layouts");
    infos[2].font_family_truncated = 1;
    const auto incompleteFamily = snow_canvas_text_measurement::measureAutoResizeLayoutOverrides(
        infos, 4, style, font, SNOW_TEXT_STYLE_MIXED_FONT_FAMILY, bounds);
    require(incompleteFamily.success && incompleteFamily.layouts.size() == 1 &&
                snow_canvas_element_id::sameElementId(incompleteFamily.layouts[0].id, infos[2].id),
            "a truncated font family cannot establish that a requested family is unchanged");
    infos[2].font_family_truncated = 0;
    style.font_size = 30.0;

    SnowCanvasRuntime runtime;
    const SnowRuntime handle = snow_canvas_runtime::Access::handle(runtime);
    SnowCanvasViewport viewport;
    require(viewport.create(handle, snow_canvas_viewport::defaultEngineConfig()),
            "create the complete wrapping text viewport");
    const QString completeText =
        QStringLiteral("Complete wrapping text remains measurable. ").repeated(40);
    const QByteArray utf8 = completeText.toUtf8();
    require(snow_viewport_create_text(handle, viewport.get(), 0.0, 0.0, utf8.constData(),
                                      static_cast<std::uint32_t>(utf8.size()), 190.0,
                                      30.0) == SNOW_OK,
            "create wrapping text longer than the compact ABI buffer");
    SnowElementId id{};
    std::uint8_t hit = 0;
    require(snow_viewport_hit_text(handle, viewport.get(), 0.0, 0.0, &id, &hit) == SNOW_OK &&
                hit != 0,
            "resolve the complete wrapping text");
    require(snow_canvas_commands::selectElement(handle, viewport.get(), id).success,
            "select the complete wrapping text");
    SnowTextElementInfo info{};
    require(snow_runtime_get_text_element(handle, id, &info) == SNOW_OK && info.text_truncated != 0,
            "the compact text snapshot should report truncation");
    style.font_size = info.font_size + 6.0;
    const auto selected = snow_canvas_text_measurement::measureSelectedAutoResizeLayoutOverrides(
        {handle, viewport.get(), style, font, SNOW_TEXT_STYLE_MIXED_FONT_SIZE,
         QRectF(-100.0, -100.0, 200.0, 200.0)});
    require(selected.success && selected.layouts.size() == 1,
            "measure all committed text beyond the compact ABI buffer");
    auto completeItem = snow_canvas_text::defaultPreviewItem(info);
    completeItem.font_size = style.font_size;
    const auto measured =
        snow_canvas_text_layout::measureWrappedTextLayout(completeText, font, completeItem, 195.0);
    requireNear(selected.layouts[0].size.width, 195.0,
                "complete selected text should keep its cap");
    requireNear(selected.layouts[0].size.height, measured.layout.height(),
                "selected wrapping height should include text beyond the compact snapshot");
    info.font_size = style.font_size;
    info.measure_natural_width = 1;
    const auto resized = snow_canvas_text_measurement::measureResizeLayout(
        {info, font, QRectF(-100.0, -100.0, 200.0, 200.0),
         snow_canvas_text::completeTextFromElementInfo(info, handle)});
    const auto resizedLayout = snow_canvas_text_layout::measureWrappedTextLayout(
        completeText, font, completeItem, info.width);
    requireNear(resized.width, info.width, "resizing complete text should retain its wrap width");
    requireNear(resized.height, resizedLayout.layout.height(),
                "resizing should measure all text beyond the compact snapshot");
}

void runAutomaticTextWrappingTests() {
    automaticTextKeepsItsLineBreaksAcrossZoom();
    restoredLegacyTextUsesCanvasLayoutThroughoutHistory();
    automaticTextWrappingCapsAllAlignmentsAndShrinks();
    automaticTextWrappingHandlesTypingPasteAndInputMethods();
    automaticTextWrappingReflowsStyleAndBoundsChanges();
    automaticTextWrappingPreservesExistingAndExcludedDrafts();
    automaticTextWrappingPublishesBoundsAndPreservesHistory();
    automaticTextWrappingSurvivesSelectedStyleChanges();
    automaticTextWrappingMeasurementsPreserveExcludedPoliciesAndCompleteText();
}

void runTextDraftInputTests() {
    replacementNormalizesLineBreaksAndSupportsUndoRedo();
    cursorPositionReportsOnlyRealStateChanges();
    inputMethodPreeditDoesNotCommitUntilCommitString();
    inputMethodCommitReplacementUsesCursorRelativeRange();
    draftValidationPreservesSelectionAndHistory();
    draftValidationKeepsImeCompositionIndependent();
    draftHistoryCommandsReportCompositionChanges();
    keyCommandsInsertTextAndReportEditorCommands();
    deleteRequestsElementRemovalWhileBackspaceEditsCharacters();
    enabledDeleteEditsForwardAndSupportsUndoRedo();
    keyCommandsDelegateCursorMovement();
    keyCommandsReportNoChangeForNoopEdits();
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--text-input-only"))) {
        runTextDraftInputTests();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--delete-text-only"))) {
        deleteRequestsElementRemovalWhileBackspaceEditsCharacters();
        enabledDeleteEditsForwardAndSupportsUndoRedo();
        return 0;
    }
#if defined(Q_OS_WIN)
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >= 0,
            "the watermark renderer test requires a system TrueType font");
#endif

    if (app.arguments().contains(QStringLiteral("--watermark-only"))) {
        watermarkRendererIsViewportAnchoredAndSkipsLowAlpha();
        watermarkAlignsLinesWithinTheBlock();
        watermarkWorkerRenderingMatchesGuiWithColdCache();
        watermarkPreviewMatchesExportAtDisplayScale();
        watermarkCacheSupportsConcurrentImagesAndGuiPixmapLifecycle();
        watermarkPreviewCoalescesAndCommitCancelsQueuedPreview();
        watermarkDraftPreviewUsesResolvedTemplateText();
        watermarkIsIncludedInRuntimeExport();
        return 0;
    }

    if (app.arguments().contains(QStringLiteral("--text-wrap-only"))) {
        runAutomaticTextWrappingTests();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--text-zoom-only"))) {
        automaticTextKeepsItsLineBreaksAcrossZoom();
        return 0;
    }

    if (app.arguments().contains(QStringLiteral("--serial-number-only"))) {
        serialNumberFormattedLabelsRenderAndFitBadges();
        bahnschriftCondensedSerialNumberUsesResolvedGlyphBounds();
        serialNumberGlyphBaselinesRemainCentered();
        serialNumberLabelsIgnoreInheritedTextDecorations();
        serialNumberBackgroundUsesTextHatchTexture();
        circleRendersFillAndStrokeWithoutNumber();
        serialNumberTypesRenderExpectedSilhouettesAndSolidSemantics();
        solidSerialNumberChoosesFixedContrastLabelColors();
        textEditorConnectorBuildsSerialBoundConnector();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--text-export-only"))) {
        imageExportFinishesTextInputAndOutlinePreview();
        textToolInitialSelectionFrameRendersAndResizesThroughWidgetEvents(true);
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--text-render-cache-only"))) {
        preparedTextLayoutsMatchUncachedPixelsAndTrackPaintInputs();
        preparedTextLayoutsAreBoundedAndReleasedWithRenderingState();
        preparedTextLayoutsStayOnTheirThreadAndFollowFontDatabaseChanges();
        textBackgroundUsesRectangleHatchTexture();
        textHoverUnderlineRendererDrawsOnlyTheUnderline();
        textDecorationsFollowAlignedLines();
        multilineTextHoverRendererDrawsEveryLineUnderline();
        paintBoundsFollowAlignedWrappedInk();
        connectorAnchorIgnoresPillEdge();
        resizedAlignedTextKeepsCaretClickAndSelectionGeometryConsistent();
        return 0;
    }
    preparedTextLayoutsMatchUncachedPixelsAndTrackPaintInputs();
    runAutomaticTextWrappingTests();
    preparedTextLayoutsAreBoundedAndReleasedWithRenderingState();
    preparedTextLayoutsStayOnTheirThreadAndFollowFontDatabaseChanges();
    serialNumberFormattedLabelsRenderAndFitBadges();
    serialNumberGlyphBaselinesRemainCentered();
    serialNumberLabelsIgnoreInheritedTextDecorations();
    runTextDraftInputTests();
    finishedEditCommitPolicyRequiresViewportAndContent();
    textLayoutMapsDocumentRectsToLocalItemRects();
    resizedAlignedTextKeepsCaretClickAndSelectionGeometryConsistent();
    textFontSizeFallbackIsSharedAcrossCreationAndMeasurement();
    serialNumberBoundTextMeasurementUsesCreatedTextStyle();
    bahnschriftCondensedMeasurementUsesDocumentHeight();
    bahnschriftCondensedSerialNumberUsesResolvedGlyphBounds();
    textElementInfoDecodingBuildsOwnedPreview();
    textSceneItemCopyPreservesCompleteUtf8();
    textStyleConversionsTruncateFontFamilyAtUtf8Boundaries();
    textStyleStateEqualityBoundsFontFamilyLengths();
    demoSerialNumberControlsRespectSelectedMixedDecreaseState();
    demoSerialNumberControlsClampDefaultDecrease();
    textMeasurementBuildsAutoResizeLayoutOverridesFromSnapshots();
    textEditTargetResolvesCreateHitAndSelectedText();
    textEditGeometryAnchorsRespectHorizontalAlignment();
    textEditorViewMapsCanvasHitTestingAndEditingRegion();
    textEditorCaretBlinksResetsAndHonorsSystemFlashTime();
    selectionHitTestingUsesMinimumHandleHitSize();
    selectionHitTestingTreatsTextFramePaddingAsMoveRing();
    selectionHitTestingDistinguishesMoveFromHandles();
    textEditorActivationPreservesSelectToolSelectionBox();
    blankCanvasPressWithSelectedTextBeginsNewDraft();
    selectToolDragRendersSelectionMarquee();
    textToolInitialSelectionFrameRendersAndResizesThroughWidgetEvents();
    textFontWheelPreservesMixedSelectionStyles();
    textEditorDoesNotSynthesizeSelectionControlsWithoutEngineOverlay();
    overlayRectangleRendererHonorsFillStyle();
    sceneRectangleRendererBuildsFillPathForEveryCornerStyle();
    closedLineRendererHonorsFillStyleAndExactClosure();
    longOpenPathsRenderAllCommands();
    textBackgroundUsesRectangleHatchTexture();
    serialNumberBackgroundUsesTextHatchTexture();
    circleRendersFillAndStrokeWithoutNumber();
    serialNumberTypesRenderExpectedSilhouettesAndSolidSemantics();
    solidSerialNumberChoosesFixedContrastLabelColors();
    textHoverUnderlineRendererDrawsOnlyTheUnderline();
    textDecorationsFollowAlignedLines();
    multilineTextHoverRendererDrawsEveryLineUnderline();
    hatchTextureCacheReusesSaturatedStrokeWidths();
    textEditorConnectorBuildsSerialBoundConnector();
    textEditorConnectorAnchorsAtInkEdgeRegardlessOfFill();
    textEditorConnectorUnderlinesWrappedInkNotWrapRectangle();
    paintBoundsFollowAlignedWrappedInk();
    connectorAnchorIgnoresPillEdge();
    wrappedConnectorAnchorIgnoresPillEdge();
    textEditorStylePopupInteractionPreservesDraftUntilItCloses();
    cancelingAnActiveTextDraftDoesNotCommitIt();
    inputMethodEnablementTracksInlineTextEditing();
    widgetPointerFlowPlansSuppressedTextCreate();
    widgetPointerFlowDispatchesShiftClickInTextToolToEngine();
    widgetPointerFlowDispatchesTextToolSelectionPressWithoutCommit();
    widgetPointerFlowDispatchesSelectToolSelectionPressWithoutCommit();
    widgetPointerFlowDispatchesAnyToolSelectionPressWithoutCommit();
    widgetPointerFlowDetectsSelectedTextCopyGesture();
    widgetPointerFlowGivesSelectedTextCopyExclusiveOwnership();
    widgetPointerFlowResolvesCopyFromHitTargetAndModifiers();
    widgetPointerFlowLetsEditorOwnPressInsideDraft();
    textEditorWheelPlansFontSizeStepping();
    compactSceneItemsOwnBorrowedPatchData();
    adaptiveRepaintKeepsSparseRegionsSeparate();
    filterRendererClipsEffectAndPreservesContentAboveIt();
    filterRendererAppliesToBackgroundContent();
    watermarkRendererIsViewportAnchoredAndSkipsLowAlpha();
    watermarkAlignsLinesWithinTheBlock();
    watermarkWorkerRenderingMatchesGuiWithColdCache();
    watermarkPreviewMatchesExportAtDisplayScale();
    watermarkCacheSupportsConcurrentImagesAndGuiPixmapLifecycle();
    adjacentSameTypeFiltersShareTheirPreGroupScene();
    watermarkPreviewCoalescesAndCommitCancelsQueuedPreview();
    watermarkDraftPreviewUsesResolvedTemplateText();
    watermarkIsIncludedInRuntimeExport();
    freeDrawMoveBurstsAreFrameBounded();
    eraserMoveBurstsUseTheLatestSamplePerFrame();
    return 0;
}
