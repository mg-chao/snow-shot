#include "close_release_native_test_support.h"
#include "physical_key_test_support.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/screenrecordingshortcutcontroller.h"
#include "snow_shot/presentation/screenrecordingtoolbarwindow.h"
#include "snow_shot/presentation/components/screenrecordingmodal.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "../src/presentation/recording/screenrecordingselection.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/dpi_stable_window_controller.h"
#include "widgets/popover.h"

#include <QApplication>
#include <QDir>
#include <QDialog>
#include <QDebug>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFrame>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLayout>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QScreen>
#include <QTemporaryDir>
#include <QThread>
#include <QtCore/qtestsupport_core.h>
#include <QTimer>

#ifdef Q_OS_MACOS
#import <AppKit/AppKit.h>
#endif

#include <cstdlib>
#include <array>
#include <iostream>

#if defined(Q_OS_WIN) || defined(_WIN32)
#include <qt_windows.h>
#endif

class ScreenshotFloatingToolPaletteWindowTestAccess {
  public:
    static void edit(ScreenshotFloatingToolPaletteWindow& toolbar, QWidget& editor) {
        toolbar.beginKeyboardFocusInteraction(&editor);
        toolbar.endKeyboardFocusInteraction(&editor);
    }

    static void beginInputFocus(ScreenshotFloatingToolPaletteWindow& toolbar, QWidget& editor) {
#if defined(Q_OS_WIN) || defined(_WIN32)
        // Windows denies SetForegroundWindow to processes that do not own the
        // foreground; joining the foreground thread's input queue for the
        // duration of the interaction makes the toolbar's programmatic
        // activation legal in automation.
        const DWORD foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
        const DWORD currentThread = GetCurrentThreadId();
        const bool joined = foregroundThread != 0 && foregroundThread != currentThread &&
                            AttachThreadInput(currentThread, foregroundThread, TRUE) != FALSE;
#endif
        toolbar.beginKeyboardFocusInteraction(&editor);
#if defined(Q_OS_WIN) || defined(_WIN32)
        if (joined) {
            AttachThreadInput(currentThread, foregroundThread, FALSE);
        }
#endif
    }
};

class ScreenRecordingAreaWindowTestAccess {
  public:
    static void beginRegionDrag(ScreenRecordingAreaWindow& area) {
        area.beginRegionDrag(area.recordingRegion().topLeft(), Qt::LeftEdge);
    }
    static void cancelRegionDrag(ScreenRecordingAreaWindow& area) {
        area.cancelRegionInteraction();
    }
    static QByteArray history(const ScreenRecordingAreaWindow& area) {
        return area.m_canvasRuntime->serializeDocumentHistory();
    }
};

class ScreenRecordingToolbarWindowTestAccess {
  public:
    static void cursor(ScreenRecordingToolbarWindow& toolbar, const QPoint& position) {
        toolbar.m_autoHideCursorPositionOverride = position;
        toolbar.refreshAutoHideControl();
    }
};

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

PhysicalKeyEvent keyEvent(QEvent::Type type, Qt::Key key,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier,
                          bool autoRepeat = false) {
    return PhysicalKeyEvent(type, key, modifiers, QString(), autoRepeat);
}

void press(QWidget& receiver, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier,
           bool autoRepeat = false) {
    auto event = keyEvent(QEvent::KeyPress, key, modifiers, autoRepeat);
    QCoreApplication::sendEvent(&receiver, &event);
    auto release = keyEvent(QEvent::KeyRelease, key, modifiers);
    QCoreApplication::sendEvent(&receiver, &release);
}

void focus(QWidget& widget) {
    widget.window()->activateWindow();
    widget.setFocus(Qt::OtherFocusReason);
    QCoreApplication::processEvents();
}

void drawRectangle(SnowCanvasWidget& canvas) {
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "shape should activate");
    const auto mouse = [&canvas](QEvent::Type type, QPointF position, Qt::MouseButton button,
                                 Qt::MouseButtons buttons) {
        QMouseEvent event(type, position, position, position, button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(&canvas, &event);
    };
    mouse(QEvent::MouseButtonPress, {30, 30}, Qt::LeftButton, Qt::LeftButton);
    mouse(QEvent::MouseMove, {100, 80}, Qt::NoButton, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, {100, 80}, Qt::LeftButton, Qt::NoButton);
    require(canvas.canvasHistoryState().canUndo, "drawing should create undo history");
}

void requireFocusPolicy(QWidget& widget, bool acceptsFocus) {
    require(widget.focusPolicy() == (acceptsFocus ? Qt::StrongFocus : Qt::NoFocus) &&
                widget.testAttribute(Qt::WA_ShowWithoutActivating) != acceptsFocus,
            "window focus policy must survive preparation and text editing");
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        const auto style = GetWindowLongPtrW(reinterpret_cast<HWND>(widget.winId()), GWL_EXSTYLE);
        require(((style & WS_EX_NOACTIVATE) == 0) == acceptsFocus,
                "native activation policy must match recording keyboard availability");
    }
#endif
}

#ifdef Q_OS_MACOS
void nativeRecordingWindowPoliciesSurviveInputAndVisibilityChanges() {
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(40, 40, 321, 239));
    area.setWebcamOverlay(QRectF(20, 20, 100, 100), area.recordingRegion().size());
    toolbar.setTransientOwnerWindow(&area);
    toolbar.placeForRecordingRegion(area.recordingRegion());
    for (int iteration = 0; iteration < 2; ++iteration) {
        area.show();
        toolbar.showAndActivate();
        QCoreApplication::processEvents();
        NSWindow* areaWindow = reinterpret_cast<NSView*>(area.winId()).window;
        NSWindow* toolbarWindow = reinterpret_cast<NSView*>(toolbar.winId()).window;
        require(areaWindow && toolbarWindow && toolbarWindow.level > areaWindow.level,
                "the native recording toolbar must remain above its drawing area");
        QWidget* webcamTools =
            area.findChild<QWidget*>(QStringLiteral("screenRecordingWebcamOrientationToolbar"));
        require(webcamTools, "the webcam preview must have an orientation toolbar");
        for (QWidget* control :
             {static_cast<QWidget*>(&toolbar), toolbar.autoHideControlWindow(), webcamTools}) {
            NSWindow* window = reinterpret_cast<NSView*>(control->winId()).window;
            require(window && !(window.styleMask & NSWindowStyleMaskResizable),
                    "recording toolbar edges must not offer native window resizing");
        }
        const auto spaces = NSWindowCollectionBehaviorCanJoinAllSpaces |
                            NSWindowCollectionBehaviorFullScreenAuxiliary;
        require((areaWindow.collectionBehavior & spaces) == spaces &&
                    (toolbarWindow.collectionBehavior & spaces) == spaces &&
                    !areaWindow.hidesOnDeactivate && !toolbarWindow.hidesOnDeactivate,
                "recording controls must remain available in fullscreen Spaces");
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::PassThrough);
        require(areaWindow.ignoresMouseEvents,
                "pass-through must route native input to underlying applications");
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
        require(!areaWindow.ignoresMouseEvents, "drawing mode must accept native input");
        toolbar.hide();
        area.hide();
    }
}
#endif

void recordingToolbarTakesFocusWhenOpenedOrStarted() {
    ScreenRecordingToolbarWindow toolbar;
    QLineEdit otherWindow;
    otherWindow.show();
    for (const bool alreadyVisible : {false, true}) {
        if (alreadyVisible) {
            toolbar.show();
        }
        focus(otherWindow);
        require(QApplication::focusWidget() == &otherWindow,
                "another window must own focus before recording opens or starts");
        toolbar.showAndActivate();
        QCoreApplication::processEvents();
        require(toolbar.isActiveWindow() && QApplication::focusWidget() == &toolbar,
                "opening or starting recording must activate and focus the toolbar");
    }
}

void recordingToolbarKeepsFocusAfterEditingAndSurfaceRestoration() {
    ScreenRecordingToolbarWindow recording;
    ScreenshotFloatingToolPaletteWindow screenshot{ScreenshotToolPalette::Options{}};
    for (auto* toolbar :
         {static_cast<ScreenshotFloatingToolPaletteWindow*>(&recording), &screenshot}) {
        const bool acceptsFocus = toolbar == &recording;
        toolbar->prepareForDisplay();
        toolbar->show();
        QCoreApplication::processEvents();
        requireFocusPolicy(*toolbar, acceptsFocus);
        QLineEdit editor(toolbar);
        editor.show();
        ScreenshotFloatingToolPaletteWindowTestAccess::edit(*toolbar, editor);
        requireFocusPolicy(*toolbar, acceptsFocus);
        toolbar->releaseNativeSurface();
        toolbar->restoreNativeSurface();
        toolbar->show();
        QCoreApplication::processEvents();
        requireFocusPolicy(*toolbar, acceptsFocus);
    }
}

void recordingSelectionEditsAnnotationsAndPreservesPassThrough() {
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(
        ScreenshotGeometryMapper::physicalRectForScreen(*QGuiApplication::primaryScreen())
            .adjusted(20, 20, -20, -20));
    auto& palette = *toolbar.palette();
    auto& canvas = *area.canvas();
    snow_shot::presentation::recording::connectScreenRecordingSelection(palette, area, area);
    area.show();
    toolbar.show();
    toolbar.prepareForDisplay();
    QCoreApplication::processEvents();

    adqt::widgets::AdButton* select = nullptr;
    for (auto* button :
         palette.mainPanel()->findChildren<adqt::widgets::AdButton*>(Qt::FindDirectChildrenOnly)) {
        if (button->property("screenshotToolbarItemId") == QStringLiteral("select")) {
            select = button;
            break;
        }
    }
    auto* settings = palette.findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenRecordingExportSettings"));
    require(select != nullptr && settings != nullptr && select->isVisible(),
            "the recording toolbar must expose Select elements");
    QLayout* layout = palette.mainPanel()->layout();
    const int exportIndex = layout->indexOf(settings);
    const int selectIndex = layout->indexOf(select);
    require(exportIndex >= 0 && selectIndex > exportIndex,
            "Select elements must follow Export Settings in the main toolbar");
    for (int index = exportIndex + 1; index < selectIndex; ++index) {
        require(layout->itemAt(index)->widget() == nullptr,
                "Export Settings and Select elements must share a group without a separator");
    }
    QWidget* nextWidget = nullptr;
    for (int index = selectIndex + 1; index < layout->count() && nextWidget == nullptr; ++index) {
        nextWidget = layout->itemAt(index)->widget();
    }
    require(qobject_cast<QFrame*>(nextWidget) != nullptr &&
                nextWidget->x() > select->geometry().right(),
            "the recording group separator must appear immediately after Select elements");
    for (int index = exportIndex + 1; index < layout->count(); ++index) {
        auto* nextButton = qobject_cast<adqt::widgets::AdButton*>(layout->itemAt(index)->widget());
        if (nextButton != nullptr) {
            require(nextButton == select && select->x() > settings->geometry().right(),
                    "Select elements must be the first tool to the right of Export Settings");
            break;
        }
    }

    for (const auto state : {ScreenshotToolPalette::RecordingState::Idle,
                             ScreenshotToolPalette::RecordingState::Recording,
                             ScreenshotToolPalette::RecordingState::Paused}) {
        palette.setRecordingState(state);
        area.setRecordingState(state);
        if (!palette.recordingExportSettingsVisible()) {
            settings->click();
        }
        select->click();
        require(palette.activeTool() == ScreenshotToolPalette::Tool::Select &&
                    !palette.recordingExportSettingsVisible() &&
                    canvas.canvasTool() == SnowCanvasTool::Select && canvas.interactionEnabled() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::Drawing,
                "Select must replace Export Settings and enable annotation interaction");
        require(select->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Solid,
                "Select must retain its active appearance");
        area.setDrawingBlocked(true);
        require(!canvas.interactionEnabled(), "busy operations must block selection interaction");
        area.setDrawingBlocked(false);
        require(canvas.interactionEnabled(), "selection must resume after busy operations");
        select->click();
        require(!palette.activeTool().has_value() && !canvas.interactionEnabled() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing &&
                    palette.recordingExportSettingsVisible(),
                "clicking active Select must restore Export settings and region editing");
        select->click();
        settings->click();
        require(!palette.activeTool().has_value() && palette.recordingExportSettingsVisible() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing,
                "Export Settings must leave selection and restore region editing mode");
        palette.setActiveTool(ScreenshotToolPalette::Tool::Shape);
        require(palette.activateToolShortcut(ScreenshotToolPalette::Tool::Select) &&
                    canvas.canvasTool() == SnowCanvasTool::Select && canvas.interactionEnabled(),
                "explicit selection activation must leave a drawing tool");
        palette.clearActiveTool();
        emit palette.selectRequested();
        require(area.inputMode() == ScreenRecordingAreaWindow::InputMode::PassThrough,
                "deactivating drawing must keep the existing pass-through behavior");
        require(palette.activateDrawingShortcut(QStringLiteral("shape")) &&
                    palette.activeTool() == ScreenshotToolPalette::Tool::Shape,
                "drawing shortcut must activate its tool");
        require(palette.activateDrawingShortcut(QStringLiteral("shape")) &&
                    !palette.activeTool().has_value() && palette.recordingExportSettingsVisible() &&
                    !canvas.interactionEnabled() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing,
                "repeating a drawing shortcut must restore Export settings and region editing");
        require(palette.activateToolShortcut(ScreenshotToolPalette::Tool::Select) &&
                    canvas.interactionEnabled() && !palette.recordingExportSettingsVisible(),
                "Select shortcut must resume annotation interaction");
        require(palette.activateToolShortcut(ScreenshotToolPalette::Tool::Select) &&
                    !palette.activeTool().has_value() && !canvas.interactionEnabled() &&
                    palette.recordingExportSettingsVisible() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing,
                "repeating the Select shortcut must restore Export settings");
        settings->click();
        settings->click();
        require(palette.recordingExportSettingsVisible(),
                "repeated Export Settings must stay selected");
    }

    select->click();
    drawRectangle(canvas);
    require(canvas.setCanvasTool(SnowCanvasTool::Select), "selection tool should activate");
    const auto clickCanvas = [&canvas](QPointF position) {
        QMouseEvent down(QEvent::MouseButtonPress, position, position, position, Qt::LeftButton,
                         Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&canvas, &down);
        QMouseEvent up(QEvent::MouseButtonRelease, position, position, position, Qt::LeftButton,
                       Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&canvas, &up);
    };
    clickCanvas({30, 55});
    require(canvas.canvasStyleToolbarState().source ==
                SnowCanvasStyleToolbarSource::SelectedRectangle,
            "Select must select an existing recording annotation");
    palette.prepareForDisplay();
    auto* duplicate = palette.findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotDuplicateSelectionButton"));
    auto* remove = palette.findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotDeleteSelectionButton"));
    require(duplicate != nullptr && remove != nullptr && duplicate->isEnabled() &&
                remove->isEnabled(),
            "selection actions must become available for a selected annotation");
    const auto expectChange = [&area](const auto& action) {
        const QByteArray before = ScreenRecordingAreaWindowTestAccess::history(area);
        action();
        require(ScreenRecordingAreaWindowTestAccess::history(area) != before,
                "selection actions must change recording canvas history");
    };
    expectChange([&]() { emit palette.selectionOpacityChanged(0.5); });
    expectChange([&]() { duplicate->click(); });
    expectChange([&]() { emit palette.sendSelectionToBackRequested(); });
    expectChange([&]() { emit palette.bringSelectionToFrontRequested(); });
    expectChange([&]() { emit palette.sendSelectionBackwardRequested(); });
    expectChange([&]() { emit palette.bringSelectionForwardRequested(); });
    expectChange([&]() { remove->click(); });
    clickCanvas({30, 55});
    require(canvas.canvasStyleToolbarState().source ==
                SnowCanvasStyleToolbarSource::SelectedRectangle,
            "deleting a duplicated annotation must preserve the original");
    remove->click();
    clickCanvas({30, 55});
    require(canvas.canvasStyleToolbarState().source !=
                SnowCanvasStyleToolbarSource::SelectedRectangle,
            "Delete must remove the selected recording annotation");
    const auto resetCanvas = [&] {
        palette.setActiveTool(ScreenshotToolPalette::Tool::Eraser);
        palette.prepareForDisplay();
        auto* reset = palette.findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotResetCanvasButton"));
        require(reset != nullptr && reset->isEnabled(),
                "recording eraser reset must work with or without selection");
        reset->click();
    };
    for (const bool selected : {false, true}) {
        drawRectangle(canvas);
        require(canvas.setCanvasTool(SnowCanvasTool::Select), "Select should activate");
        clickCanvas({30, 55});
        require(canvas.duplicateSelected(), "reset fixture should contain multiple elements");
        if (!selected) {
            require(canvas.resetEditingState(), "reset fixture should clear selection");
        }
        resetCanvas();
        // Reset deletes every annotation as a single undoable action: the
        // canvas empties while the deletion itself stays undoable.
        require(canvas.canvasHistoryState().canUndo && !canvas.canvasHistoryState().canRedo,
                "recording reset should clear the canvas as one undoable action");
        require(canvas.undo(), "recording reset undo should restore the annotations");
        require(canvas.redo(), "recording reset redo should re-apply the deletion");
        clickCanvas({30, 55});
        require(canvas.canvasStyleToolbarState().source !=
                    SnowCanvasStyleToolbarSource::SelectedRectangle,
                "recording reset must remove unselected annotations as well");
        const QByteArray beforeEmptyReset = ScreenRecordingAreaWindowTestAccess::history(area);
        resetCanvas();
        require(ScreenRecordingAreaWindowTestAccess::history(area) == beforeEmptyReset,
                "resetting an empty recording canvas should be harmless");
    }
}

void recordingControlShortcutsFollowButtonsAndSettings() {
    const snow_shot::storage::ScreenRecordingShortcutSettings settings;
    const auto defaults = settings.allShortcuts();
    require(snow_shot::shortcuts::portableTextList(defaults.value(QStringLiteral("export"))) ==
                    QStringList{QStringLiteral("Ctrl+E")} &&
                snow_shot::shortcuts::portableTextList(defaults.value(
                    QStringLiteral("toggle_recording"))) == QStringList{QStringLiteral("Ctrl+S")} &&
                snow_shot::shortcuts::portableTextList(defaults.value(QStringLiteral(
                    "copy_to_clipboard"))) == QStringList{QStringLiteral("Ctrl+C")} &&
                snow_shot::shortcuts::portableTextList(defaults.value(
                    QStringLiteral("end_recording"))) == QStringList{QStringLiteral("Esc")},
            "recording controls must have the requested defaults");
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(
        ScreenshotGeometryMapper::physicalRectForScreen(*QGuiApplication::primaryScreen())
            .adjusted(20, 20, -20, -20));
    auto& palette = *toolbar.palette();
    ScreenRecordingShortcutController controller(area, toolbar);
    int starts = 0, exports = 0, pauses = 0, resumes = 0, copies = 0, ends = 0;
    QObject::connect(&palette, &ScreenshotToolPalette::recordingStartRequested, &area,
                     [&]() { ++starts; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingStopRequested, &area,
                     [&]() { ++exports; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingPauseRequested, &area,
                     [&]() { ++pauses; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingResumeRequested, &area,
                     [&]() { ++resumes; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingCopyRequested, &area,
                     [&]() { ++copies; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingCloseRequested, &area,
                     [&]() { ++ends; });
    const auto total = [&]() { return starts + exports + pauses + resumes + copies + ends; };
    const auto pressAll = [&](QWidget& receiver, bool repeat = false) {
        press(receiver, Qt::Key_E, Qt::ControlModifier, repeat);
        press(receiver, Qt::Key_S, Qt::ControlModifier, repeat);
        press(receiver, Qt::Key_C, Qt::ControlModifier, repeat);
        press(receiver, Qt::Key_Escape, Qt::NoModifier, repeat);
    };
    area.show();
    toolbar.show();
    focus(toolbar);
    auto closePress = keyEvent(QEvent::KeyPress, Qt::Key_Escape);
    QApplication::sendEvent(&toolbar, &closePress);
    require(ends == 0 && toolbar.isVisible(), "recording must stay open while Escape is held");
    auto closeRepeat = keyEvent(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, true);
    QApplication::sendEvent(&toolbar, &closeRepeat);
    require(ends == 0, "held Escape must not end recording");
    auto closeRelease = keyEvent(QEvent::KeyRelease, Qt::Key_Escape);
    QApplication::sendEvent(&toolbar, &closeRelease);
    require(ends == 1, "Escape release must end recording once");
    ends = 0;
    pressAll(toolbar);
    require(starts == 1 && ends == 1 && exports == 0 && copies == 0 && pauses == 0 && resumes == 0,
            "idle shortcuts must only start or end the recording session");
    palette.setRecordingState(ScreenshotToolPalette::RecordingState::Recording);
    pressAll(area);
    require(starts == 1 && exports == 1 && pauses == 1 && resumes == 0 && copies == 1 && ends == 2,
            "recording shortcuts must export, pause, copy or end exactly once");
    palette.setRecordingState(ScreenshotToolPalette::RecordingState::Paused);
    pressAll(*area.canvas());
    require(exports == 2 && pauses == 1 && resumes == 1 && copies == 2 && ends == 3,
            "paused shortcuts must export, resume, copy or end exactly once");
    const int beforeRepeat = total();
    pressAll(toolbar, true);
    require(total() == beforeRepeat, "key repeat must not trigger recording commands");
    using Status = ScreenshotToolPalette::RecordingSessionStatus;
    for (const auto status :
         {Status::countingDown(), Status::starting(), Status::stopping(), Status::pausedStopping(),
          Status::copying(), Status::pausedCopying()}) {
        palette.setRecordingSession(status);
        area.setDrawingBlocked(true);
        const int beforeClose = ends;
        const int beforeCommands = total() - ends;
        pressAll(toolbar);
        pressAll(area);
        require(ends == beforeClose + 2 && total() - ends == beforeCommands,
                "busy recording must allow exit from both windows while locking capture commands");
    }
    palette.setRecordingSession(ScreenshotToolPalette::RecordingSessionStatus::paused());
    area.setDrawingBlocked(false);
    const int before = total();
    QLineEdit editor(&toolbar);
    editor.setText(QStringLiteral("recording shortcut text"));
    editor.show();
    focus(editor);
    pressAll(editor);
    editor.hide();
    focus(toolbar);
    require(total() == before, "editable controls must retain recording shortcut input");
    require(area.canvas()->setCanvasTool(SnowCanvasTool::Text), "text tool should activate");
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    const QPointF position(160, 100);
    QMouseEvent down(QEvent::MouseButtonPress, position, position, position, Qt::LeftButton,
                     Qt::LeftButton, Qt::NoModifier);
    QMouseEvent up(QEvent::MouseButtonRelease, position, position, position, Qt::LeftButton,
                   Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(area.canvas(), &down);
    QCoreApplication::sendEvent(area.canvas(), &up);
    require(area.canvas()->hasActiveTextEditing(), "canvas text editing should start");
    pressAll(*area.canvas());
    require(total() == before, "canvas text editing must not dispatch recording commands");
    static_cast<void>(area.canvas()->cancelActiveTextEditing());
    focus(toolbar);
    QWidget unrelated;
    unrelated.show();
    pressAll(unrelated);
    toolbar.hide();
    pressAll(area);
    toolbar.show();
    area.hide();
    pressAll(toolbar);
    area.show();
    focus(toolbar);
    require(total() == before, "unrelated and hidden windows must not dispatch recording commands");
    require(!palette.activateRecordingShortcut(QStringLiteral("unsupported")),
            "unknown recording actions must not activate a button");
    auto* exportButton =
        palette.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenRecordingStop"));
    const QString originalExportDisplay = snow_shot::presentation::formatShortcutDisplayText(
        snow_shot::shortcuts::bindingFromPortableText(QStringLiteral("Ctrl+E")));
    require(exportButton != nullptr && exportButton->toolTip().contains(originalExportDisplay),
            "export tooltip must show its configured shortcut");
    require(settings.setShortcuts(QStringLiteral("export"),
                                  {QStringLiteral("F12"), QStringLiteral("Ctrl+F12")}),
            "recording actions must support two configurable keys");
    press(toolbar, Qt::Key_E, Qt::ControlModifier);
    require(total() == before, "reconfiguration must remove the old binding immediately");
    press(toolbar, Qt::Key_F12);
    palette.clearActiveTool();
    QWidget popup(&toolbar, Qt::Tool);
    emit palette.materializedScope(&popup);
    popup.show();
    press(popup, Qt::Key_F12, Qt::ControlModifier);
    popup.hide();
    require(exports == 4 && exportButton->toolTip().contains(QStringLiteral("F12")) &&
                !exportButton->toolTip().contains(originalExportDisplay),
            "both new keys and tooltip hints must update immediately, including popups");
    require(settings.setShortcuts(QStringLiteral("export"), {}),
            "recording shortcut may be cleared");
    focus(toolbar);
    press(toolbar, Qt::Key_F12);
    require(exports == 4 && exportButton->toolTip() == QStringLiteral("Stop recording"),
            "cleared shortcuts must remove bindings and hints");
    require(settings.setAllShortcutsAtomic(defaults), "recording defaults must be restorable");
}

void recordingShortcutPriorityFollowsSession() {
    namespace storage = snow_shot::storage;
    using Status = ScreenshotToolPalette::RecordingSessionStatus;
    const storage::ScreenRecordingShortcutSettings recording;
    const storage::DrawingShortcutSettings drawing;
    const storage::ScreenshotShortcutSettings history;
    const auto stop = QStringLiteral("export");
    const auto undo = QStringLiteral("undo");
    const auto savedStop = recording.shortcuts(stop);
    const auto savedArrow = drawing.arrow();
    const auto savedUndo = history.shortcuts(undo);
    const auto restore = qScopeGuard([&] {
        require(drawing.setArrow(savedArrow) && history.setShortcuts(undo, savedUndo) &&
                    recording.setShortcuts(stop, savedStop),
                "restore recording priority test shortcuts");
    });

    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(30, 30, 320, 240));
    ScreenRecordingShortcutController controller(area, toolbar);
    auto& palette = *toolbar.palette();
    int stops = 0;
    int arrows = 0;
    int copies = 0;
    int undos = 0;
    QObject::connect(&palette, &ScreenshotToolPalette::recordingStopRequested, &area,
                     [&] { ++stops; });
    QObject::connect(&palette, &ScreenshotToolPalette::arrowRequested, &area, [&] { ++arrows; });
    QObject::connect(&palette, &ScreenshotToolPalette::recordingCopyRequested, &area,
                     [&] { ++copies; });
    QObject::connect(&palette, &ScreenshotToolPalette::undoRequested, &area, [&] { ++undos; });
    area.show();
    toolbar.show();
    focus(toolbar);

    const snow_shot::shortcuts::ShortcutBindingList shared{QStringLiteral("F11")};
    require(recording.setShortcuts(stop, shared) && drawing.setArrow(shared),
            "Stop and Arrow can share a shortcut across recording contexts");
    press(toolbar, Qt::Key_F11);
    require(stops == 0 && arrows == 1, "Arrow owns F11 before recording starts");
    palette.clearActiveTool();
    palette.setRecordingSession(Status::recording());
    press(area, Qt::Key_F11);
    palette.setRecordingSession(Status::paused());
    press(toolbar, Qt::Key_F11);
    require(stops == 2 && arrows == 1, "Stop owns F11 during recording and while paused");
    palette.setRecordingSession(Status::pausedStopping());
    press(toolbar, Qt::Key_F11);
    require(stops == 2 && arrows == 1, "a pending Stop operation still reserves F11");
    palette.setRecordingSession(Status::idle());
    press(toolbar, Qt::Key_F11);
    require(stops == 2 && arrows == 2, "returning to idle restores the Arrow shortcut");

    QWidget trim;
    palette.setRecordingTrimPanel(&trim, false);
    press(toolbar, Qt::Key_F11);
    press(toolbar, Qt::Key_C, Qt::ControlModifier);
    require(copies == 1 && arrows == 2 && stops == 2,
            "trimming enables Copy while excluding both drawing and Stop");
    palette.setRecordingTrimPanel(&trim, true);
    press(toolbar, Qt::Key_C, Qt::ControlModifier);
    require(copies == 1, "busy trim operations must suppress Copy");
    palette.setRecordingTrimPanel(nullptr, false);

    require(recording.setShortcuts(stop, savedStop) && drawing.setArrow(savedArrow) &&
                history.setShortcuts(undo, shared) && !drawing.setArrow(shared),
            "Arrow cannot be assigned a key that always belongs to Undo");
    // Bypass normal edit validation to exercise a preexisting colliding alias.
    require(storage::ApplicationStorage::instance().configuration().setValue(
                QStringLiteral("drawing_shortcuts/arrow"), QJsonArray{QStringLiteral("F11")}),
            "simulate a saved Undo and Arrow collision");
    palette.setHistoryState({true, false});
    press(area, Qt::Key_F11);
    require(undos == 1 && arrows == 2, "Undo takes precedence over the colliding Arrow tool");
    palette.setHistoryState({});
    press(toolbar, Qt::Key_F11);
    require(undos == 1 && arrows == 2, "an empty Undo stack must never select Arrow");
}

void recordingModalsBlockSessionShortcuts() {
    namespace storage = snow_shot::storage;
    const storage::DrawingShortcutSettings drawing;
    const storage::ScreenRecordingShortcutSettings recording;
    const auto savedShape = drawing.shape();
    const auto savedRecording = recording.allShortcuts();
    const auto restore = qScopeGuard([&] {
        require(drawing.setShape(savedShape) && recording.setAllShortcutsAtomic(savedRecording),
                "restore recording modal shortcut settings");
    });
    require(
        drawing.setShape({QStringLiteral("F6")}) &&
            recording.setShortcuts(QStringLiteral("toggle_recording"), {QStringLiteral("F8")}) &&
            recording.setShortcuts(QStringLiteral("end_recording"), {QStringLiteral("F9")}),
        "configure independent drawing and recording modal shortcuts");

    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(40, 40, 320, 240));
    toolbar.setTransientOwnerWindow(&area);
    ScreenRecordingShortcutController shortcuts(area, toolbar);
    auto* palette = toolbar.palette();
    int shapes = 0;
    int starts = 0;
    int closes = 0;
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&] { ++shapes; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingStartRequested, &area,
                     [&] { ++starts; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingCloseRequested, &area,
                     [&] { ++closes; });
    const auto pressCommands = [&](QWidget& receiver) {
        palette->clearActiveTool();
        press(receiver, Qt::Key_F6);
        press(receiver, Qt::Key_F8);
        press(receiver, Qt::Key_F9);
    };
    area.show();
    toolbar.show();
    focus(area);
    pressCommands(area);
    require(shapes == 1 && starts == 1 && closes == 1,
            "recording modal fixture shortcuts must activate before the modal opens");

    auto* modal = snow_shot::presentation::createScreenRecordingModal(&area, &area);
    auto* button = new adqt::widgets::AdButton;
    modal->setContentWidget(button);
    modal->setInitialFocusWidget(button);
    modal->open();
    QCoreApplication::processEvents();
    require(modal->isOpen() && button->isVisible() &&
                !snow_shot::presentation::WindowShortcutManager::focusAcceptsTextInput(button),
            "recording modal must present a noneditable shortcut receiver");
    for (QWidget* receiver : {static_cast<QWidget*>(button), static_cast<QWidget*>(&area),
                              static_cast<QWidget*>(&toolbar)}) {
        pressCommands(*receiver);
        require(shapes == 1 && starts == 1 && closes == 1 && modal->isOpen(),
                "recording modals must block drawing and recording controls from every surface");
    }
    modal->close();
    QCoreApplication::processEvents();
    focus(area);
    pressCommands(area);
    require(shapes == 2 && starts == 2 && closes == 2,
            "drawing and recording shortcuts must resume after closing the recording modal");
}

void recordingOptionPopoversOwnKeyboardInput() {
    namespace storage = snow_shot::storage;
    const storage::DrawingShortcutSettings drawing;
    const storage::ScreenRecordingShortcutSettings recording;
    const auto savedShape = drawing.shape();
    const auto savedRecording = recording.allShortcuts();
    const auto restore = qScopeGuard([&] {
        require(drawing.setShape(savedShape) && recording.setAllShortcutsAtomic(savedRecording),
                "restore keyboard options shortcut settings");
    });
    require(drawing.setShape({QStringLiteral("Space"), QStringLiteral("Down")}) &&
                recording.setShortcuts(QStringLiteral("toggle_recording"),
                                       {QStringLiteral("F8"), QStringLiteral("Alt+Down")}) &&
                recording.setShortcuts(QStringLiteral("end_recording"), {QStringLiteral("Esc")}),
            "configure shortcuts that keyboard options must suppress");
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(40, 40, 320, 240));
    toolbar.setTransientOwnerWindow(&area);
    auto* palette = toolbar.palette();
    auto* exportSettings = palette->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenRecordingExportSettings"));
    require(exportSettings != nullptr, "keyboard options require the export settings row");
    if (!palette->recordingExportSettingsVisible())
        exportSettings->click();
    require(palette->recordingExportSettingsVisible(),
            "keyboard shortcut fixture must open the export settings row");
    ScreenRecordingShortcutController shortcuts(area, toolbar);
    int shapes = 0, starts = 0, closes = 0;
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&] { ++shapes; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingStartRequested, &area,
                     [&] { ++starts; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingCloseRequested, &area,
                     [&] { ++closes; });
    area.show();
    toolbar.show();
    const auto verifyPopover = [&](adqt::widgets::AdPopover* popup, const QString& optionName) {
        require(popup && popup->sourceWidget(), "recording options trigger exists");
        auto* trigger = popup->sourceWidget();
        focus(*trigger);
        press(*trigger, Qt::Key_Down);
        QCoreApplication::processEvents();
        require(popup->isVisible() && popup->contentWidget() && shapes == 0,
                "Down opens recording options before the drawing shortcut");
        auto* option = popup->contentWidget()->findChild<adqt::widgets::AdCheckbox*>(optionName);
        require(option && option->isChecked() && QApplication::focusWidget() == option,
                "Down focuses the first checked recording option");
        press(*option, Qt::Key_Space);
        require(!option->isChecked() && shapes == 0 && popup->isVisible(),
                "Space must edit the checkbox without activating the drawing shortcut");
        press(*option, Qt::Key_F8);
        require(starts == 0 && popup->isVisible(),
                "recording commands must remain suppressed while editing popover options");
        auto escape = keyEvent(QEvent::KeyPress, Qt::Key_Escape);
        QCoreApplication::sendEvent(option, &escape);
        QCoreApplication::processEvents();
        require(!popup->isVisible() && closes == 0, "Escape dismisses only the popover");
        require(QApplication::focusWidget() == trigger,
                "Escape restores focus to the popover's trigger");
        auto escapeRelease = keyEvent(QEvent::KeyRelease, Qt::Key_Escape);
        QCoreApplication::sendEvent(trigger, &escapeRelease);
        require(closes == 0, "dismissing options must not arm the close-on-release shortcut");
        focus(*trigger);
        press(*trigger, Qt::Key_Down, Qt::AltModifier);
        require(popup->isVisible() && popup->contentWidget() && starts == 0,
                "Alt+Down opens recording options before the recording shortcut");
        option = popup->contentWidget()->findChild<adqt::widgets::AdCheckbox*>(optionName);
        require(option && !option->isChecked(), "reopening restores the changed option");

        // Simulate clicking another focusable button without activating its command.
        auto* otherPopup = popup == palette->recordingKeyboardPopover()
                               ? palette->recordingFollowMousePopover()
                               : palette->recordingKeyboardPopover();
        auto* outside = qobject_cast<adqt::widgets::AdButton*>(otherPopup->sourceWidget());
        require(outside, "the adjacent popover has a focusable trigger button");
        const QPoint local = outside->rect().center();
        QMouseEvent outsidePress(
            QEvent::MouseButtonPress, local, outside->mapTo(outside->window(), local),
            outside->mapToGlobal(local), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(outside, &outsidePress);
        outside->setDown(false);
        // Qt does not assign click focus for a synthetic press.
        focus(*outside);
        require(!popup->isVisible() && QApplication::focusWidget() == outside,
                "outside press closes the popover and leaves focus on the clicked control");
    };
    verifyPopover(palette->recordingKeyboardPopover(),
                  QStringLiteral("screenRecordingRecordNumberKeys"));
    require(!palette->recordingKeyboardOptions().recordNumberKeys,
            "Space updates the keystroke option");
    verifyPopover(palette->recordingFollowMousePopover(),
                  QStringLiteral("screenRecordingFollowMouseSmoothMovement"));
    require(!palette->recordingFollowMouseEnabled(), "editing options leaves Follow mouse off");
    auto* follow = palette->recordingFollowMousePopover()->sourceWidget();
    focus(*follow);
    press(*follow, Qt::Key_Space);
    require(palette->recordingFollowMouseEnabled() && shapes == 0,
            "Space on the Follow mouse button toggles it without drawing");
    press(*follow, Qt::Key_Space);
    require(!palette->recordingFollowMouseEnabled() && shapes == 0,
            "Space on the Follow mouse button can turn it off again");
    focus(area);
    press(area, Qt::Key_F8);
    press(area, Qt::Key_Escape);
    require(starts == 1 && closes == 1, "recording shortcuts must resume after options close");
}

void autoHiddenRecordingToolbarRetainsAreaShortcuts() {
    namespace storage = snow_shot::storage;
    namespace layout = snow_shot::presentation::toolbar_layout;
    const storage::RecordingSettings recording;
    const storage::ScreenshotToolbarSettings toolbarSettings;
    const storage::DrawingShortcutSettings drawing;
    const storage::ScreenRecordingShortcutSettings shortcutsSettings;
    constexpr auto drawingKind = storage::ScreenshotToolbarLayoutKind::DrawingTools;
    constexpr auto actionKind = storage::ScreenshotToolbarLayoutKind::RecordingActionTools;
    const bool savedAutoHide = recording.autoHideToolbar();
    const auto savedDrawing = toolbarSettings.layout(drawingKind);
    const auto savedActions = toolbarSettings.layout(actionKind);
    const auto savedShapeShortcut = drawing.shape();
    const auto savedRecordingShortcuts = shortcutsSettings.allShortcuts();
    const auto restore = qScopeGuard([&] {
        require(recording.setAutoHideToolbar(savedAutoHide) &&
                    toolbarSettings.setLayout(drawingKind, savedDrawing) &&
                    toolbarSettings.setLayout(actionKind, savedActions) &&
                    drawing.setShape(savedShapeShortcut) &&
                    shortcutsSettings.setAllShortcutsAtomic(savedRecordingShortcuts),
                "restore auto-hidden toolbar shortcut fixture settings");
    });
    auto hiddenActions = layout::defaultOrder(actionKind);
    hiddenActions.removeAll(QStringLiteral("start-stop"));
    require(
        recording.setAutoHideToolbar(true) &&
            toolbarSettings.setLayout(drawingKind, {{}, layout::defaultOrder(drawingKind)}) &&
            toolbarSettings.setLayout(actionKind,
                                      {{{QStringLiteral("start-stop")}}, hiddenActions}) &&
            drawing.setShape({QStringLiteral("F6")}) &&
            shortcutsSettings.setShortcuts(QStringLiteral("toggle_recording"),
                                           {QStringLiteral("F8")}) &&
            shortcutsSettings.setShortcuts(QStringLiteral("end_recording"), {QStringLiteral("F9")}),
        "configure compact recording controls and independent hidden-toolbar shortcuts");

    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    QScreen* screen = QGuiApplication::primaryScreen();
    require(screen != nullptr, "hidden-toolbar shortcut fixture requires a screen");
    const QRect bounds = screen->geometry();
    const QRect logicalRegion(bounds.topLeft() + QPoint(80, 80), QSize(320, 240));
#ifdef Q_OS_MACOS
    const QRect region = logicalRegion;
#else
    const QRect region = ScreenshotGeometryMapper::nativeRectForLogicalRect(
        logicalRegion, bounds, ScreenshotGeometryMapper::physicalRectForScreen(*screen));
#endif
    area.setRecordingRegion(region);
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    toolbar.setTransientOwnerWindow(&area);
    toolbar.setAutoHideControlOwner(&area);
    toolbar.placeForRecordingRegion(region);
    auto* palette = toolbar.palette();
    int shapes = 0;
    int pauses = 0;
    int resumes = 0;
    int closes = 0;
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&] { ++shapes; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingPauseRequested, &area,
                     [&] { ++pauses; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingResumeRequested, &area,
                     [&] { ++resumes; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingCloseRequested, &area,
                     [&] { ++closes; });
    ScreenRecordingShortcutController shortcuts(area, toolbar);
    palette->setRecordingState(ScreenshotToolPalette::RecordingState::Recording);
    area.show();
    toolbar.showWithoutActivating();
    QCoreApplication::processEvents();

    const auto logDock = [&](const char* phase) {
        qInfo() << "Shortcut dock" << phase << "frame" << toolbar.geometry() << "row"
                << toolbar.paletteHost()->mainToolbarContentRect().translated(
                       toolbar.contentPosition())
                << "screen" << (toolbar.screen() ? toolbar.screen()->name() : QString()) << "DPR"
                << toolbar.devicePixelRatioF() << "host scale"
                << toolbar.paletteHost()->physicalScale() << "commits"
                << toolbar.dpiTransitionDiagnostics().committedGeneration;
    };
    const QRect relativeRow = toolbar.paletteHost()->mainToolbarContentRect();
    // Keep the fixed reserve frame on this display. Cross-display dragging has
    // separate native coverage; this fixture exercises shortcuts while collapsed.
    const QPoint dockedPosition(bounds.right() - relativeRow.width() + 1,
                                bounds.top() + bounds.height() / 3);
    toolbar.paletteHost()->dragStarted(toolbar.contentPosition() + relativeRow.center());
    toolbar.moveContentTo(dockedPosition - relativeRow.topLeft());
    toolbar.paletteHost()->dragFinished(dockedPosition);
    ScreenRecordingToolbarWindowTestAccess::cursor(toolbar,
                                                   bounds.bottomRight() + QPoint(100, 100));
    auto* retreat = toolbar.findChild<QTimer*>(QStringLiteral("recordingToolbarRetreatTimer"));
    require(retreat != nullptr, "the recording toolbar must own its retreat timer");
    const auto dockReady = [&] {
        const QRect row =
            toolbar.paletteHost()->mainToolbarContentRect().translated(toolbar.contentPosition());
        return toolbar.isVisible() && !toolbar.physicalDragActive() && toolbar.screen() == screen &&
               qFuzzyCompare(toolbar.devicePixelRatioF(), screen->devicePixelRatio()) &&
               row.right() == bounds.right() && row.top() == dockedPosition.y() &&
               retreat->isActive();
    };
    QElapsedTimer settlement;
    settlement.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (dockReady())
            break;
        QThread::msleep(1);
    } while (settlement.elapsed() < 2000);
    const bool settled = dockReady();
    if (!settled)
        logDock("failed native dock settlement");
    require(settled,
            "an unhovered settled recording toolbar must remain docked and schedule retreat");
    retreat->stop();
    require(QMetaObject::invokeMethod(retreat, "timeout", Qt::DirectConnection),
            "hidden-toolbar shortcut fixture can expire retreat deterministically");
    require(!toolbar.isVisible() && toolbar.autoHideControlWindow()->isVisible() &&
                toolbar.recordingUiPresented(),
            "the toolbar must be auto-hidden while its recording UI remains presented");

    for (QWidget* receiver : {static_cast<QWidget*>(&area), static_cast<QWidget*>(area.canvas())}) {
        focus(*receiver);
        palette->clearActiveTool();
        const int beforeShapes = shapes;
        press(*receiver, Qt::Key_F6);
        if (shapes != beforeShapes + 1 || toolbar.isVisible()) {
            logDock("after shortcut");
            auto* focused = QApplication::focusWidget();
            std::cerr << "auto-hidden shortcut receiver=" << receiver->objectName().toStdString()
                      << " shapes=" << beforeShapes << ',' << shapes
                      << " toolbar visible=" << toolbar.isVisible()
                      << " area active=" << area.isActiveWindow()
                      << " focus=" << (focused ? focused->objectName().toStdString() : "none")
                      << '\n';
        }
        require(shapes == beforeShapes + 1 && !toolbar.isVisible(),
                "drawing shortcuts must activate exactly once from the area while auto-hidden");
        palette->setRecordingState(ScreenshotToolPalette::RecordingState::Recording);
        const int beforePauses = pauses;
        press(*receiver, Qt::Key_F8);
        require(pauses == beforePauses + 1 && !toolbar.isVisible(),
                "recording pause must remain available from both area surfaces while auto-hidden");
        palette->setRecordingState(ScreenshotToolPalette::RecordingState::Paused);
        const int beforeResumes = resumes;
        press(*receiver, Qt::Key_F8);
        require(resumes == beforeResumes + 1 && !toolbar.isVisible(),
                "recording resume must remain available from both area surfaces while auto-hidden");
        // This fixture has no controller to publish the resumed state. Do so
        // before the next focus() drains the queued auto-hide reconciliation.
        palette->setRecordingState(ScreenshotToolPalette::RecordingState::Recording);
        const int beforeCloses = closes;
        press(*receiver, Qt::Key_F9);
        require(closes == beforeCloses + 1,
                "recording close must dispatch once on release while its toolbar is auto-hidden");
    }

    const auto totals = [&] { return std::array{shapes, pauses, resumes, closes}; };
    const auto before = totals();
    toolbar.hide();
    require(!toolbar.recordingUiPresented() && !toolbar.autoHideControlWindow()->isVisible(),
            "explicit dismissal must retire the auto-hidden toolbar and its control");
    for (const Qt::Key key : {Qt::Key_F6, Qt::Key_F8, Qt::Key_F9})
        press(area, key);
    require(totals() == before,
            "a dismissed recording UI must reject the same area-scoped shortcuts");
    toolbar.showWithoutActivating();
    toolbar.beginRegionInteraction();
    for (const Qt::Key key : {Qt::Key_F6, Qt::Key_F8, Qt::Key_F9})
        press(area, key);
    require(totals() == before && !toolbar.recordingUiPresented(),
            "region movement suppression must block recording shortcuts");
    toolbar.endRegionInteraction(region);
    focus(area);
    press(area, Qt::Key_F9);
    require(closes == before[3] + 1,
            "finishing region interaction must restore the recording shortcut scope");
}

void hiddenRecordingToolsRetainShortcuts() {
    namespace storage = snow_shot::storage;
    const storage::ScreenshotToolbarSettings settings;
    const auto kind = storage::ScreenshotToolbarLayoutKind::DrawingTools;
    require(
        settings.setLayout(kind, {{}, snow_shot::presentation::toolbar_layout::defaultOrder(kind)}),
        "hide recording annotations before creating the toolbar");
    const auto savedLayout = settings.layout(kind);
    const storage::DrawingShortcutSettings drawing;
    require(drawing.setShape({QStringLiteral("F6")}), "configure hidden recording shape shortcut");
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(20, 20, 400, 300));
    auto* palette = toolbar.palette();
    int shapes = 0;
    snow_shot::presentation::recording::connectScreenRecordingSelection(*palette, area, area);
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&] {
        ++shapes;
        static_cast<void>(area.canvas()->setCanvasTool(SnowCanvasTool::Shape));
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    });
    ScreenRecordingShortcutController shortcuts(area, toolbar);
    area.show();
    toolbar.show();
    focus(toolbar);
    for (auto* receiver : {static_cast<QWidget*>(&toolbar), static_cast<QWidget*>(&area),
                           static_cast<QWidget*>(area.canvas())}) {
        palette->clearActiveTool();
        const int before = shapes;
        press(*receiver, Qt::Key_F6);
        require(shapes == before + 1 && area.canvas()->canvasTool() == SnowCanvasTool::Shape &&
                    palette->activeTool() == ScreenshotToolPalette::Tool::Shape &&
                    palette->stylePanel()->isVisible(),
                "hidden recording tool hotkey activates once from each recording surface");
        press(*receiver, Qt::Key_F6);
        require(shapes == before + 1 && !palette->activeTool().has_value() &&
                    !area.canvas()->interactionEnabled() &&
                    area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing &&
                    palette->recordingExportSettingsVisible(),
                "hidden recording hotkeys restore Export settings without repeating the drawing "
                "command");
        require(settings.layout(kind) == savedLayout,
                "recording hotkeys do not alter the saved hidden layout");
        for (auto* button : palette->mainPanel()->findChildren<adqt::widgets::AdButton*>()) {
            if (savedLayout.hidden.contains(button->property("screenshotToolbarItemId").toString()))
                require(button->isHidden(), "recording hotkeys do not reveal hidden annotations");
        }
    }
    require(drawing.setShape({QStringLiteral("F7")}), "remap hidden recording tool shortcut");
    const int before = shapes;
    press(toolbar, Qt::Key_F6);
    require(shapes == before, "old hidden recording shortcut stops activating");
    press(toolbar, Qt::Key_F7);
    require(shapes == before + 1, "remapped hidden recording shortcut activates immediately");
    area.setDrawingBlocked(true);
    palette->clearActiveTool();
    press(toolbar, Qt::Key_F7);
    require(shapes == before + 1, "busy recording operations block hidden tools");
    area.setDrawingBlocked(false);
    {
        QLineEdit input(&toolbar);
        input.show();
        focus(input);
        require(input.hasFocus(), "hidden recording fixture focuses a text editor");
        press(input, Qt::Key_F7);
        require(shapes == before + 1, "text editing blocks hidden recording tools");
    }

    namespace layout = snow_shot::presentation::toolbar_layout;
    using Status = ScreenshotToolPalette::RecordingSessionStatus;
    const auto recordingKind = storage::ScreenshotToolbarLayoutKind::RecordingActionTools;
    const auto originalRecordingLayout = settings.layout(recordingKind);
    const storage::ScreenRecordingShortcutSettings recording;
    const auto originalRecordingShortcuts = recording.allShortcuts();
    require(
        recording.setShortcuts(QStringLiteral("toggle_recording"), {QStringLiteral("F8")}) &&
            recording.setShortcuts(QStringLiteral("export"), {QStringLiteral("F9")}) &&
            recording.setShortcuts(QStringLiteral("copy_to_clipboard"), {QStringLiteral("F10")}) &&
            recording.setShortcuts(QStringLiteral("end_recording"), {QStringLiteral("F11")}),
        "configure recording action keys independently of hidden drawing tools");
    std::array<int, 6> controls{};
    QObject::connect(palette, &ScreenshotToolPalette::recordingStartRequested, &area,
                     [&] { ++controls[0]; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingStopRequested, &area,
                     [&] { ++controls[1]; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingPauseRequested, &area,
                     [&] { ++controls[2]; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingResumeRequested, &area,
                     [&] { ++controls[3]; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingCopyRequested, &area,
                     [&] { ++controls[4]; });
    QObject::connect(palette, &ScreenshotToolPalette::recordingCloseRequested, &area,
                     [&] { ++controls[5]; });
    const auto pressControls = [](QWidget& receiver, bool repeat = false) {
        for (const auto key : {Qt::Key_F8, Qt::Key_F9, Qt::Key_F10, Qt::Key_F11})
            press(receiver, key, Qt::NoModifier, repeat);
    };
    const auto expectControls = [&](Status status, const std::array<int, 6>& expected) {
        palette->setRecordingSession(status);
        for (auto* receiver : {static_cast<QWidget*>(&toolbar), static_cast<QWidget*>(&area),
                               static_cast<QWidget*>(area.canvas())}) {
            const auto previous = controls;
            pressControls(*receiver);
            for (std::size_t index = 0; index < controls.size(); ++index)
                require(
                    controls[index] == previous[index] + expected[index],
                    "configured recording keys dispatch eligible hidden or stacked commands once");
        }
    };
    focus(toolbar);
    for (const QVector<QStringList>& positions :
         {QVector<QStringList>{},
          QVector<QStringList>{{QStringLiteral("close"), QStringLiteral("start-stop")},
                               {QStringLiteral("copy"), QStringLiteral("pause-resume")}}}) {
        auto hidden = layout::defaultOrder(recordingKind);
        for (const auto& position : positions)
            for (const auto& id : position)
                hidden.removeAll(id);
        const storage::ScreenshotToolbarLayout actionLayout{positions, hidden};
        require(settings.setLayout(recordingKind, actionLayout),
                "apply hidden or stacked recording actions to the existing toolbar");
        palette->prepareForDisplay();
        QCoreApplication::processEvents();
        for (const QString& name :
             {QStringLiteral("screenRecordingStart"), QStringLiteral("screenRecordingStop"),
              QStringLiteral("screenRecordingPause"), QStringLiteral("screenRecordingResume"),
              QStringLiteral("screenRecordingClose"), QStringLiteral("screenRecordingCopy")}) {
            auto* source = palette->findChild<adqt::widgets::AdButton*>(name);
            require(source != nullptr && source->isHidden(),
                    "recording shortcuts are exercised against hidden command sources");
        }
        expectControls(Status::idle(), {1, 0, 0, 0, 0, 1});
        expectControls(Status::recording(), {0, 1, 1, 0, 1, 1});
        expectControls(Status::paused(), {0, 1, 0, 1, 1, 1});
        area.setDrawingBlocked(true);
        for (const auto status :
             {Status::countingDown(), Status::starting(), Status::stopping(),
              Status::pausedStopping(), Status::copying(), Status::pausedCopying()})
            expectControls(status, {0, 0, 0, 0, 0, 1});
        area.setDrawingBlocked(false);
        palette->setRecordingSession(Status::paused());
        const auto previous = controls;
        pressControls(toolbar, true);
        require(controls == previous,
                "key repeat never activates hidden or stacked recording commands");
        {
            QLineEdit input(&toolbar);
            input.show();
            focus(input);
            pressControls(input);
            require(controls == previous,
                    "text editing retains configured hidden or stacked recording action keys");
        }
        focus(toolbar);
        require(settings.layout(recordingKind) == actionLayout,
                "recording key dispatch preserves the saved hidden or stacked action layout");
    }
    require(settings.setLayout(recordingKind, originalRecordingLayout) &&
                recording.setAllShortcutsAtomic(originalRecordingShortcuts),
            "restore recording action layout and configured keys");
    toolbar.hide();
    press(area, Qt::Key_F7);
    require(shapes == before + 1,
            "hiding the recording window preserves shortcut scope restrictions");
}

void recordingAnnotationShortcutFollowsBothWindows() {
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(
        ScreenshotGeometryMapper::physicalRectForScreen(*QGuiApplication::primaryScreen())
            .adjusted(20, 20, -20, -20));
    ScreenRecordingShortcutController controller(area, toolbar);
    auto* palette = toolbar.palette();
    auto* canvas = area.canvas();
    int shapes = 0;
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&] {
        ++shapes;
        static_cast<void>(canvas->setCanvasTool(SnowCanvasTool::Shape));
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    });
    area.show();
    toolbar.show();
    require(palette->activateToolShortcut(ScreenshotToolPalette::Tool::Shape) && shapes == 1,
            "activate Shape on the recording canvas");

    const snow_shot::storage::DrawingShortcutSettings drawing;
    const QString cycleId = QStringLiteral("cycle_annotation_tool_options");
    const auto savedCycle = drawing.shortcuts(cycleId);
    const auto shape = [&] { return palette->creationStyleDefaults().rectangle.shape; };
    const auto originalShape = shape();
    press(*canvas, Qt::Key_Tab);
    const auto cycledShape = shape();
    require(cycledShape != originalShape && shapes == 1,
            "Tab cycles recording Shape without reactivating the tool");
    require(drawing.setShortcuts(cycleId, {QStringLiteral("F12")}),
            "configure the annotation option shortcut");
    press(*canvas, Qt::Key_Tab);
    require(shape() == cycledShape, "remapping removes Tab immediately");
    press(toolbar, Qt::Key_F12);
    const auto remappedShape = shape();
    require(remappedShape != cycledShape && shapes == 1,
            "the new key cycles options from the recording toolbar");
    area.setDrawingBlocked(true);
    press(toolbar, Qt::Key_F12);
    require(shape() == remappedShape, "blocked recording input cannot cycle options");
    require(drawing.setShortcuts(cycleId, savedCycle), "restore the annotation option shortcut");
}

void recordingShortcutsFollowBothWindowsAndConfiguredKeys() {
    const snow_shot::storage::DrawingShortcutSettings drawing;
    const snow_shot::storage::ScreenshotShortcutSettings history;
    require(drawing.setShape({QStringLiteral("F6")}) && drawing.setArrow({QStringLiteral("F7")}) &&
                drawing.setShortcuts(QStringLiteral("highlight"), {QStringLiteral("F8")}) &&
                drawing.setShortcuts(QStringLiteral("filter"), {QStringLiteral("F9")}) &&
                history.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+Z")}) &&
                history.setShortcuts(QStringLiteral("redo"), {QStringLiteral("Ctrl+Y")}),
            "test shortcut settings should be accepted");

    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(
        ScreenshotGeometryMapper::physicalRectForScreen(*QGuiApplication::primaryScreen())
            .adjusted(20, 20, -20, -20));
    auto* palette = toolbar.palette();
    auto* canvas = area.canvas();
    int shapes = 0;
    int arrows = 0;
    int undos = 0;
    int redos = 0;
    snow_shot::presentation::recording::connectScreenRecordingSelection(*palette, area, area);
    QObject::connect(palette, &ScreenshotToolPalette::shapeRequested, &area, [&]() {
        ++shapes;
        static_cast<void>(canvas->setCanvasTool(SnowCanvasTool::Shape));
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    });
    QObject::connect(palette, &ScreenshotToolPalette::arrowRequested, &area, [&]() {
        ++arrows;
        static_cast<void>(canvas->setCanvasTool(SnowCanvasTool::Arrow));
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    });
    QObject::connect(palette, &ScreenshotToolPalette::undoRequested, &area, [&]() {
        ++undos;
        static_cast<void>(canvas->undo());
    });
    QObject::connect(palette, &ScreenshotToolPalette::redoRequested, &area, [&]() {
        ++redos;
        static_cast<void>(canvas->redo());
    });

    auto shortcuts = std::make_unique<ScreenRecordingShortcutController>(area, toolbar);
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::RegionEditing);
    area.show();
    toolbar.show();
    focus(toolbar);
    require(!toolbar.windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus) &&
                !toolbar.testAttribute(Qt::WA_ShowWithoutActivating) &&
                toolbar.focusPolicy() == Qt::StrongFocus && toolbar.hasFocus(),
            "recording toolbar must accept focus before selecting any drawing tool");
    require(area.focusPolicy() == Qt::StrongFocus &&
                !area.testAttribute(Qt::WA_ShowWithoutActivating),
            "idle recording area must accept keyboard input for region editing");
    auto* moveButton = area.findChild<QWidget*>(QStringLiteral("screenRecordingRegionDragHandle"));
    require(moveButton && moveButton->isVisible() && !moveButton->isWindow() &&
                moveButton->parentWidget() == &area,
            "region editing must expose its child move button");
    focus(area);
    const int beforeRegionShortcut = shapes;
    press(*moveButton, Qt::Key_F6);
    require(shapes == beforeRegionShortcut + 1 &&
                area.inputMode() == ScreenRecordingAreaWindow::InputMode::Drawing &&
                !moveButton->isVisible(),
            "drawing shortcuts from region controls must focus the canvas and hide the controls");

    for (QWidget* receiver : {static_cast<QWidget*>(&toolbar), static_cast<QWidget*>(&area),
                              static_cast<QWidget*>(canvas), palette->mainPanel()}) {
        for (const auto mode : {ScreenRecordingAreaWindow::InputMode::PassThrough,
                                ScreenRecordingAreaWindow::InputMode::RegionEditing,
                                ScreenRecordingAreaWindow::InputMode::Drawing}) {
            palette->clearActiveTool();
            area.setInputMode(mode);
            palette->clearActiveTool();
            focus(toolbar);
            const int before = shapes;
            press(*receiver, Qt::Key_F6);
            require(shapes == before + 1 &&
                        area.inputMode() == ScreenRecordingAreaWindow::InputMode::Drawing,
                    "each recording scope must activate the first drawing tool exactly once");
        }
    }
    for (const auto state : {ScreenshotToolPalette::RecordingState::Recording,
                             ScreenshotToolPalette::RecordingState::Paused}) {
        palette->clearActiveTool();
        area.setRecordingState(state);
        area.setInputMode(ScreenRecordingAreaWindow::InputMode::PassThrough);
        palette->clearActiveTool();
        require(area.focusPolicy() == Qt::NoFocus &&
                    area.testAttribute(Qt::WA_TransparentForMouseEvents),
                "recording pass-through must retain mouse and keyboard pass-through");
        focus(toolbar);
        const int before = arrows;
        press(toolbar, Qt::Key_F7);
        require(arrows == before + 1, "toolbar shortcuts should enter drawing while recording");
    }
    area.setRecordingState(ScreenshotToolPalette::RecordingState::Idle);

    const auto previousTool = canvas->canvasTool();
    press(toolbar, Qt::Key_F8);
    press(area, Qt::Key_F9);
    require(canvas->canvasTool() == previousTool,
            "recording shortcuts must not activate unavailable highlight or filter tools");

    drawRectangle(*canvas);
    focus(toolbar);
    press(toolbar, Qt::Key_Z, Qt::ControlModifier);
    require(undos == 1 && canvas->canvasHistoryState().canRedo,
            "toolbar undo should operate on recording canvas history");
    press(area, Qt::Key_Y, Qt::ControlModifier);
    require(redos == 1 && canvas->canvasHistoryState().canUndo,
            "area redo should operate on the same recording canvas history");
    press(*canvas, Qt::Key_Z, Qt::ControlModifier);
    press(toolbar, Qt::Key_Z, Qt::ControlModifier);
    require(undos == 2, "unavailable history actions must not emit toolbar commands");
    require(history.setShortcuts(QStringLiteral("redo"), {QStringLiteral("Ctrl+F10")}),
            "redo shortcut should be reconfigurable while recording UI is open");
    press(toolbar, Qt::Key_Y, Qt::ControlModifier);
    require(redos == 1, "old history binding must be removed immediately");
    press(toolbar, Qt::Key_F10, Qt::ControlModifier);
    require(redos == 2, "updated history shortcut should work immediately");

    require(history.setShortcuts(QStringLiteral("undo"), {QStringLiteral("F11")}) &&
                !drawing.setArrow({QStringLiteral("F11")}),
            "Undo always owns its binding, so assigning it to Arrow must be rejected");
    palette->clearActiveTool();
    const int arrowsBeforeUndo = arrows;
    press(toolbar, Qt::Key_F11);
    require(undos == 3 && arrows == arrowsBeforeUndo,
            "available history action must take priority over drawing tools");
    palette->clearActiveTool();
    press(toolbar, Qt::Key_F11);
    require(undos == 3 && arrows == arrowsBeforeUndo,
            "unavailable history actions must not switch tools");
    require(history.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+Z")}),
            "undo shortcut should restore after testing priority");

    require(drawing.setShape({QStringLiteral("F10")}), "drawing shortcut should be configurable");
    int before = shapes;
    press(toolbar, Qt::Key_F6);
    require(shapes == before, "old drawing binding must be removed immediately");
    press(toolbar, Qt::Key_F10);
    require(shapes == ++before, "updated drawing shortcut should work immediately");
    press(toolbar, Qt::Key_F10, Qt::NoModifier, true);
    require(shapes == before, "held drawing keys must not repeatedly activate tools");
    press(toolbar, Qt::Key_F10);
    require(shapes == before && !palette->activeTool().has_value() &&
                palette->recordingExportSettingsVisible() &&
                area.inputMode() == ScreenRecordingAreaWindow::InputMode::RegionEditing,
            "repeating a recording tool shortcut must restore Export settings like a button click");

    area.setDrawingBlocked(true);
    press(toolbar, Qt::Key_F10);
    press(area, Qt::Key_Z, Qt::ControlModifier);
    require(shapes == before && undos == 3, "busy recording operations must block shortcuts");
    area.setDrawingBlocked(false);

    // Let queued region-mode focus changes finish before starting the editor interaction.
    focus(toolbar);
    QLineEdit editor(&toolbar);
    editor.show();
    ScreenshotFloatingToolPaletteWindowTestAccess::beginInputFocus(toolbar, editor);
    focus(editor);
    require(QTest::qWaitFor(
                [&] { return editor.hasFocus() && QApplication::focusWidget() == &editor; }, 2000),
            "editable toolbar control should own keyboard focus");
    press(editor, Qt::Key_F10);
    press(editor, Qt::Key_Z, Qt::ControlModifier);
    require(shapes == before && undos == 3, "text editors must retain shortcut input");
    editor.setReadOnly(true);
    press(editor, Qt::Key_F10);
    require(shapes == ++before && palette->activeTool() == ScreenshotToolPalette::Tool::Shape,
            "read-only text controls must allow drawing tool activation");
    press(editor, Qt::Key_F10);
    require(
        shapes == before && palette->recordingExportSettingsVisible() &&
            !palette->activeTool().has_value(),
        "read-only text controls must allow the active-tool shortcut to restore Export settings");
    editor.hide();
    focus(toolbar);

    require(canvas->setCanvasTool(SnowCanvasTool::Text), "text tool should activate");
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    const QPointF textPosition(160, 100);
    QMouseEvent textPress(QEvent::MouseButtonPress, textPosition, textPosition, textPosition,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent textRelease(QEvent::MouseButtonRelease, textPosition, textPosition, textPosition,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(canvas, &textPress);
    QCoreApplication::sendEvent(canvas, &textRelease);
    require(canvas->hasActiveTextEditing(), "canvas should begin text editing");
    press(*canvas, Qt::Key_F10);
    require(shapes == before, "active canvas text editing must retain drawing shortcut input");
    static_cast<void>(canvas->cancelActiveTextEditing());
    focus(toolbar);

    QWidget unrelated;
    unrelated.show();
    press(unrelated, Qt::Key_F10);
    require(shapes == before, "unrelated windows must not dispatch recording shortcuts");
    palette->clearActiveTool();
    QWidget popup(&toolbar, Qt::Tool);
    emit palette->materializedScope(&popup);
    popup.show();
    palette->clearActiveTool();
    press(popup, Qt::Key_F10);
    require(shapes == ++before, "materialized toolbar scopes should share recording shortcuts");
    popup.hide();
    press(popup, Qt::Key_F10);
    require(shapes == before, "hidden popups must not dispatch recording shortcuts");
    toolbar.hide();
    press(area, Qt::Key_F10);
    require(shapes == before, "hidden recording UI must not dispatch shortcuts");
    toolbar.show();
    focus(toolbar);
    shortcuts.reset();
    press(toolbar, Qt::Key_F10);
    require(shapes == before, "destroyed shortcut controller must release all bindings");
    palette->clearActiveTool();
    shortcuts = std::make_unique<ScreenRecordingShortcutController>(area, toolbar);
    palette->clearActiveTool();
    press(toolbar, Qt::Key_F10);
    require(shapes == ++before, "recreated shortcut controller must dispatch exactly once");
}
void recordingAreaHistoryShortcuts() {
    using Status = ScreenshotToolPalette::RecordingSessionStatus;
    namespace storage = snow_shot::storage;
    ScreenRecordingAreaWindow area;
    ScreenRecordingToolbarWindow toolbar;
    area.setRecordingRegion(QRect(30, 30, 320, 240));
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    area.show();
    toolbar.show();
    focus(area);
    drawRectangle(*area.canvas());
    const auto document = ScreenRecordingAreaWindowTestAccess::history(area);
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::RegionEditing);
    int previous = 0;
    int next = 0;
    int screens = 0;
    bool eligible = true;
    ScreenRecordingShortcutController shortcuts(area, toolbar);
    shortcuts.setAreaActions([&] { return eligible; },
                             [&](bool backwards) {
                                 if (backwards)
                                     ++previous;
                                 else
                                     ++next;
                             },
                             [&] {
                                 ++screens;
                                 return true;
                             });
    auto* palette = toolbar.palette();
    auto* settings = palette->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenRecordingExportSettings"));
    require(settings && palette->recordingExportSettingsVisible(),
            "Export Settings starts selected");
    require(storage::DrawingShortcutSettings().setShortcuts(QStringLiteral("shape"),
                                                            {QStringLiteral("R")}),
            "drawing shortcut overlaps the area-history key");
    for (QWidget* receiver : {static_cast<QWidget*>(&area), static_cast<QWidget*>(&toolbar),
                              static_cast<QWidget*>(area.canvas()), palette->mainPanel()}) {
        focus(*receiver);
        press(*receiver, Qt::Key_R);
    }
    require(previous == 4 && palette->recordingExportSettingsVisible(),
            "history keys work in both windows and consume commands without drawing fallback");
    focus(area);
    auto rDown = keyEvent(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier);
    auto rRepeat = keyEvent(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, true);
    auto rUp = keyEvent(QEvent::KeyRelease, Qt::Key_R, Qt::NoModifier);
    QCoreApplication::sendEvent(&area, &rDown);
    QCoreApplication::sendEvent(&area, &rRepeat);
    QCoreApplication::sendEvent(&area, &rUp);
    require(previous == 5, "holding an ordinary history key does not repeat navigation");
    auto down = keyEvent(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    auto up = keyEvent(QEvent::KeyRelease, Qt::Key_Shift, Qt::NoModifier);
    auto nextDown = keyEvent(QEvent::KeyPress, Qt::Key_R, Qt::ShiftModifier);
    auto nextRepeat = keyEvent(QEvent::KeyPress, Qt::Key_R, Qt::ShiftModifier, true);
    auto nextUp = keyEvent(QEvent::KeyRelease, Qt::Key_R, Qt::ShiftModifier);
    QCoreApplication::sendEvent(&area, &down);
    require(next == 0, "Shift alone does not activate the default next-area shortcut");
    QCoreApplication::sendEvent(&area, &nextDown);
    require(next == 1 && previous == 5 && palette->recordingExportSettingsVisible(),
            "Shift+R navigates forward on press without previous-area or drawing fallback");
    QCoreApplication::sendEvent(&area, &nextRepeat);
    QCoreApplication::sendEvent(&area, &nextUp);
    QCoreApplication::sendEvent(&area, &up);
    QCoreApplication::sendEvent(&area, &down);
    QCoreApplication::sendEvent(&area, &up);
    require(next == 1, "holding Shift+R or tapping bare Shift does not repeat default navigation");
    require(storage::ScreenRecordingShortcutSettings().setShortcuts(
                QStringLiteral("next_recording_area"), {QStringLiteral("Shift")}),
            "next-area navigation can be rebound to standalone Shift");
    next = 0;
    QCoreApplication::sendEvent(&area, &down);
    require(next == 0, "Shift does not navigate on press");
    QCoreApplication::sendEvent(&area, &up);
    require(next == 1, "standalone Shift navigates once on release");
    QCoreApplication::sendEvent(&area, &down);
    press(area, Qt::Key_F24, Qt::ShiftModifier);
    QCoreApplication::sendEvent(&area, &up);
    require(next == 1, "a Shift chord cancels standalone navigation");
    QCoreApplication::sendEvent(&area, &down);
    QMouseEvent mouse(QEvent::MouseButtonPress, QPointF(5, 5), QPointF(5, 5), QPointF(5, 5),
                      Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
    QCoreApplication::sendEvent(palette->mainPanel(), &mouse);
    QCoreApplication::sendEvent(&area, &up);
    require(next == 1, "a Shift mouse gesture cancels standalone navigation");
    auto repeat = keyEvent(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier, true);
    QCoreApplication::sendEvent(&area, &down);
    QCoreApplication::sendEvent(&area, &repeat);
    QCoreApplication::sendEvent(&area, &up);
    require(next == 2, "holding Shift produces only one navigation");
    const auto restored = QRect(50, 60, 360, 260);
    int regionChanges = 0;
    QObject::connect(&area, &ScreenRecordingAreaWindow::recordingRegionChanged,
                     [&] { ++regionChanges; });
    require(area.restoreRecordingRegion(restored) && area.recordingRegion() == restored &&
                regionChanges == 1 &&
                ScreenRecordingAreaWindowTestAccess::history(area) == document,
            "restoring an area emits a geometry change and preserves annotation history");
    require(area.restoreRecordingRegion(restored) && regionChanges == 1,
            "a duplicate history stop succeeds without a redundant geometry signal");
    for (const auto status : {Status::countingDown(), Status::starting(), Status::recording(),
                              Status::paused(), Status::stopping()}) {
        palette->setRecordingSession(status);
        area.setRecordingState(status.state());
        area.setDrawingBlocked(status.busy());
        press(area, Qt::Key_Shift, Qt::ShiftModifier);
        require(next == 2 && !area.restoreRecordingRegion(QRect(10, 10, 200, 200)),
                "recording and busy states block area restoration and shortcuts");
    }
    palette->setRecordingSession(Status::idle());
    area.setRecordingState(ScreenshotToolPalette::RecordingState::Idle);
    area.setDrawingBlocked(false);
    eligible = false;
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2, "controller eligibility blocks scheduled startup and trimming");
    eligible = true;
    ScreenRecordingAreaWindowTestAccess::beginRegionDrag(area);
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2 && !area.canRestoreRecordingRegion(), "active region drags block history");
    ScreenRecordingAreaWindowTestAccess::cancelRegionDrag(area);
    require(palette->activateDrawingShortcut(QStringLiteral("arrow")), "start annotating");
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    const auto visible = storage::visibleLocalShortcuts(palette->recordingShortcutContext());
    press(area, Qt::Key_R);
    require(previous == 5 && palette->activeTool() == ScreenshotToolPalette::Tool::Shape &&
                visible.value(QStringLiteral("previous_recording_area")).isEmpty() &&
                !visible.value(QStringLiteral("shape")).isEmpty(),
            "idle drawing tools take over area history keys in hints and dispatch");
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2 && !palette->recordingExportSettingsVisible(),
            "history shortcuts require the Export Settings tool");
    settings->click();
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2, "color sampling and drawing input modes block history");
    area.setInputMode(ScreenRecordingAreaWindow::InputMode::RegionEditing);
    press(area, Qt::Key_R);
    require(previous == 6, "returning to area editing restores history ownership");
    require(!storage::ScreenRecordingShortcutSettings().setShortcuts(
                QStringLiteral("previous_recording_area"), {QStringLiteral("Ctrl+A")}),
            "Select current screen always preempts history while editing the recording area");
    press(area, Qt::Key_A, Qt::ControlModifier);
    require(screens == 1 && previous == 6, "Select current screen retains its fixed command");
    QLineEdit editor(&area);
    editor.show();
    focus(editor);
    press(editor, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2, "text entry does not navigate history");
    editor.hide();
    focus(area);
    QDialog modal(&area);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.show();
    QCoreApplication::processEvents();
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 2, "modal interactions block history navigation");
    modal.hide();
    focus(area);
    require(
        storage::ScreenRecordingShortcutSettings().setShortcuts(
            QStringLiteral("next_recording_area"), {QStringLiteral("F8"), QStringLiteral("Shift")}),
        "live history shortcut reconfiguration succeeds");
    press(area, Qt::Key_F8);
    require(next == 3, "ordinary configured bindings activate on press");
    require(storage::ScreenRecordingShortcutSettings().setShortcuts(
                QStringLiteral("next_recording_area"), {}),
            "disable next area");
    press(area, Qt::Key_F8);
    press(area, Qt::Key_Shift, Qt::ShiftModifier);
    require(next == 3, "disabled bindings stop dispatching immediately");
#ifdef Q_OS_MACOS
    int areaCloses = 0;
    int toolbarCloses = 0;
    QObject::connect(&area, &ScreenRecordingAreaWindow::closeRequested, [&] { ++areaCloses; });
    QObject::connect(&toolbar, &ScreenRecordingToolbarWindow::closeRequested,
                     [&] { ++toolbarCloses; });
    require(storage::ScreenRecordingShortcutSettings().setShortcuts(
                QStringLiteral("next_recording_area"), {QStringLiteral("Ctrl+F4")}),
            "bind Command+F4 to recording area navigation");
    press(toolbar, Qt::Key_F4, Qt::ControlModifier);
    eligible = false;
    press(area, Qt::Key_F4, Qt::ControlModifier);
    require(next == 4 && areaCloses == 0 && toolbarCloses == 0,
            "unavailable area navigation must not fall through to Close");
    press(area, Qt::Key_W, Qt::ControlModifier);
    press(toolbar, Qt::Key_W, Qt::ControlModifier);
    require(areaCloses == 1 && toolbarCloses == 1,
            "Command+W must still close only the targeted recording window");
#endif
}
} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (close_release_native_test::receiverRequested()) {
        return close_release_native_test::runReceiver();
    }
#endif

    QTemporaryDir temporary;
    require(temporary.isValid(), "isolated test storage must be available");
    const QString executableDirectory = QDir(temporary.path()).filePath(QStringLiteral("bin"));
    require(QDir().mkpath(executableDirectory), "test executable directory must exist");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.initialize({executableDirectory, temporary.path(), 60000}).success,
            "isolated recording shortcut settings must initialize");
    if (app.arguments().contains(QStringLiteral("--shortcut-priority-only"))) {
        recordingShortcutPriorityFollowsSession();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--modal-shortcuts-only"))) {
        recordingModalsBlockSessionShortcuts();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--selection-tools-only"))) {
        recordingSelectionEditsAnnotationsAndPreservesPassThrough();
        recordingAnnotationShortcutFollowsBothWindows();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--keyboard-options-only"))) {
        recordingOptionPopoversOwnKeyboardInput();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--area-history-only"))) {
        recordingAreaHistoryShortcuts();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--auto-hide-shortcuts-only"))) {
        autoHiddenRecordingToolbarRetainsAreaShortcuts();
        storage.shutdown();
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("--hidden-tools-only"))) {
        hiddenRecordingToolsRetainShortcuts();
        storage.shutdown();
        return 0;
    }
#ifdef Q_OS_WIN
    if (app.arguments().contains(QStringLiteral("--close-release-native"))) {
        const int result = close_release_native_test::run([&] {
            close_release_native_test::Receiver receiver;
            ScreenRecordingAreaWindow area;
            ScreenRecordingToolbarWindow toolbar;
            area.setRecordingRegion(QRect(150, 150, 500, 350));
            auto controller = std::make_unique<ScreenRecordingShortcutController>(area, toolbar);
            QObject::connect(toolbar.palette(), &ScreenshotToolPalette::recordingCloseRequested,
                             &area, [&] {
                                 controller.reset();
                                 toolbar.hide();
                                 area.hide();
                             });
            area.show();
            toolbar.showAndActivate();
            receiver.verify(toolbar);
            require(!controller && !area.isVisible(), "recording teardown must follow release");
        });
        storage.shutdown();
        return result;
    }
#endif
#ifdef Q_OS_MACOS
    nativeRecordingWindowPoliciesSurviveInputAndVisibilityChanges();
#endif
    if (app.arguments().contains(QStringLiteral("--history-shortcuts-only"))) {
        recordingShortcutsFollowBothWindowsAndConfiguredKeys();
        storage.shutdown();
        return 0;
    }
    recordingToolbarTakesFocusWhenOpenedOrStarted();
    recordingToolbarKeepsFocusAfterEditingAndSurfaceRestoration();
    recordingSelectionEditsAnnotationsAndPreservesPassThrough();
    recordingAnnotationShortcutFollowsBothWindows();
    recordingControlShortcutsFollowButtonsAndSettings();
    recordingShortcutPriorityFollowsSession();
    recordingModalsBlockSessionShortcuts();
    recordingOptionPopoversOwnKeyboardInput();
    recordingShortcutsFollowBothWindowsAndConfiguredKeys();
    autoHiddenRecordingToolbarRetainsAreaShortcuts();
    storage.shutdown();
    return 0;
}
