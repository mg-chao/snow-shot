#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/platform/physicalcursor.h"
#include "snow_shot/presentation/screenrecordingcontroller.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/directcapturecontroller.h"
#include "snow_shot/app/applicationcontroller.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"
#include "snow_shot/presentation/languagemanager.h"
#include "../src/presentation/capture/screenshotscrollingpipeline.h"
#include "physical_key_test_support.h"
#include "screenshot_controller_test_access.h"
#include "snow_shot/presentation/screenshotselectionparams.h"

#include "widgets/platform_compatibility.h"
#include "widgets/checkbox.h"
#include "widgets/modal.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QEvent>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <functional>
#include <mutex>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

snow_shot::storage::StorageInitializationOptions isolatedStorageOptions(const QString& root) {
    snow_shot::storage::StorageInitializationOptions options{root, root, 60000};
    options.isolateAuxiliaryStorage = true;
    return options;
}

using Access = ScreenshotControllerTestAccess;
using ScrollingMode = ScreenshotScrollingRecognitionMode;
enum class SecondDisplayCanvas { None, Pixels, Points };

struct ScrollingSources {
    void add(QRect rect) {
        const std::lock_guard lock(mutex);
        requests.append(rect);
    }

    QList<QRect> selectionHistory() const {
        const std::lock_guard lock(mutex);
        return requests;
    }

  private:
    mutable std::mutex mutex;
    QList<QRect> requests;
};

class FixtureScrollingSource final : public snow_shot::capture_detail::ScrollingFrameSource {
  public:
    explicit FixtureScrollingSource(QSize size) : frame(size, QImage::Format_RGBA8888) {
        frame.fill(Qt::blue);
    }
    explicit FixtureScrollingSource(snow_shot::CaptureFailure error) : failure(std::move(error)) {}

    snow_shot::capture_detail::ScrollingSourceEvent receive(int) override {
        using Event = snow_shot::capture_detail::ScrollingSourceEvent;
        if (failure.failed())
            return {Event::Kind::Error, {}, failure};
        if (!frame.isNull()) {
            Event event;
            event.kind = Event::Kind::Frame;
            event.frame.image = std::exchange(frame, {});
            return event;
        }
        QThread::msleep(2);
        return {};
    }

    void setTargetFps(int) override {}
    snow_shot::capture_detail::ScrollingSourceStats stats() const override {
        return {};
    }
    void stop() override {}

  private:
    QImage frame;
    snow_shot::CaptureFailure failure;
};

ScreenshotOverlayWindow*
prepareScrollingSelection(ScreenshotController& controller, QRect selection,
                          const std::shared_ptr<ScrollingSources>& sources,
                          SecondDisplayCanvas second = SecondDisplayCanvas::None,
                          int displayWidth = 800) {
    QImage image(displayWidth, 600, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    ScreenshotSelectionParams params;
    params.selection = selection;
    Access::prepareSelection(controller, std::move(image), params, true);
    if (second != SecondDisplayCanvas::None) {
        CapturedDisplayModel display;
        display.stableId = QStringLiteral("scrolling-fixture-second-display");
        display.logicalRect = QRect(displayWidth, 0, displayWidth, 600);
        display.physicalRect = QRect(displayWidth, 0, displayWidth * 2, 1200);
        display.image = QImage(display.physicalRect.size(), QImage::Format_RGBA8888);
        display.image.fill(Qt::white);
        display.logicalToPhysicalScale = 2.0;
        display.canvasUsesPoints = second == SecondDisplayCanvas::Points;
        display.backingScale = 2.0;
        display.geometryResolved = true;
        display.active = true;
        Access::addDisplay(controller, std::move(display));
    }
    Access::setScrollingSource(controller, [sources](QRect rect) {
        sources->add(rect);
        return std::make_unique<FixtureScrollingSource>(rect.size());
    });
    return Access::presentSelection(controller);
}

QJsonObject scrollingState(const ScreenshotController& controller) {
    return controller.mcpState().value(QStringLiteral("scrolling")).toObject();
}

void waitForScrollingFrame(const ScreenshotController& controller) {
    QElapsedTimer deadline;
    deadline.start();
    const auto ready = [&] {
        return scrollingState(controller).value(QStringLiteral("ready")).toBool();
    };
    while (!ready() && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(ready(), "the fixture must stitch the first frame");
}

adqt::widgets::AdModal* scrollingPrompt(ScreenshotController& controller) {
    return controller.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotScrollingInterfacePrompt"));
}

void scrollingInterfacePromptChoices(const QString& devicePath) {
    using namespace snow_shot::storage;
    auto& storage = ApplicationStorage::instance();
    const ScreenshotSettings settings;
    const QRect overlapping(20, 10, 760, 580);
    require(settings.captureUiInScrollingScreenshot() &&
                !settings.scrollingInterfacePromptAcknowledged(),
            "a new device enables interface capture and has no acknowledgment");

    for (const bool captureInterface : {false, true}) {
        {
            require(settings.setCaptureUiInScrollingScreenshot(captureInterface),
                    "set capture policy");
            ScreenshotController controller;
            const auto sources = std::make_shared<ScrollingSources>();
            const QRect selection = captureInterface ? QRect(180, 90, 160, 140) : overlapping;
            prepareScrollingSelection(controller, selection, sources);
            Access::commands(controller).startScrollingScreenshot();
            require(!scrollingPrompt(controller) &&
                        !settings.scrollingInterfacePromptAcknowledged(),
                    "a start with exclusion or a clear selection must bypass the prompt without "
                    "acknowledging it");
            waitForScrollingFrame(controller);
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    {
        ScreenshotController controller;
        const auto sources = std::make_shared<ScrollingSources>();
        prepareScrollingSelection(controller, overlapping, sources);
        Access::commands(controller).startScrollingScreenshot();
        const QPointer<adqt::widgets::AdModal> dialog(scrollingPrompt(controller));
        require(dialog && dialog->isOpen() && dialog->windowModality() == Qt::ApplicationModal &&
                    !dialog->closeOnEscape() && !dialog->closeButtonVisible() &&
                    sources->selectionHistory().isEmpty(),
                "an overlapping entry must require a choice before requesting a frame");
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(dialog->acceptButton(), &escape);
        require(dialog && dialog->isOpen(), "Escape must leave the choice open");
        controller.mcpCancelCapture();
        require((!dialog || !dialog->isOpen()) &&
                    !settings.scrollingInterfacePromptAcknowledged() &&
                    sources->selectionHistory().isEmpty(),
                "session teardown must cancel the pending start without acknowledging it");
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    {
        ScreenshotController controller;
        const auto sources = std::make_shared<ScrollingSources>();
        auto* overlay = prepareScrollingSelection(controller, overlapping, sources);
        Access::commands(controller).startScrollingScreenshot();
        auto* dialog = scrollingPrompt(controller);
        require(dialog && dialog->acceptButton()->text() == QStringLiteral("Hide interface") &&
                    dialog->rejectButton()->text() == QStringLiteral("I’m using Remote Desktop") &&
                    dialog->acceptButtonStyle() == adqt::widgets::AdButton::ButtonStyle::Solid &&
                    !scrollingState(controller).value(QStringLiteral("active")).toBool(),
                "Hide interface must be the primary choice before capture starts");
        const QString snapshotDirectory =
            qEnvironmentVariable("SNOW_SHOT_SCROLLING_SETTINGS_SNAPSHOT_DIR");
        auto& language = snow_shot::presentation::LanguageManager::instance();
        for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                                   QStringLiteral("ru"), QStringLiteral("en_US")}) {
            require(language.setLanguage(locale), "load the confirmation language");
            QCoreApplication::processEvents();
            require(dialog->windowTitle() == QCoreApplication::translate(
                                                 "ScreenshotController",
                                                 "Capture UI during scrolling screenshots") &&
                        dialog->rejectButton()->text() ==
                            QCoreApplication::translate("ScreenshotController",
                                                        "I’m using Remote Desktop"),
                    "the open prompt must update its title and choices together");
            if (!snapshotDirectory.isEmpty()) {
                const auto file =
                    QDir(snapshotDirectory).filePath(QStringLiteral("prompt-%1.png").arg(locale));
                require(QDir().mkpath(snapshotDirectory) &&
                            dialog->acceptButton()->window()->grab().save(file),
                        "save the scrolling prompt visual fixture");
            }
        }
        dialog->acceptButton()->click();
        waitForScrollingFrame(controller);
        auto* toolbar = overlay->findChild<ScreenshotToolbarWindow*>();
        auto* checkbox = toolbar ? toolbar->findChild<adqt::widgets::AdCheckbox*>(
                                       QStringLiteral("screenshotScrollingCaptureInterface"))
                                 : nullptr;
        require(checkbox && !checkbox->isChecked() && !settings.captureUiInScrollingScreenshot() &&
                    settings.scrollingInterfacePromptAcknowledged() &&
                    sources->selectionHistory() == QList<QRect>{overlapping},
                "Hide interface must save, acknowledge, and start the current capture once");
        require(storage.configuration().setValue(
                    QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot"), true,
                    ConfigurationWriteOrigin::Remote) &&
                    checkbox->isChecked() &&
                    !scrollingState(controller).value(QStringLiteral("ready")).toBool(),
                "a synced change must update the checkbox and reset the live result");
        waitForScrollingFrame(controller);
        require(sources->selectionHistory().size() == 2,
                "the synced change must reopen the same capture once");
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    storage.shutdown();
    require(storage.initialize(isolatedStorageOptions(devicePath)).success &&
                settings.scrollingInterfacePromptAcknowledged() &&
                settings.captureUiInScrollingScreenshot(),
            "reloading local settings must retain the acknowledgment and the shared setting");
    {
        ScreenshotController controller;
        const auto sources = std::make_shared<ScrollingSources>();
        prepareScrollingSelection(controller, overlapping, sources);
        Access::commands(controller).startScrollingScreenshot();
        require(!scrollingPrompt(controller),
                "an acknowledged device must skip the overlap dialog");
        waitForScrollingFrame(controller);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QTemporaryDir otherDevice;
    require(otherDevice.isValid(), "create an independent local state directory");
    storage.shutdown();
    // The second device can read the same ordinary configuration while keeping its own
    // acknowledgment.
    auto options = isolatedStorageOptions(otherDevice.path());
    auto selectedStorage = ApplicationStorage::resolveDirectory(options);
    selectedStorage.effectiveDirectory = devicePath;
    options.resolvedDirectory = std::make_shared<StorageDirectorySelection>(selectedStorage);
    require(storage.initialize(options).success &&
                !settings.scrollingInterfacePromptAcknowledged() &&
                settings.captureUiInScrollingScreenshot(),
            "a shared configuration must not carry the original device's acknowledgment");
    {
        ScreenshotController controller;
        const auto sources = std::make_shared<ScrollingSources>();
        prepareScrollingSelection(controller, overlapping, sources);
        bool completed = false;
        controller.mcpCommand(
            QStringLiteral("snow_shot_screenshot_scrolling"),
            {{QStringLiteral("action"), QStringLiteral("start")},
             {QStringLiteral("axis"), QStringLiteral("horizontal")}},
            [&](const QJsonObject&, const QString& error) {
                require(error.isEmpty(),
                        "the visible programmatic start must finish after the choice");
                completed = true;
            });
        auto* dialog = scrollingPrompt(controller);
        require(dialog && dialog->isOpen() && !completed && sources->selectionHistory().isEmpty(),
                "a visible programmatic start must wait for the overlap decision");
        dialog->rejectButton()->click();
        waitForScrollingFrame(controller);
        QCoreApplication::processEvents();
        require(completed && settings.scrollingInterfacePromptAcknowledged() &&
                    settings.captureUiInScrollingScreenshot() &&
                    scrollingState(controller).value(QStringLiteral("axis")).toString() ==
                        QStringLiteral("horizontal") &&
                    sources->selectionHistory().size() == 1,
                "Remote Desktop must acknowledge and start once with interface capture and the "
                "requested axis");
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    storage.shutdown();
    require(storage.initialize(isolatedStorageOptions(devicePath)).success,
            "restore the isolated test device");
}

void scrollingTemporarilyUsesSelectionBounds() {
    ScreenshotController controller;
    const auto sources = std::make_shared<ScrollingSources>();
    const QRect first(80, 100, 120, 100);
    const QRect second(300, 200, 100, 90);
    auto* overlay = prepareScrollingSelection(controller, first, sources);
    const auto& viewport = Access::interaction(controller).scrollingViewport;
    auto& selection = Access::selection(controller);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    selection.setSelectionRect(second);
    selection.commitRegionOperation();
    const auto original = selection.selectionRegion();
    const auto firstId = selection.regionAt(first.center());
    const auto secondId = selection.regionAt(second.center());
    const auto revision = selection.changeRevision();
    const auto checkOriginal = [&] {
        require(selection.changeRevision() == revision && selection.multiRegionEditing() &&
                    selection.createdRegionCount() == 2 &&
                    selection.selectionRegion() == original &&
                    selection.regionAt(first.center()) == firstId &&
                    selection.regionAt(second.center()) == secondId,
                "scrolling must preserve both independently editable regions");
    };

    auto& commands = Access::commands(controller);
    commands.startScrollingScreenshot();
    waitForScrollingFrame(controller);
    checkOriginal();
    require(viewport.bounds() == first.united(second) &&
                overlay->screenshotSelection() == QRectF(viewport.bounds()) &&
                sources->selectionHistory().back() == viewport.bounds(),
            "scrolling must capture one resizable rectangle spanning the regions");
    auto& input = Access::overlayInput(controller);
    const QPointF edge(400, 180);
    require(input.beginSelectionResizeAtCanvasPosition(edge),
            "the temporary rectangle must allow border resize");
    input.updateSelectionResizeAtCanvasPosition(edge + QPointF(25, 0));
    const auto viewportRevision = viewport.revision();
    input.updateSelectionResizeAtCanvasPosition(edge + QPointF(25, 0));
    require(viewport.revision() == viewportRevision, "duplicate pointer samples must be inert");
    auto& edits = dynamic_cast<ScreenshotSelectionToolbarCommandSink&>(commands);
    edits.setSelectionEffectWidthFromToolbar(7);
    edits.adjustSelectionFromToolbar(2, 2, 2, 2);
    checkOriginal();
    QString errorCode;
    controller.mcpCommand(QStringLiteral("snow_shot_screenshot_set_selection_style"),
                          {{QStringLiteral("corner_radius"), 5}},
                          [&](QJsonObject, QString error) { errorCode = error; });
    require(errorCode == QStringLiteral("busy") && !controller.mcpExportArtifact(1.0),
            "a paused stream must not admit editor commands or export the editor selection");
    require(viewport.bounds().width() == first.united(second).width() + 25,
            "a paused stream must keep its own resize target");
    input.finishSelectionResizeAtCanvasPosition(edge + QPointF(45, 0));
    waitForScrollingFrame(controller);
    checkOriginal();
    require(viewport.bounds().width() == first.united(second).width() + 45 &&
                sources->selectionHistory().back() == viewport.bounds(),
            "a resize must restart scrolling with the new temporary bounds");
    require(Access::toolbar(controller)
                ->palette()
                ->activateScreenshotShortcut(QStringLiteral("scrolling_screenshot")),
            "the scrolling shortcut must toggle the tool off");
    checkOriginal();
    require(!viewport.present() && Access::interaction(controller).movingSelection(),
            "the editor must resume without a viewport or a new edit revision");

    commands.startScrollingScreenshot();
    require(input.beginSelectionResizeAtCanvasPosition(edge),
            "a second scrolling session must use the original bounds");
    input.updateSelectionResizeAtCanvasPosition(edge + QPointF(30, 0));
    commands.setCanvasTool(SnowCanvasTool::Shape);
    input.finishSelectionResizeAtCanvasPosition(edge + QPointF(35, 0));
    require(!viewport.present() && !Access::interaction(controller).dragging(),
            "switching tools must discard an interrupted resize and ignore its release");
    checkOriginal();
    require(selection.duplicateLatestRegion(QPointF(560, 200), QRect(0, 0, 800, 600)) &&
                selection.createdRegionCount() == 3,
            "the latest region must remain available for duplication");

    commands.setMoveTool();
    commands.startScrollingScreenshot();
    controller.mcpCancelCapture();
    const QRect next(40, 30, 150, 100);
    prepareScrollingSelection(controller, next, sources);
    commands.startScrollingScreenshot();
    commands.setMoveTool();
    require(selection.resizable() && selection.pixelSelection() == next,
            "a new capture must start from its own selection");
}

void scrollingMcpMoveAndRectangleResize() {
    QPoint cursor(200, 230);
    ScreenshotController controller;
    Access::setPhysicalCursor(controller, {true, [&] { return std::optional(cursor); },
                                           [&](QPoint point) {
                                               cursor = point;
                                               return true;
                                           }});
    const auto sources = std::make_shared<ScrollingSources>();
    const QRect original(80, 100, 120, 100);
    auto* overlay = prepareScrollingSelection(controller, original, sources);
    auto& selection = Access::selection(controller);
    const auto revision = selection.changeRevision();
    const auto& viewport = Access::interaction(controller).scrollingViewport;
    auto& commands = Access::commands(controller);
    commands.startScrollingScreenshot();
    waitForScrollingFrame(controller);
    bool moved = false;
    controller.mcpCommand(QStringLiteral("snow_shot_screenshot_scrolling"),
                          {{QStringLiteral("action"), QStringLiteral("move")},
                           {QStringLiteral("offset"), QJsonArray{0, 55}}},
                          [&](QJsonObject, QString error) { moved = error.isEmpty(); });
    const QRect target = original.translated(0, 55);
    QElapsedTimer deadline;
    deadline.start();
    while (sources->selectionHistory().size() < 2 && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    const auto state = controller.mcpState().value(QStringLiteral("selection")).toObject();
    require(moved && sources->selectionHistory().back() == target && viewport.bounds() == target &&
                overlay->screenshotSelection() == QRectF(target) &&
                state.value(QStringLiteral("bounds")).toArray() == QJsonArray{80, 155, 120, 100},
            "MCP movement must update capture, overlay and reported bounds together");
    auto& input = Access::overlayInput(controller);
    const auto nudgeRight = [&] {
        for (auto type : {QEvent::ShortcutOverride, QEvent::KeyPress, QEvent::KeyRelease}) {
            PhysicalKeyEvent key(type, Qt::Key_Right, Qt::NoModifier);
            QCoreApplication::sendEvent(overlay, &key);
        }
    };
    nudgeRight();
    require(cursor == QPoint(200, 230), "active scrolling must suppress cursor movement");
    require(input.beginSelectionResizeAtCanvasPosition(cursor),
            "resize handles must follow an MCP move");
    nudgeRight();
    require(cursor == QPoint(201, 230),
            "the border resize must accept one-pixel cursor movement while scrolling is paused");
    input.finishSelectionResizeAtCanvasPosition({245, 230});
    waitForScrollingFrame(controller);
    nudgeRight();
    require(cursor == QPoint(201, 230), "resuming capture must stop keyboard cursor movement");
    require(viewport.bounds() == QRect(80, 155, 165, 100) &&
                sources->selectionHistory().back() == viewport.bounds(),
            "resize must restart at the moved viewport");
    require(input.beginSelectionResizeAtCanvasPosition({245, 230}),
            "begin another resize before returning to the move tool");
    commands.setMoveTool();
    require(controller.mcpState().value(QStringLiteral("capture_phase")).toString() == u"editing" &&
                !viewport.present() && selection.pixelSelection() == original &&
                overlay->screenshotSelection() == QRectF(original) &&
                selection.changeRevision() == revision,
            "ordinary rectangles must stay intact across scrolling and resizing");
}

void scrollingRestoresCustomSelectionOnStopAndFailure() {
    ScreenshotController controller;
    const QRect bounds(80, 90, 180, 140);
    ScreenshotSelectionParams params;
    params.selection = bounds;
    Access::prepareSelection(controller, QImage(800, 600, QImage::Format_RGBA8888), params, true);
    auto& selection = Access::selection(controller);
    QPainterPath path;
    path.addEllipse(QRectF(bounds));
    const auto region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Freehand);
    selection.setSelectionRegion(region);
    selection.setRegionType(ScreenshotRegionType::Freehand);
    const auto revision = selection.changeRevision();
    const auto checkOriginal = [&] {
        require(!Access::interaction(controller).scrollingViewport.present() &&
                    selection.changeRevision() == revision &&
                    Access::interaction(controller).movingSelection() &&
                    selection.regionType() == ScreenshotRegionType::Freehand &&
                    selection.selectionRegion() == region,
                "returning from scrolling must restore the custom path and editing mode");
    };
    auto& commands = Access::commands(controller);
    // There is no overlay to host a scrolling capture yet.
    commands.startScrollingScreenshot();
    require(selection.changeRevision() == revision, "rejected scrolling changed the selection");
    checkOriginal();

    Access::presentSelection(controller);
    Access::setScrollingSource(controller, [](QRect rect) {
        return std::make_unique<FixtureScrollingSource>(rect.size());
    });
    commands.startScrollingScreenshot();
    require(selection.changeRevision() == revision && selection.selectionRegion() == region &&
                selection.regionType() == ScreenshotRegionType::Freehand &&
                Access::interaction(controller).scrollingViewport.bounds() == bounds,
            "the freehand model must stay intact underneath the scrolling rectangle");
    bool stopped = false;
    controller.mcpCommand(
        QStringLiteral("snow_shot_screenshot_scrolling"),
        {{QStringLiteral("action"), QStringLiteral("stop")}},
        [&](const QJsonObject&, const QString& error) { stopped = error.isEmpty(); });
    require(stopped, "the scrolling stop command must complete");
    checkOriginal();

    Access::setScrollingSource(controller, [](QRect) {
        return std::make_unique<FixtureScrollingSource>(
            snow_shot::CaptureFailure{QStringLiteral("test timeout"),
                                      snow_shot::CaptureFailure::Kind::BlockingFirstFrameTimeout});
    });
    commands.startScrollingScreenshot();
    require(Access::interaction(controller).scrollingCapture(), "start the failing source");
    QElapsedTimer deadline;
    deadline.start();
    while (Access::interaction(controller).scrollingCapture() && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    checkOriginal();
}

void scrollingToolbarFollowsSelectionDrag(ScrollingMode mode, SecondDisplayCanvas second) {
    const bool horizontal = mode == ScrollingMode::Horizontal;
    constexpr int displayWidth = 1440;
    const QRect selection = horizontal ? QRect(930, 150, 175, 180) : QRect(80, 120, 350, 210);
    ScreenshotController controller;
    const auto sources = std::make_shared<ScrollingSources>();
    auto* overlay = prepareScrollingSelection(controller, selection, sources, second, displayWidth);
    const auto& viewport = Access::interaction(controller).scrollingViewport;
    const auto revision = Access::selection(controller).changeRevision();
    Access::commands(controller).startScrollingScreenshot();
    waitForScrollingFrame(controller);
    auto* toolbar = overlay->findChild<ScreenshotToolbarWindow*>();
    require(toolbar && toolbar->isVisible() && !toolbar->styleToolbarAboveMain(),
            "the scrolling toolbar must start below the selection");
    if (horizontal) {
        toolbar
            ->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotScrollingHorizontalButton"))
            ->click();
        waitForScrollingFrame(controller);
    }
    auto* button = toolbar->findChild<adqt::widgets::AdButton*>(
        horizontal ? QStringLiteral("screenshotScrollingMoveHorizontalButton")
                   : QStringLiteral("screenshotScrollingMoveVerticalButton"));
    require(button && button->isEnabled(), "the active axis must expose its move control");
    const auto send = [button](QEvent::Type type, QPointF position) {
        const auto changed = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        const auto held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, button->mapFromGlobal(position), position, changed, held,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(button, &event);
    };

    const auto originalPosition = toolbar->contentPosition();
    const auto nativeId = toolbar->internalWinId();
    const auto originalRequests = sources->selectionHistory().size();
    const QPointF pointer(horizontal ? 1000.375 : 500.375, 150.375);
    const auto findHint = [&] {
        return overlay->findChild<CanvasStatusReadout*>(
            QStringLiteral("scrollingSelectionMoveHint"));
    };
    require(!findHint(), "scrolling capture must start without a drag hint");
    send(QEvent::MouseButtonPress, pointer);
    QElapsedTimer pauseDeadline;
    pauseDeadline.start();
    while (!findHint() && pauseDeadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    auto* hint = findHint();
    require(hint && hint->isVisible() &&
                hint->message() == CanvasStatusReadout::Message::ScrollingSelectionMove,
            "pausing for a drag must show the resume hint");
    const auto checkHintAnchor = [&](const QRect& area) {
        const auto* host = qobject_cast<ScreenshotOverlayWindow*>(hint->parentWidget());
        require(host && host->canvas(),
                "the hint must belong to the overlay containing the selection");
        const auto* canvas = host->canvas();
        const QRect anchor = canvas->canvasToViewTransform()
                                 .mapRect(QRectF(area))
                                 .intersected(QRectF(canvas->rect()))
                                 .translated(canvas->pos())
                                 .toRect();
        require(hint->isVisible() && anchor.contains(hint->geometry()) &&
                    hint->x() == anchor.left() + 8 &&
                    hint->geometry().bottom() == anchor.bottom() - 8,
                "the hint must follow the selection's lower-left corner");
    };
    checkHintAnchor(selection);
    send(QEvent::MouseMove, pointer + QPointF(0.25, 0.25));
    require(viewport.bounds() == selection,
            "a subpixel drag must round the displacement from the press");
    const QPointF within = pointer + QPoint(70, 65);
    send(QEvent::MouseMove, within);
    require(viewport.bounds() == selection.translated(horizontal ? QPoint(70, 0) : QPoint(0, 65)),
            "a diagonal drag must follow the mouse exactly on the active axis");
    checkHintAnchor(viewport.bounds());
    require(toolbar->contentPosition() != originalPosition,
            "the toolbar must follow the first move");
    require(button->isDown() && sources->selectionHistory().size() == originalRequests,
            "the initial gesture must stay pressed and hold capture paused");
    const auto intermediatePosition = toolbar->contentPosition();
    const QPointF final = horizontal ? QPointF(1680.375, 150.375) : QPointF(500.375, 415.375);
    send(QEvent::MouseMove, final);
    const QRect moved = viewport.bounds();
    // From x=1440 the second display has two backing pixels per point.
    const int canvasDx = second == SecondDisplayCanvas::Pixels ? 920 : 680;
    const QRect expected =
        horizontal ? selection.translated(canvasDx, 0) : selection.translated(0, 265);
    require(moved == expected, "the last drag sample must map to the expected selection");
    checkHintAnchor(moved);
    require((hint->parentWidget() != overlay) == horizontal,
            "the hint must move across displays with the selection");
    require(toolbar->contentPosition() != intermediatePosition,
            "the last drag sample must anchor the toolbar before release");
    require(toolbar->parentWidget() == overlay && toolbar->internalWinId() == nativeId &&
                button->isDown(),
            "the live move must retain native toolbar ownership and the active gesture");
    if (horizontal) {
        require(toolbar->occupiedContentRect().translated(toolbar->contentPosition()).left() >=
                    displayWidth,
                "the toolbar must follow onto the scaled display");
    } else {
        require(toolbar->styleToolbarAboveMain(),
                "the toolbar must flip at the bottom display edge");
    }
    send(QEvent::MouseButtonRelease, final);
    require(hint->isHidden(), "release must clear the drag hint before capture resumes");
    QElapsedTimer deadline;
    deadline.start();
    while (sources->selectionHistory().size() == originalRequests && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    const auto requests = sources->selectionHistory();
    require(!button->isDown() && requests.size() == originalRequests + 1 &&
                requests.back() == expected && (!horizontal || toolbar->parentWidget() != overlay),
            "release must finish the grab, reconcile the owner, and resume once at the final "
            "selection");
    Access::commands(controller).setMoveTool();
    require(!viewport.present() && Access::selection(controller).pixelSelection() == selection &&
                Access::selection(controller).changeRevision() == revision,
            "a toolbar drag must never edit the original rectangle");
}

void recordingHandoffPreservesEditableSelection(bool scrolling) {
    ScreenshotController controller;
    const auto sources = std::make_shared<ScrollingSources>();
    prepareScrollingSelection(controller, QRect(10, 10, 100, 90), sources);
    auto& selection = Access::selection(controller);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    selection.setSelectionRect(QRect(150, 100, 90, 80));
    selection.commitRegionOperation();
    const auto revision = selection.changeRevision();
    if (scrolling) {
        Access::commands(controller).startScrollingScreenshot();
        waitForScrollingFrame(controller);
        auto& input = Access::overlayInput(controller);
        require(input.beginSelectionResizeAtCanvasPosition({240, 100}), "resize before recording");
        input.finishSelectionResizeAtCanvasPosition({280, 100});
        waitForScrollingFrame(controller);
    }
    bool handedOff = false;
    QObject::connect(&controller, &ScreenshotController::captureActivityChanged, &controller,
                     [&](const QString& source, bool active) {
                         if (active && source == QStringLiteral("recording-transition"))
                             handedOff = selection.multiRegionEditing() &&
                                         selection.createdRegionCount() == 2 &&
                                         selection.changeRevision() == revision;
                     });
    Access::commands(controller).startScreenRecording();
    require(handedOff, "reading the recording bounds must not replace the editable selection");
    QCoreApplication::processEvents();
    const auto* recorder = controller.automationRecordingController();
    require(recorder && recorder->isOpen() &&
                recorder->automationState().value(QStringLiteral("region")).toArray() ==
                    QJsonArray{10, 10, scrolling ? 270 : 230, 170},
            "the recorder must receive the displayed bounds before the screenshot session ends");
}

void audioShortcutOpensWithoutCapturingTheDesktop() {
    const snow_shot::storage::RecordingSettings settings;
    require(settings.setMicrophoneEnabled(true) && settings.setSystemAudioEnabled(false) &&
                settings.setStartDelaySeconds(0),
            "prepare microphone-only recording");
    for (bool copy : {false, true}) {
        require(settings.setOutputFormat(QStringLiteral("m4a")), "select audio recording");
        ScreenshotController controller;
        int checks = 0;
        controller.setRecordingPermissionCheck([&](bool screen, bool mic, bool input, bool) {
            ++checks;
            require(!screen && mic && !input,
                    "starting microphone audio only requests microphone access");
            return false;
        });
        controller.setCaptureSuspended(true);
        controller.captureAndStartScreenRecording();
        require(!controller.automationRecordingController()->isOpen() && checks == 0,
                "audio launch observes capture suspension without querying permissions");
        controller.setCaptureSuspended(false);
        if (copy)
            controller.startOrStopScreenRecordingAndCopy();
        else
            controller.captureAndStartScreenRecording();
        auto* recorder = controller.automationRecordingController();
        require(recorder && recorder->isOpen() && checks == 0,
                "the real recording shortcut opens controls without admitting a screen capture");
        recorder->startRecording();
        require(checks == 1 && !recorder->isRecording(),
                "denied microphone access prevents recording");
    }
    require(settings.setOutputFormat(QStringLiteral("mp4")), "select video recording");
    ScreenshotController controller;
    int checks = 0;
    controller.setRecordingPermissionCheck([&](bool screen, bool mic, bool input, bool) {
        ++checks;
        require(screen && !mic && !input, "only screen access is needed for region selection");
        return false;
    });
    controller.captureAndStartScreenRecording();
    require(checks == 1 && !controller.automationRecordingController()->isOpen(),
            "denying screen access keeps the video selector closed");
}

void drainRetiredCaptureSurfaces() {
    QVector<QPointer<QWidget>> retired;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (qobject_cast<ScreenshotOverlayWindow*>(widget) ||
            qobject_cast<ScreenshotPinnedWindow*>(widget))
            retired.append(widget);
    }
    // Controller shutdown releases native surfaces and queues QObject deletion. A local
    // processEvents loop in the next fixture does not drain DeferredDelete on its behalf.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    for (const auto& surface : retired)
        require(!surface,
                "retired controller surfaces must finish queued deletion before the next fixture");
}

ScreenshotPinnedWindow* fixturePin(const QString& id) {
    ScreenshotPinnedWindow* found = nullptr;
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(widget);
            pin && pin->persistenceId() == id) {
            require(!found, "coalesced restoration cannot duplicate a persisted pin identity");
            found = pin;
        }
    }
    return found;
}

void cancellingWhileRecapturePreparesReleasesInput() {
    QWidget hiddenWindow;
    bool inputTransparent = false;
    ScreenshotController controller;
    QImage image(32, 32, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(0, 0, 32, 32);
    ScreenshotControllerTestAccess::prepareSelection(controller, std::move(image), selection);
    ScreenshotControllerTestAccess::prepareRecaptureInput(controller, hiddenWindow,
                                                          inputTransparent);
    require(inputTransparent && !hiddenWindow.isVisible(),
            "recapture preparation owns input state and a hidden window");

    controller.mcpCancelCapture();

    require(!inputTransparent, "cancelling must immediately restore prepared recapture input");
    require(!hiddenWindow.isVisible(), "cancelling must leave retired capture windows hidden");
}

void reportRestoreFailure(const QString& id, const ScreenshotController& controller) {
    auto* pin = fixturePin(id);
    std::cerr << "restore fixture id=" << qPrintable(id)
              << " blocked=" << controller.blocksApplicationUpdate(false)
              << " matching_pin=" << (pin != nullptr);
    if (pin) {
        const auto image = pin->persistenceSnapshot().image;
        std::cerr
            << " visible=" << pin->isVisible() << " image=" << image.width() << 'x'
            << image.height() << " format=" << image.format() << " state="
            << QJsonDocument(pin->automationState()).toJson(QJsonDocument::Compact).constData();
    }
    const auto summary =
        snow_shot::storage::ApplicationStorage::instance().pinnedWindows().summary(id);
    if (summary)
        std::cerr << " stored_hidden=" << summary->hidden << " stored_pending=" << summary->pending
                  << " stored_ignored=" << summary->ignored;
    std::cerr << '\n';
}

void requireFixturePixels(const ScreenshotPinnedWindow& pin, const QImage& expected) {
    // Windows reloads persisted PNGs as BGRA; compare canonical pixel rows rather than
    // QImage storage format, padding, color-space metadata or the decoder's allocation owner.
    const auto actual = pin.persistenceSnapshot().image.convertToFormat(QImage::Format_RGBA8888);
    const auto reference = expected.convertToFormat(QImage::Format_RGBA8888);
    require(!actual.isNull() && actual.size() == reference.size(),
            "restored pin retains the complete original source dimensions");
    for (int row = 0; row != reference.height(); ++row)
        require(std::memcmp(actual.constScanLine(row), reference.constScanLine(row),
                            static_cast<std::size_t>(reference.width()) * 4) == 0,
                "restored pin retains every original canonical RGBA pixel");
}

void closeFixturePin(const QString& id) {
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(widget);
            pin && pin->persistenceId() == id)
            require(pin->close(), "close restored fixture before its storage is removed");
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    for (auto* widget : QApplication::topLevelWidgets()) {
        if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(widget))
            require(pin->persistenceId() != id, "restored fixture releases its native window");
    }
}

void directCaptureDestructionKeepsControllerAvailableToActivityObservers() {
    for (const bool explicitShutdown : {false, true}) {
        auto controller = std::make_unique<snow_shot::presentation::DirectCaptureController>();
        QObject observer;
        int inactiveNotifications = 0;
        auto* retiring = controller.get();
        QObject::connect(
            retiring, &snow_shot::presentation::DirectCaptureController::captureActivityChanged,
            &observer, [&](const QString&, bool active) {
                require(!active && !retiring->blocksApplicationUpdate(),
                        "direct capture shutdown observers can inspect the inactive controller");
                ++inactiveNotifications;
            });
        if (explicitShutdown) {
            controller->shutdown();
        }
        controller.reset();
        require(inactiveNotifications == 2,
                "direct capture shutdown must release each activity source exactly once");
    }
}

class CapturePreparationPopup final : public QWidget {
  public:
    CapturePreparationPopup() : QWidget(nullptr, Qt::Popup) {}

    std::function<void()> closing;
    bool acceptClose = true;

  protected:
    void closeEvent(QCloseEvent* event) override {
        if (acceptClose)
            hide();
        closing();
        event->setAccepted(acceptClose);
    }
};

void refusedPreparationPublishesCurrentAvailabilityAfterUnwinding() {
    enum class Entry { Action, GlobalMouse, Mcp };
    for (const auto entry : {Entry::Action, Entry::GlobalMouse, Entry::Mcp}) {
        bool lastAvailability = true;
        bool returned = false;
        int restoredNotifications = 0;
        auto controller = std::make_unique<ScreenshotController>();
        QObject::connect(controller.get(), &ScreenshotController::captureAvailabilityChanged,
                         controller.get(), [&](bool available) {
                             lastAvailability = available;
                             if (available) {
                                 require(returned,
                                         "availability observers run after capture callers unwind");
                                 ++restoredNotifications;
                             }
                         });
        CapturePreparationPopup popup;
        popup.acceptClose = false;
        popup.closing = [&] {
            controller->setCaptureSuspended(true);
            controller->setCaptureSuspended(false);
        };
        popup.show();
        require(QApplication::activePopupWidget() == &popup,
                "refused preparation owns popup input");
        bool accepted = true;
        if (entry == Entry::Action) {
            accepted = controller->captureForAction(ScreenshotController::CaptureAction::Copy);
        } else if (entry == Entry::GlobalMouse) {
            accepted = controller->beginGlobalMouseCapture(
                snow_shot::presentation::settings::SettingsGlobalMouseAction::ScreenshotCopy, 1,
                QPointF(2, 3));
        } else {
            QString error;
            accepted = controller->mcpBegin({}, &error);
            require(error == QStringLiteral("capture_unavailable"), "refused MCP preparation");
        }
        returned = true;
        require(!accepted && popup.isVisible() && controller->captureAvailable() &&
                    !controller->captureAcquisitionActive(),
                "a refused blocker releases preparation without starting native capture");
        QCoreApplication::processEvents();
        require(lastAvailability && restoredNotifications == 1,
                "refused preparation restores availability for subscribed input producers");
    }
}

void preparationAvailabilityRefreshIsCurrentAndLifetimeBound() {
    bool lastAvailability = true;
    auto controller = std::make_unique<ScreenshotController>();
    QObject::connect(controller.get(), &ScreenshotController::captureAvailabilityChanged,
                     controller.get(), [&](bool available) { lastAvailability = available; });
    CapturePreparationPopup popup;
    popup.acceptClose = false;
    popup.closing = [&] {
        controller->setCaptureSuspended(true);
        controller->setCaptureSuspended(false);
    };
    popup.show();
    require(!controller->captureForAction(ScreenshotController::CaptureAction::Copy),
            "queue an availability refresh after refused preparation");
    controller->setCaptureSuspended(true);
    QCoreApplication::processEvents();
    require(!lastAvailability && !controller->captureAvailable(),
            "an obsolete idle snapshot cannot reopen a subsequently suspended controller");
    controller->setCaptureSuspended(false);
    require(lastAvailability, "ordinary suspension restoration still publishes immediately");

    require(!controller->captureForAction(ScreenshotController::CaptureAction::Copy),
            "queue another refresh before owner retirement");
    controller.reset();
    QCoreApplication::processEvents();
    require(!controller, "queued availability publication cannot retain its retired controller");

    controller = std::make_unique<ScreenshotController>();
    QObject::connect(controller.get(), &ScreenshotController::captureAvailabilityChanged,
                     controller.get(), [&](bool available) {
                         if (available)
                             controller.reset();
                     });
    require(!controller->captureForAction(ScreenshotController::CaptureAction::Copy),
            "refused capture returns before availability observers can retire its controller");
    QCoreApplication::processEvents();
    require(!controller, "restored availability safely permits observer-driven retirement");
}

void capturePreparationReservesAdmissionAndRechecksAfterBlockers() {
    int selectionStarts = 0;
    int delayedStarts = 0;
    ScreenshotController controller;
    QObject::connect(&controller, &ScreenshotController::captureActivityChanged, &controller,
                     [&](const QString& source, bool active) {
                         if (!active)
                             return;
                         if (source == QStringLiteral("selection")) {
                             ++selectionStarts;
                             // Keep this characterization isolated even if admission regresses:
                             // a declined workflow must never invoke native desktop capture.
                             controller.setCaptureSuspended(true);
                         }
                         if (source == QStringLiteral("delay"))
                             ++delayedStarts;
                     });
    CapturePreparationPopup popup;
    bool nestedAccepted = true;
    bool preparationBlocked = false;
    popup.closing = [&] {
        preparationBlocked =
            !controller.captureAvailable() && controller.blocksApplicationUpdate(false) &&
            controller.blocksMemoryTrimming() && controller.blocksMemoryTrimming(false);
        nestedAccepted = controller.captureForAction(ScreenshotController::CaptureAction::Copy);
        controller.startDelayedCapture(1);
        controller.setCaptureSuspended(true);
    };
    popup.show();
    require(QApplication::activePopupWidget() == &popup,
            "capture preparation fixture owns popup input");
    const bool accepted = controller.captureForAction(ScreenshotController::CaptureAction::None);
    require(
        !accepted && !nestedAccepted && preparationBlocked && selectionStarts == 0 &&
            delayedStarts == 0 && !controller.captureAcquisitionActive(),
        "blocker close reserves admission, rejects nested/new delay work and honors suspension");
    controller.setCaptureSuspended(false);
    require(controller.captureAvailable(),
            "failed preparation releases its reservation for the next independent request");
    controller.setCaptureSuspended(true);
    require(controller.blocksMemoryTrimming() && !controller.blocksMemoryTrimming(false),
            "final Store validation excludes only its own pause on an otherwise idle controller");
    controller.setCaptureSuspended(false);
}

void capturePreparationCannotReplaceWorkCreatedWhileClosingABlocker() {
    ScreenshotController controller;
    CapturePreparationPopup popup;
    QImage image(24, 24, QImage::Format_RGBA8888);
    image.fill(Qt::blue);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(2, 3, 8, 9);
    popup.closing = [&] {
        ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
    };
    popup.show();
    require(!controller.captureForAction(ScreenshotController::CaptureAction::Copy) &&
                controller.mcpState().value(QStringLiteral("capture_phase")).toString() ==
                    QStringLiteral("editing") &&
                controller.blocksMemoryTrimming(false),
            "final admission preserves an editor established by blocker close callbacks");
}

void capturePreparationRechecksAfterActivityObservers() {
    for (const bool historyEdit : {false, true}) {
        int starts = 0;
        int retires = 0;
        int waits = 0;
        std::weak_ptr<int> pendingWait;
        ScreenshotController controller;
        controller.setPrepareCaptureAcquisition([&] {
            const auto pending = std::make_shared<int>(1);
            pendingWait = pending;
            return [pending, &waits] { waits += *pending; };
        });
        QObject::connect(&controller, &ScreenshotController::captureActivityChanged, &controller,
                         [&](const QString& source, bool active) {
                             if (source != QStringLiteral("selection"))
                                 return;
                             if (active) {
                                 require(!pendingWait.expired(),
                                         "activity must follow acquisition preparation");
                                 ++starts;
                                 controller.setCaptureSuspended(true);
                             } else {
                                 ++retires;
                             }
                         });
        if (historyEdit)
            controller.editHistoryRecord(QStringLiteral("blocked-history-edit"));
        else
            require(!controller.captureForAction(ScreenshotController::CaptureAction::Copy),
                    "activity observer suspension must decline capture");
        require(
            starts == 1 && retires == 1 && !controller.captureAcquisitionActive(),
            "activity observer suspension declines before native dispatch and retires activity");
        require(pendingWait.expired() && waits == 0,
                "the abandoned capture must release its compositor wait without running it");
        controller.setCaptureSuspended(false);
        require(controller.captureAvailable(),
                "activity observer refusal releases the preparation reservation");
    }
}

void plainGlobalMouseScreenshotHasNoPendingAction() {
    using Action = snow_shot::presentation::settings::SettingsGlobalMouseAction;
    int starts = 0;
    ScreenshotController controller;
    QObject::connect(&controller, &ScreenshotController::captureActivityChanged, &controller,
                     [&](const QString& source, bool active) {
                         if (source != QStringLiteral("selection") || !active)
                             return;
                         ++starts;
                         require(ScreenshotControllerTestAccess::pendingCaptureAction(controller) ==
                                     ScreenshotController::CaptureAction::None,
                                 "a plain global mouse screenshot must enter normal editing");
                         controller.setCaptureSuspended(true);
                     });
    require(!controller.beginGlobalMouseCapture(Action::Screenshot, 1, QPointF(2, 3)) &&
                starts == 1 && !controller.captureAcquisitionActive(),
            "plain screenshot must prepare capture before the fixture blocks native acquisition");
}

void capturePreparationSurvivesControllerRetirement() {
    enum class Entry { Action, GlobalMouse, Mcp };
    for (const auto entry : {Entry::Action, Entry::GlobalMouse, Entry::Mcp}) {
        auto controller = std::make_unique<ScreenshotController>();
        auto* retiring = controller.get();
        CapturePreparationPopup popup;
        popup.closing = [&] { controller.reset(); };
        popup.show();
        require(QApplication::activePopupWidget() == &popup,
                "retirement fixture closes the blocker before any native capture dispatch");
        bool accepted = true;
        if (entry == Entry::Action) {
            accepted = retiring->captureForAction(ScreenshotController::CaptureAction::Copy);
        } else if (entry == Entry::GlobalMouse) {
            accepted = retiring->beginGlobalMouseCapture(
                snow_shot::presentation::settings::SettingsGlobalMouseAction::ScreenshotCopy, 1,
                QPointF(2, 3));
        } else {
            QString error;
            accepted = retiring->mcpBegin({}, &error);
            require(error == QStringLiteral("capture_unavailable"),
                    "MCP reports preparation refusal after its controller is retired");
        }
        require(!accepted && !controller,
                "each capture caller survives blocker-driven retirement without trailing access");
    }
}

void delayedPresentationWaitsForSuspensionRestoration() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.configuration().setValue(
                QStringLiteral("pin_to_screen/automatic_text_recognition"), false),
            "disable recognition in the isolated restore fixture");
    snow_shot::storage::PinnedWindowRecord record;
    record.id = QStringLiteral("22222222-2222-4222-8222-222222222222");
    record.image = QImage(8, 8, QImage::Format_RGBA8888);
    record.image.fill(Qt::blue);
    record.nativeGeometry = QRect(0, 0, 8, 8);
    record.canvasSourceRect = QRectF(record.nativeGeometry);
    record.contentCanvasRect = record.canvasSourceRect;
    record.surfaceCanvasRect = record.canvasSourceRect;
    record.initialWindowSize = record.image.size();
    require(storage.pinnedWindows().upsert(record).success &&
                storage.pinnedWindows().flush().success,
            "persist isolated content for delayed restoration");
    {
        ScreenshotController controller;
        controller.prewarmResources();
        controller.restorePinnedWindows();
        controller.setCaptureSuspended(true);
        controller.restoreActivePinnedGroupWindows();
        for (int i = 0; i != 12; ++i)
            QCoreApplication::processEvents();
        for (auto* widget : QApplication::topLevelWidgets()) {
            require(!qobject_cast<ScreenshotOverlayWindow*>(widget) &&
                        !qobject_cast<ScreenshotPinnedWindow*>(widget) &&
                        !qobject_cast<ScreenshotToolbarWindow*>(widget),
                    "queued prewarm and restore cannot construct presentation while suspended");
        }
        controller.setCaptureSuspended(false);
        QElapsedTimer timer;
        timer.start();
        QPointer<ScreenshotPinnedWindow> restored;
        while (!restored && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            if (auto* pin = fixturePin(record.id);
                pin && pin->isVisible() &&
                pin->automationState().value(QStringLiteral("ready")).toBool() &&
                !controller.blocksApplicationUpdate(false))
                restored = pin;
            if (!restored)
                QThread::msleep(1);
        }
        if (!restored)
            reportRestoreFailure(record.id, controller);
        require(restored, "resuming retains and presents the deferred persisted pin");
        int preparedToolbars = 0;
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            if (auto* toolbar = qobject_cast<ScreenshotToolbarWindow*>(widget)) {
                require(toolbar->isHidden(), "the editing toolbar must stay hidden during prewarm");
                ++preparedToolbars;
            }
        }
        require(preparedToolbars == 1, "startup prewarm must prepare one editing toolbar");
        requireFixturePixels(*restored, record.image);
        closeFixturePin(record.id);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(storage.pinnedWindows().remove(record.id).success,
            "remove completed isolated restoration fixture");
}

void acceptedRestorationBlocksApplicationTransitionsUntilPresentationSettles() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    snow_shot::storage::PinnedWindowRecord record;
    record.id = QStringLiteral("33333333-3333-4333-8333-333333333333");
    record.image = QImage(8, 8, QImage::Format_RGBA8888);
    record.image.fill(Qt::green);
    record.nativeGeometry = QRect(0, 0, 8, 8);
    record.canvasSourceRect = QRectF(record.nativeGeometry);
    record.contentCanvasRect = record.canvasSourceRect;
    record.surfaceCanvasRect = record.canvasSourceRect;
    record.initialWindowSize = record.image.size();
    require(storage.pinnedWindows().upsert(record).success &&
                storage.pinnedWindows().flush().success,
            "persist isolated content for accepted restoration");
    {
        ScreenshotController controller;
        require(!controller.blocksApplicationUpdate() && !controller.blocksMemoryTrimming(),
                "an idle controller initially permits transitions");
        controller.showPinnedRecord(record.id);
        // No event delivery follows admission: even an already-finished load still owns a
        // queued GUI/native presentation, which a pool drain cannot retire on its behalf.
        require(controller.blocksApplicationUpdate() && controller.blocksMemoryTrimming(),
                "accepted restore blocks transitions before its queued presentation completes");
        controller.setCaptureSuspended(true);
        require(controller.blocksApplicationUpdate(false),
                "excluding a pause reservation does not hide an accepted restore");
        controller.setCaptureSuspended(false);
        QElapsedTimer timer;
        timer.start();
        while (controller.blocksApplicationUpdate() && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            if (controller.blocksApplicationUpdate())
                QThread::msleep(1);
        }
        auto* restored = fixturePin(record.id);
        const bool ready = restored && restored->isVisible() &&
                           restored->automationState().value(QStringLiteral("ready")).toBool();
        if (!ready || controller.blocksApplicationUpdate())
            reportRestoreFailure(record.id, controller);
        require(ready && !controller.blocksApplicationUpdate() &&
                    !controller.blocksMemoryTrimming(),
                "restoration releases its blocker only after actual native presentation settles");
        requireFixturePixels(*restored, record.image);
        closeFixturePin(record.id);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(storage.pinnedWindows().remove(record.id).success,
            "remove completed accepted restoration fixture");
}
} // namespace

// Linked only into test builds to exercise the real controller and all its dependencies.
// Entered before singleton acquisition or diagnostics can access the user's configuration.
int runScreenshotControllerLifetimeTests(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    adqt::widgets::initializePlatformCompatibility(application);
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(temporary.isValid() &&
                storage.initialize(isolatedStorageOptions(temporary.path())).success,
            "controller lifetime tests require isolated storage");

    if (application.arguments().contains(QStringLiteral("--recording-shortcut-launch-tests"))) {
        recordingHandoffPreservesEditableSelection(false);
        recordingHandoffPreservesEditableSelection(true);
        audioShortcutOpensWithoutCapturingTheDesktop();
        return 0;
    }

    if (application.arguments().contains(QStringLiteral("--scrolling-interface-tests"))) {
        scrollingInterfacePromptChoices(temporary.path());
        scrollingTemporarilyUsesSelectionBounds();
        scrollingMcpMoveAndRectangleResize();
        scrollingRestoresCustomSelectionOnStopAndFailure();
        scrollingToolbarFollowsSelectionDrag(ScrollingMode::Vertical, SecondDisplayCanvas::None);
        for (const auto canvas : {SecondDisplayCanvas::Pixels, SecondDisplayCanvas::Points}) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            scrollingToolbarFollowsSelectionDrag(ScrollingMode::Horizontal, canvas);
        }
        snow_shot::capture_detail::ScreenshotScrollingPipeline::waitForShutdowns();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        storage.shutdown();
        return 0;
    }

    directCaptureDestructionKeepsControllerAvailableToActivityObservers();
    refusedPreparationPublishesCurrentAvailabilityAfterUnwinding();
    drainRetiredCaptureSurfaces();
    preparationAvailabilityRefreshIsCurrentAndLifetimeBound();
    drainRetiredCaptureSurfaces();
    capturePreparationReservesAdmissionAndRechecksAfterBlockers();
    drainRetiredCaptureSurfaces();
    capturePreparationCannotReplaceWorkCreatedWhileClosingABlocker();
    drainRetiredCaptureSurfaces();
    capturePreparationRechecksAfterActivityObservers();
    drainRetiredCaptureSurfaces();
    plainGlobalMouseScreenshotHasNoPendingAction();
    drainRetiredCaptureSurfaces();
    capturePreparationSurvivesControllerRetirement();
    drainRetiredCaptureSurfaces();
    cancellingWhileRecapturePreparesReleasesInput();
    drainRetiredCaptureSurfaces();
    delayedPresentationWaitsForSuspensionRestoration();
    acceptedRestorationBlocksApplicationTransitionsUntilPresentationSettles();
    auto controller = std::make_unique<ScreenshotController>();
    require(!controller->blocksApplicationUpdate(), "idle capture initially permits handoff");
    controller->setCaptureSuspended(true);
    require(controller->blocksApplicationUpdate() && !controller->blocksApplicationUpdate(false),
            "own admission closure stays distinct from actual capture work in final validation");
    controller->setCaptureSuspended(false);
    QObject observer;
    int inactiveNotifications = 0;
    auto* retiring = controller.get();
    QObject::connect(
        retiring, &ScreenshotController::captureActivityChanged, &observer,
        [&](const QString&, bool active) {
            require(!active && !retiring->captureAcquisitionActive(),
                    "final capture activity observers can inspect the inactive controller");
            require(!retiring->captureAvailable(),
                    "shutdown closes capture admission before notifying activity observers");
            static_cast<void>(retiring->blocksMemoryTrimming());
            ++inactiveNotifications;
        });
    controller.reset();
    require(inactiveNotifications > 0, "controller destruction must release capture activity");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    storage.shutdown();
    std::cout << "Screenshot controller lifetime tests passed\n";
    return 0;
}

int runOcrProxyStartupTests(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    adqt::widgets::initializePlatformCompatibility(application);
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(temporary.isValid() &&
                storage.initialize(isolatedStorageOptions(temporary.path())).success,
            "OCR proxy startup tests require isolated storage");
    const QString saved = QStringLiteral("http://user:p%40ss@127.0.0.1:7890");
    require(storage.configuration().setValues(
                {{QStringLiteral("network/proxy"), QStringLiteral("manual")},
                 {QStringLiteral("network/http_proxy"), saved},
                 {QStringLiteral("tray/enabled"), false}}) &&
                storage.flushNow().success,
            "save proxy preferences before application construction");
    storage.shutdown();
    require(storage.initialize(isolatedStorageOptions(temporary.path())).success,
            "reload saved proxy settings as on application restart");
    {
        snow_shot::app::ApplicationController controller(application);
        auto* service = controller.findChild<ScreenshotOcrRecognitionService*>();
        require(service != nullptr && service->proxyUrl() == saved && service->processId() == 0,
                "application-owned OCR receives the saved proxy before it starts");
        require(controller.findChild<ScreenshotController*>() == nullptr,
                "OCR proxy initialization does not require a screenshot controller");
        {
            ScreenshotController consumer(nullptr, nullptr, service);
            require(service->proxyUrl() == saved,
                    "injecting the shared service preserves its proxy configuration");
        }
        require(storage.configuration().setValue(QStringLiteral("network/http_proxy"),
                                                 QStringLiteral("http://127.0.0.1:7891")) &&
                    service->proxyUrl() == QStringLiteral("http://127.0.0.1:7891"),
                "the proxy binding survives destruction of a screenshot consumer");
        require(storage.configuration().setValue(QStringLiteral("network/proxy"),
                                                 QStringLiteral("none")) &&
                    service->proxyUrl().isEmpty(),
                "application-owned OCR switches to direct access without a screenshot consumer");
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    storage.shutdown();
    std::cout << "OCR proxy startup tests passed\n";
    return 0;
}
