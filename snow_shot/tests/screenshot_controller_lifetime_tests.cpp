#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/platform/windowcaptureexclusion.h"
#include "snow_shot/presentation/screenrecordingcontroller.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/systemtraycontroller.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/directcapturecontroller.h"
#include "snow_shot/app/applicationcontroller.h"
#include "snow_shot/app/mcp/screenshotmcpserver.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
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
#include "screenshot_controller_test_access.h"
#include "recording_folder_test_support.h"
#include "snow_shot/presentation/screenshotselectionparams.h"

#include "widgets/platform_compatibility.h"
#include "widgets/checkbox.h"
#include "widgets/button.h"
#include "widgets/modal.h"

#include <atomic>
#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLockFile>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>
#include <QWindow>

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
    std::atomic_bool holdFrame{false};
    std::atomic_bool duplicate{false};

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
    explicit FixtureScrollingSource(QSize size, std::shared_ptr<ScrollingSources> sources = {})
        : frame(size, QImage::Format_RGBA8888), source(std::move(sources)) {
        frame.fill(Qt::blue);
    }
    explicit FixtureScrollingSource(snow_shot::CaptureFailure error) : failure(std::move(error)) {}

    snow_shot::capture_detail::ScrollingSourceEvent receive(int) override {
        using Event = snow_shot::capture_detail::ScrollingSourceEvent;
        if (failure.failed())
            return {Event::Kind::Error, {}, failure};
        if (!frame.isNull() && (!source || !source->holdFrame)) {
            Event event;
            event.kind = Event::Kind::Frame;
            event.frame.image = std::exchange(frame, {});
            event.frame.duplicate = source && source->duplicate;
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
    std::shared_ptr<ScrollingSources> source;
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
        return std::make_unique<FixtureScrollingSource>(rect.size(), sources);
    });
    return Access::presentSelection(controller);
}

QJsonObject scrollingState(const ScreenshotController& controller) {
    return controller.mcpState().value(QStringLiteral("scrolling")).toObject();
}

QRect scrollingViewport(const ScreenshotController& controller) {
    const auto bounds =
        scrollingState(controller).value(QStringLiteral("viewport_bounds")).toArray();
    require(bounds.size() == 4, "active scrolling must publish its viewport");
    return {bounds[0].toInt(), bounds[1].toInt(), bounds[2].toInt(), bounds[3].toInt()};
}

void moveScrollingViewport(ScreenshotController& controller, QPoint offset) {
    bool moved = false;
    controller.mcpCommand(
        QStringLiteral("snow_shot_screenshot_scrolling"),
        {{QStringLiteral("action"), QStringLiteral("move")},
         {QStringLiteral("offset"), QJsonArray{offset.x(), offset.y()}}},
        [&](const QJsonObject&, const QString& error) { moved = error.isEmpty(); });
    require(moved, "the scrolling move command must complete");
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

void scrollingWaitsForUsableResult() {
    ScreenshotController controller;
    auto& commands = Access::commands(controller);
    const auto sources = std::make_shared<ScrollingSources>();
    prepareScrollingSelection(controller, QRect(180, 90, 160, 140), sources);
    sources->holdFrame = true;
    commands.startScrollingScreenshot();
    auto* palette = Access::toolbar(controller)->palette();
    auto* copy =
        palette->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotCopyButton"));
    const auto checkPreparing = [&] {
        const auto actions =
            controller.mcpState().value(QStringLiteral("available_actions")).toObject();
        const auto enabled = [&](const QString& action) {
            return actions.value(action).toObject().value(QStringLiteral("enabled")).toBool();
        };
        require(Access::interaction(controller).scrollingCapture() && copy && copy->busy() &&
                    !copy->isEnabled(),
                "Copy shows progress while the first frame is pending");
        require(!enabled(QStringLiteral("export")) && !enabled(QStringLiteral("scroll_once")),
                "automation must not advertise a pending result");
        require(controller.handleActiveScreenshotShortcut(
                    snow_shot::presentation::GlobalShortcutAction::ScreenshotCopy) &&
                    !Access::exportActive(controller),
                "the active screenshot must consume global Copy without starting an export");
        require(!commands.invoke(&ScreenshotToolbarCommandSink::copySelectionToClipboard) &&
                    !commands.invoke(&ScreenshotToolbarCommandSink::saveSelectionToFile) &&
                    !palette->activateScreenshotShortcut(QStringLiteral("copy_to_clipboard")) &&
                    !palette->activateScreenshotShortcut(QStringLiteral("quick_save")),
                "commands and shortcuts must wait for a stitched frame");
    };
    checkPreparing();
    // A full native queue may have evicted the only nonduplicate frame.
    // The fixture sends one observation, then the desktop stays static.
    sources->duplicate = true;
    sources->holdFrame = false;
    waitForScrollingFrame(controller);
    require(copy->isEnabled() && !copy->busy() &&
                palette->canActivateScreenshotShortcut(QStringLiteral("copy_to_clipboard")) &&
                palette->canActivateScreenshotShortcut(QStringLiteral("save_as_file")),
            "a duplicate first observation must enable image and file actions");
    const auto actionEnabled = [&](const QString& action) {
        return controller.mcpState()
            .value(QStringLiteral("available_actions"))
            .toObject()
            .value(action)
            .toObject()
            .value(QStringLiteral("enabled"))
            .toBool();
    };
    const auto revision = scrollingState(controller).value(QStringLiteral("content_revision"));
    require(actionEnabled(QStringLiteral("scroll_once")), "an active source accepts scroll input");
    sources->holdFrame = true;
    moveScrollingViewport(controller, QPoint(0, 20));
    require(actionEnabled(QStringLiteral("export")) &&
                !actionEnabled(QStringLiteral("scroll_once")),
            "reopening the source preserves the export and suspends scroll input");
    sources->holdFrame = false;
    QElapsedTimer resumeDeadline;
    resumeDeadline.start();
    while (!actionEnabled(QStringLiteral("scroll_once")) && resumeDeadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(sources->selectionHistory().size() == 2 &&
                actionEnabled(QStringLiteral("scroll_once")) &&
                scrollingState(controller).value(QStringLiteral("content_revision")) == revision,
            "a duplicate first observation resumes scrolling without changing the export");
    sources->duplicate = false;
    sources->holdFrame = true;
    palette->setScrollingRecognitionMode(ScrollingMode::Horizontal);
    checkPreparing();
    require(palette->activateScreenshotShortcut(QStringLiteral("scrolling_screenshot")) &&
                !Access::interaction(controller).scrollingCapture() &&
                palette->canActivateScreenshotShortcut(QStringLiteral("copy_to_clipboard")),
            "leaving a pending capture restores the ordinary selection");

    sources->holdFrame = false;
    commands.startScrollingScreenshot();
    waitForScrollingFrame(controller);
    require(controller.handleActiveScreenshotShortcut(
                snow_shot::presentation::GlobalShortcutAction::ScreenshotCopy) &&
                Access::exportActive(controller),
            "the copy shortcut must export a ready result after a canceled start");
    QElapsedTimer deadline;
    deadline.start();
    while (Access::exportActive(controller) && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(!Access::exportActive(controller), "the scrolling copy must finish");
}

adqt::widgets::AdModal* scrollingPrompt(ScreenshotController& controller) {
    return controller.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotScrollingInterfacePrompt"));
}

void clickScrollingPromptChoice(QPushButton* choice) {
    auto* surface = choice->window();
    require(surface->isVisible() && surface->windowOpacity() == 1.0,
            "the prompt must remain visible until a choice is made");
    qreal opacityAtHide = -1.0;
    const auto connection = QObject::connect(surface->windowHandle(), &QWindow::visibleChanged,
                                             surface, [&](bool visible) {
                                                 if (!visible)
                                                     opacityAtHide = surface->windowOpacity();
                                             });
    choice->click();
    QObject::disconnect(connection);
    require(opacityAtHide >= 0.0, "the scrolling choice must hide the prompt synchronously");
    // Offscreen has no native transitions, so it exercises the transparent fallback.
    if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
        require(opacityAtHide == 0.0, "the prompt must be transparent before the native hide");
}

void scrollingInterfacePromptChoices(const QString& devicePath) {
    using namespace snow_shot::storage;
    auto& storage = ApplicationStorage::instance();
    const ScreenshotSettings settings;
    const QRect overlapping(20, 10, 760, 580);
    require(settings.captureUiInScrollingScreenshot() &&
                !settings.scrollingInterfacePromptAcknowledged(),
            "a new device enables interface capture and has no acknowledgment");

    if (!snow_shot::platform::supportsWindowCaptureExclusion()) {
        for (const bool captureInterface : {true, false}) {
            require(settings.setCaptureUiInScrollingScreenshot(captureInterface),
                    "seed the preference from another device");
            ScreenshotController controller;
            const auto sources = std::make_shared<ScrollingSources>();
            prepareScrollingSelection(controller, overlapping, sources);
            Access::commands(controller).startScrollingScreenshot();
            require(!scrollingPrompt(controller) &&
                        !settings.scrollingInterfacePromptAcknowledged() &&
                        settings.captureUiInScrollingScreenshot() == captureInterface,
                    "unsupported systems bypass the choice without modifying saved preferences");
            waitForScrollingFrame(controller);
            require(storage.configuration().setValue(
                        QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot"),
                        !captureInterface, ConfigurationWriteOrigin::Remote) &&
                        scrollingState(controller).value(QStringLiteral("ready")).toBool() &&
                        sources->selectionHistory().size() == 1,
                    "a synced exclusion preference must not restart unsupported capture");
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return;
    }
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
        prepareScrollingSelection(controller, overlapping, sources);
        Access::commands(controller).startScrollingScreenshot();
        const QPointer<adqt::widgets::AdModal> dialog(scrollingPrompt(controller));
        require(dialog && dialog->isOpen(), "display change starts with a pending choice");
        QGuiApplication::primaryScreen()->geometryChanged(QRect(0, 0, 600, 600));
        require((!dialog || !dialog->isOpen()) &&
                    !Access::toolbar(controller)->palette()->scrollingScreenshotMode() &&
                    !settings.scrollingInterfacePromptAcknowledged() &&
                    sources->selectionHistory().isEmpty(),
                "a display change cancels the prompt and restores the selection toolbar");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        Access::commands(controller).startScrollingScreenshot();
        require(scrollingPrompt(controller) && scrollingPrompt(controller)->isOpen(),
                "the editor accepts a fresh start after the display change");
        controller.mcpCancelCapture();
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
        clickScrollingPromptChoice(dialog->acceptButton());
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
                    !toolbar->palette()->canActivateScreenshotShortcut(
                        QStringLiteral("copy_to_clipboard")) &&
                    !scrollingState(controller).value(QStringLiteral("ready")).toBool(),
                "a synced change must update the checkbox and reset the live result");
        waitForScrollingFrame(controller);
        require(sources->selectionHistory().size() == 2 &&
                    toolbar->palette()->canActivateScreenshotShortcut(
                        QStringLiteral("copy_to_clipboard")),
                "the synced change must reopen the same capture once and restore Copy");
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
        clickScrollingPromptChoice(dialog->rejectButton());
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

void scrollingPreservesEditableRegions(QRect second) {
    ScreenshotController controller;
    const auto sources = std::make_shared<ScrollingSources>();
    const QRect first(80, 100, 120, 100);
    auto* overlay = prepareScrollingSelection(controller, first, sources);
    auto& selection = Access::selection(controller);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    selection.setSelectionRect(second);
    selection.commitRegionOperation();
    selection.setLayoutCompaction({true, 8});
    const auto original = selection.selectionRegion();
    const auto firstId = selection.regionAt(first.center());
    const auto secondId = selection.regionAt(second.center());
    const auto revision = selection.changeRevision();
    const auto editorState = controller.mcpState().value(QStringLiteral("selection"));
    const auto checkSelection = [&] {
        require(firstId && secondId && firstId != secondId && selection.multiRegionEditing() &&
                    selection.createdRegionCount() == 2 &&
                    selection.selectionRegion() == original &&
                    selection.regionAt(first.center()) == firstId &&
                    selection.regionAt(second.center()) == secondId &&
                    selection.changeRevision() == revision &&
                    controller.mcpState().value(QStringLiteral("selection")) == editorState,
                "scrolling must preserve both edit targets and the published editor selection");
    };

    auto& commands = Access::commands(controller);
    commands.startScrollingScreenshot();
    waitForScrollingFrame(controller);
    const auto bounds = first.united(second);
    require(scrollingViewport(controller) == bounds && overlay->screenshotSelection() == bounds &&
                sources->selectionHistory() == QList<QRect>{bounds},
            "the overlay and capture source must span the complete selection");
    checkSelection();
    auto& input = Access::overlayInput(controller);
    const QPointF edge(400, 180);
    require(!input.beginSelectionResizeAtCanvasPosition(edge) &&
                !input.duplicateLatestRegionAt(QPointF(560, 200)) &&
                !input.activateMoveEntireSelectionShortcut() && !input.cycleRegionType(false),
            "scrolling must decline selection gestures and shortcuts");
    input.finishSelectionResizeAtCanvasPosition(edge + QPointF(45, 0));
    commands.addScreenshotRegion();
    commands.subtractScreenshotRegion();
    commands.setScreenshotRegionType(int(ScreenshotRegionType::Freehand));
    commands.setSelectionBackgroundOpacityPercent(73);
    commands.setSelectionBackgroundBlurPercent(50);
    commands.setLayoutCompaction(false, 0);
    require(!input.selectionTransactionActive() && sources->selectionHistory().size() == 1 &&
                Access::interaction(controller).scrollingCapture(),
            "disabled edits must leave capture running without a restart");
    checkSelection();

    const auto toolbarPosition = Access::toolbar(controller)->contentPosition();
    moveScrollingViewport(controller, {40, 60});
    const auto moved = bounds.translated(0, 60);
    QElapsedTimer deadline;
    deadline.start();
    while (sources->selectionHistory().size() == 1 && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(scrollingViewport(controller) == moved && overlay->screenshotSelection() == moved &&
                Access::toolbar(controller)->contentPosition() != toolbarPosition &&
                sources->selectionHistory() == QList<QRect>{bounds, moved},
            "MCP moves the overlay, toolbar and capture source on the current axis");
    checkSelection();
    require(Access::toolbar(controller)
                ->palette()
                ->activateScreenshotShortcut(QStringLiteral("scrolling_screenshot")),
            "the scrolling shortcut must toggle the tool off");
    checkSelection();
    require(Access::interaction(controller).movingSelection() &&
                !scrollingState(controller).contains(QStringLiteral("viewport_bounds")),
            "the editor resumes without retaining the moved viewport");

    commands.startScrollingScreenshot();
    require(scrollingViewport(controller) == bounds, "a new stream starts at the editor bounds");
    commands.setCanvasTool(SnowCanvasTool::Shape);
    checkSelection();
    require(selection.duplicateLatestRegion(QPointF(560, 200), QRect(0, 0, 800, 600)) &&
                selection.createdRegionCount() == 3,
            "the restored latest region must remain available for duplication");

    commands.setMoveTool();
    commands.startScrollingScreenshot();
    controller.mcpCancelCapture();
    const QRect next(40, 30, 150, 100);
    prepareScrollingSelection(controller, next, sources);
    commands.startScrollingScreenshot();
    commands.setMoveTool();
    require(selection.resizable() && selection.pixelSelection() == next,
            "ending a capture must leave no scrolling state in the next session");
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
    const auto checkRestored = [&] {
        require(Access::interaction(controller).movingSelection() &&
                    selection.regionType() == ScreenshotRegionType::Freehand &&
                    selection.selectionRegion() == region && selection.changeRevision() == revision,
                "returning from scrolling must restore the custom path and editing mode");
    };
    auto& commands = Access::commands(controller);
    // There is no overlay to host a scrolling capture yet.
    commands.startScrollingScreenshot();
    require(selection.changeRevision() == revision, "rejected scrolling changed the selection");
    checkRestored();

    Access::presentSelection(controller);
    Access::setScrollingSource(controller, [](QRect rect) {
        return std::make_unique<FixtureScrollingSource>(rect.size());
    });
    commands.startScrollingScreenshot();
    require(scrollingViewport(controller) == bounds &&
                selection.regionType() == ScreenshotRegionType::Freehand &&
                selection.selectionRegion() == region && selection.changeRevision() == revision,
            "the freehand path remains intact behind the rectangular overlay");
    moveScrollingViewport(controller, {0, 55});
    require(scrollingViewport(controller) == bounds.translated(0, 55),
            "the freehand selection's viewport can move independently");
    bool stopped = false;
    controller.mcpCommand(
        QStringLiteral("snow_shot_screenshot_scrolling"),
        {{QStringLiteral("action"), QStringLiteral("stop")}},
        [&](const QJsonObject&, const QString& error) { stopped = error.isEmpty(); });
    require(stopped, "the scrolling stop command must complete");
    checkRestored();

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
    checkRestored();
}

void scrollingToolbarFollowsSelectionDrag(ScrollingMode mode, SecondDisplayCanvas second) {
    const bool horizontal = mode == ScrollingMode::Horizontal;
    constexpr int displayWidth = 1440;
    const QRect selection = horizontal ? QRect(930, 150, 175, 180) : QRect(80, 120, 350, 210);
    ScreenshotController controller;
    const auto sources = std::make_shared<ScrollingSources>();
    auto* overlay = prepareScrollingSelection(controller, selection, sources, second, displayWidth);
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
    require(scrollingViewport(controller) == selection,
            "a subpixel drag must round the displacement from the press");
    const QPointF within = pointer + QPoint(70, 65);
    send(QEvent::MouseMove, within);
    require(scrollingViewport(controller) ==
                selection.translated(horizontal ? QPoint(70, 0) : QPoint(0, 65)),
            "a diagonal drag must follow the mouse exactly on the active axis");
    checkHintAnchor(scrollingViewport(controller));
    require(toolbar->contentPosition() != originalPosition,
            "the toolbar must follow the first move");
    require(button->isDown() && sources->selectionHistory().size() == originalRequests,
            "the initial gesture must stay pressed and hold capture paused");
    const auto intermediatePosition = toolbar->contentPosition();
    const QPointF final = horizontal ? QPointF(1680.375, 150.375) : QPointF(500.375, 415.375);
    send(QEvent::MouseMove, final);
    const QRect moved = scrollingViewport(controller);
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
    const auto checkSelection = [&] {
        require(Access::selection(controller).pixelSelection() == selection &&
                    Access::selection(controller).changeRevision() == revision,
                "dragging a rectangular viewport must preserve the editor selection");
    };
    checkSelection();
    Access::commands(controller).setMoveTool();
    checkSelection();
}

#ifdef Q_OS_WIN
void screenClipStartupDefersMaintenance(QApplication& application, const QTemporaryDir& directory) {
    using snow_shot::app::ShellLaunchCoordinator;
    using snow_shot::app::mcp::ScreenshotMcpServer;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    QMap<QString, QJsonValue> isolated{{QStringLiteral("tray/enabled"), false},
                                       {QStringLiteral("tray/icon"), QStringLiteral("snow-dark")},
                                       {QStringLiteral("mcp/enabled"), true},
                                       {QStringLiteral("updates/mode"), QStringLiteral("manual")}};
    const auto snapshot = configuration.snapshot();
    for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("global_shortcuts/")) && it.value().isArray())
            isolated.insert(it.key(), QJsonArray{});
        if (it.key().startsWith(QStringLiteral("global_mouse/")) && it.value().isObject())
            isolated.insert(it.key(), QJsonObject{});
    }
    qputenv("SNOW_SHOT_MCP_DESCRIPTOR",
            directory.filePath(QStringLiteral("descriptor.json")).toUtf8());
    QLockFile endpointLock(directory.filePath(QStringLiteral("endpoint.lock")));
    require(endpointLock.tryLock(0) && configuration.setValues(isolated) &&
                snow_shot::storage::RecordingSettings().setOutputFormat(QStringLiteral("m4a")),
            "isolate desktop services and open audio controls without recording");
    snow_shot::presentation::LanguageManager::instance().initialize();
    snow_shot::presentation::styles::ThemeManager::instance().initialize(application);
    const auto drainStartup = [] {
        for (int i = 0; i < 12; ++i)
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    };
    const auto capture = ShellLaunchCoordinator::parse(
        snow_shot::app::screenClipArguments(snow_shot::app::CaptureLaunch::ScreenRecord));
    for (const bool forwarded : {false, true}) {
        const auto initial = forwarded ? ShellLaunchCoordinator::parse({}) : capture;
        snow_shot::app::ApplicationController app(application, initial);
        auto* tray = app.findChild<snow_shot::presentation::SystemTrayController*>();
        int deliveries = 0;
        int maintenance = 0;
        app.start({
            .startLaunchDelivery =
                [&] {
                    ++deliveries;
                    if (forwarded) {
                        // A request accepted during the startup update is delivered on an
                        // otherwise ordinary launch. Nested events must not overtake it.
                        drainStartup();
                        require(maintenance == 0, "pending launches precede maintenance");
                        app.handleLaunchRequest(capture);
                    }
                },
            .maintenance = [&] { ++maintenance; },
        });
        auto* controller = app.findChild<ScreenshotController*>();
        require(controller && tray && deliveries == 0 && maintenance == 0,
                "startup work is posted after initial dispatch");
        if (!forwarded)
            require(controller->recordingOpen() && tray->iconSelection() != u"snow-dark" &&
                        !app.findChild<ScreenshotMcpServer*>(),
                    "protocol launch opens the controls before tray configuration or MCP startup");
        drainStartup();
        require(deliveries == 1 && controller->recordingOpen() && !controller->captureIdle() &&
                    tray->iconSelection() == u"snow-dark" &&
                    app.findChild<ScreenshotMcpServer*>() && maintenance == 0,
                "desktop services run while maintenance waits for initial or forwarded capture");
        require(controller->automationRecordingController()->controlAutomation(
                    QStringLiteral("close"), {}, nullptr),
                "close the audio controls");
        drainStartup();
        require(maintenance == 1, "closing the first recorder resumes startup maintenance");
        app.start({.maintenance = [&] { ++maintenance; }});
        drainStartup();
        require(deliveries == 1 && maintenance == 1, "startup work is never repeated");
    }
}

void screenClipUsesExistingActions(QApplication& application) {
    using Action = ScreenshotController::CaptureAction;
    using Launches = snow_shot::app::ShellLaunchCoordinator;
    const snow_shot::storage::RecordingSettings settings;
    const auto previousFormat = settings.outputFormat();
    require(settings.setOutputFormat(QStringLiteral("gif")), "prepare GIF recording");
    snow_shot::app::ApplicationController app(application);
    app.restorePinnedWindows();
    auto* controller = app.findChild<ScreenshotController*>();
    require(controller, "initialize the real capture dispatcher");
    QList<Action> actions;
    QObject::connect(controller, &ScreenshotController::captureActivityChanged, controller,
                     [&](const QString& source, bool active) {
                         if (active && source == u"selection") {
                             actions.append(Access::pendingCaptureAction(*controller));
                             // Inspect the actual command without acquiring the desktop.
                             controller->setCaptureSuspended(true);
                         }
                     });
    const auto screenshot = Launches::parse(
        {QStringLiteral("--screenclip"),
         QStringLiteral("ms-screenclip://capture/image?window&enabledModes=RectangleRecord"
                        "&auto-save&redirect-uri=other://ignored")});
    const auto recording = Launches::parse(
        snow_shot::app::screenClipArguments(snow_shot::app::CaptureLaunch::ScreenRecord));
    int completions = 0;
    const auto done = [&] { ++completions; };
    app.handleLaunchRequest(screenshot, done);
    require(actions == QList<Action>{Action::None} && completions == 1,
            "the ordinary screenshot command has no pending export or recording");
    app.handleLaunchRequest(recording, done);
    require(actions.size() == 1 && completions == 2,
            "suspended captures settle startup without starting another selection");
    controller->setCaptureSuspended(false);
    app.handleLaunchRequest(recording, done);
    require(actions == QList<Action>{Action::None, Action::StartVideo} && completions == 3 &&
                settings.outputFormat() == u"gif",
            "recording uses the existing region action and preserves the selected format");

    controller->setCaptureSuspended(false);
    require(settings.setOutputFormat(QStringLiteral("m4a")), "prepare audio-only controls");
    app.handleLaunchRequest(recording, done);
    require(controller->recordingOpen() && actions.size() == 2 && completions == 4,
            "the local audio preference opens the recorder without forcing a video selection");
    app.handleLaunchRequest(screenshot, done);
    require(actions.size() == 2 && completions == 5 && controller->recordingOpen(),
            "an active recorder cannot be interrupted by a shell launch");
    require(settings.setOutputFormat(previousFormat), "restore recording format");
}
#endif

void recordingHandoffPreservesEditableSelection() {
    for (const bool scrolling : {false, true}) {
        ScreenshotController controller;
        const auto sources = std::make_shared<ScrollingSources>();
        prepareScrollingSelection(controller, QRect(10, 10, 100, 90), sources);
        auto& selection = Access::selection(controller);
        selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
        selection.setSelectionRect(QRect(150, 100, 90, 80));
        selection.commitRegionOperation();
        selection.setRegionType(ScreenshotRegionType::Freehand);
        const auto revision = selection.changeRevision();
        const auto bounds = selection.pixelSelection();
        auto& commands = Access::commands(controller);
        if (scrolling) {
            commands.startScrollingScreenshot();
            moveScrollingViewport(controller, {30, 70});
        }
        require(scrollingState(controller).value(QStringLiteral("active")) == scrolling,
                "the recording handoff must start in the requested scrolling state");
        bool handedOff = false;
        QObject::connect(&controller, &ScreenshotController::captureActivityChanged, &controller,
                         [&](const QString& source, bool active) {
                             if (active && source == QStringLiteral("recording-transition"))
                                 handedOff =
                                     selection.multiRegionEditing() &&
                                     selection.createdRegionCount() == 2 &&
                                     selection.regionType() == ScreenshotRegionType::Freehand &&
                                     selection.changeRevision() == revision;
                         });
        commands.startScreenRecording();
        require(handedOff, "recording must preserve the selection through handoff");
        require(!controller.captureAvailable() && controller.blocksApplicationUpdate() &&
                    controller.blocksMemoryTrimming(),
                "a queued recording reserves the capture until the controls open");
        require(scrollingState(controller).value(QStringLiteral("active")) == false,
                "scrolling must stop before the deferred recording window opens");
        QCoreApplication::processEvents();
        const auto expected = scrolling ? bounds.translated(0, 70) : bounds;
        bool found = false;
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* area = qobject_cast<ScreenRecordingAreaWindow*>(widget))
                found |= area->recordingRegion() == expected;
        }
        require(found, "deferred recording must open at the visible capture bounds");
    }
}

void recordingFolderShortcut(QApplication& application, const QString& directory) {
    using Action = snow_shot::presentation::GlobalShortcutAction;
    const snow_shot::storage::RecordingSettings settings;
    RecordingFolderTestReceiver receiver;
    const auto previousFormat = settings.outputFormat();
    require(settings.setVideoSaveDirectory(directory) &&
                settings.setOutputFormat(QStringLiteral("m4a")),
            "configure an audio recording without capturing the desktop");
    snow_shot::app::ApplicationController app(application);
    auto* tray = app.findChild<snow_shot::presentation::SystemTrayController*>();
    require(tray, "the application owns the quick action dispatcher");
    const auto openFolder = [&] { tray->quickActionRequested(Action::OpenScreenRecordingFolder); };
    openFolder();
    require(receiver.directories == QStringList{directory} &&
                !app.findChild<ScreenshotController*>(),
            "the folder quick action works before capture services are initialized");
    receiver.directories.clear();

    app.restorePinnedWindows();
    auto* controller = app.findChild<ScreenshotController*>();
    require(controller, "the capture controller is initialized");
    openFolder();
    require(receiver.directories == QStringList{directory} &&
                !controller->findChild<ScreenRecordingController*>(),
            "opening the folder without a recorder must keep recording initialization lazy");
    receiver.directories.clear();

    tray->quickActionRequested(Action::ScreenRecord);
    auto* recorder = controller->findChild<ScreenRecordingController*>();
    require(recorder && recorder->isOpen(), "the recording action opens the audio controls");
    recorder->setFileManagerForTests(receiver.launcher());
    require(QDir(directory).mkpath(QStringLiteral("elsewhere")), "create a separate destination");
    QFile output(QDir(directory).filePath(QStringLiteral("elsewhere/chosen.m4a")));
    require(output.open(QIODevice::WriteOnly), "create the completed recording");
    output.close();
    recorder->completeRecordingForTests(output.fileName());
    openFolder();
    require(receiver.files == QStringList{output.fileName()} && receiver.directories.isEmpty(),
            "the global action reveals the current recording through the existing recorder");
    require(settings.setOutputFormat(previousFormat), "restore the recording format");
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
        controller.requestInteractiveCapture(ScreenshotController::InteractiveCapture::Recording);
        require(!controller.automationRecordingController()->isOpen() && checks == 0,
                "audio launch observes capture suspension without querying permissions");
        controller.setCaptureSuspended(false);
        if (copy)
            controller.startOrStopScreenRecordingAndCopy();
        else
            controller.requestInteractiveCapture(
                ScreenshotController::InteractiveCapture::Recording);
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
    controller.requestInteractiveCapture(ScreenshotController::InteractiveCapture::Recording);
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
                                 require(!controller.captureAvailable(),
                                         "history and action entry points both reserve admission");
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
    enum class Entry { Action, HistoryEdit, GlobalMouse, Mcp };
    for (const auto entry : {Entry::Action, Entry::HistoryEdit, Entry::GlobalMouse, Entry::Mcp}) {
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
        } else if (entry == Entry::HistoryEdit) {
            retiring->editHistoryRecord(QStringLiteral("retired-history-edit"));
            require(!controller, "a history edit must survive retirement by a blocker");
            continue;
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

snow_shot::storage::PinnedWindowRecord pinFixture(const QString& id, Qt::GlobalColor color) {
    snow_shot::storage::PinnedWindowRecord record;
    record.id = id;
    record.image = QImage(8, 8, QImage::Format_RGBA8888);
    record.image.fill(color);
    record.nativeGeometry = QRect(0, 0, 8, 8);
    record.canvasSourceRect = QRectF(record.nativeGeometry);
    record.contentCanvasRect = record.canvasSourceRect;
    record.surfaceCanvasRect = record.canvasSourceRect;
    record.initialWindowSize = record.image.size();
    return record;
}

ScreenshotPinnedWindow*
waitForRestoredPin(const QString& id, const ScreenshotController& controller, const auto& settled) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        if (auto* pin = fixturePin(id);
            pin && pin->isVisible() &&
            pin->automationState().value(QStringLiteral("ready")).toBool() && settled())
            return pin;
        QThread::msleep(1);
    }
    reportRestoreFailure(id, controller);
    return nullptr;
}

void groupSwitchRestoresPinsWithAudioControlsOpen() {
    using snow_shot::presentation::PinnedWindowGroupManager;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    auto& repository = storage.pinnedWindows();
    PinnedWindowGroupManager groups(&repository);
    const auto destination = groups.createGroup(QStringLiteral("Recording"));
    require(destination.has_value(), "create a second group for the saved pin");
    auto record = pinFixture(QStringLiteral("44444444-4444-4444-8444-444444444444"), Qt::red);
    record.groupId = *destination;
    require(repository.upsert(record).success && repository.flush().success,
            "persist a pin outside the current group");
    const snow_shot::storage::RecordingSettings settings;
    const auto previousFormat = settings.outputFormat();
    require(settings.setOutputFormat(QStringLiteral("m4a")), "select audio-only controls");
    {
        ScreenshotController controller(nullptr, &groups);
        QObject::connect(&groups, &PinnedWindowGroupManager::restoreActiveGroupWindowsRequested,
                         &controller, &ScreenshotController::restoreActivePinnedGroupWindows);
        controller.requestInteractiveCapture(ScreenshotController::InteractiveCapture::Recording);
        require(controller.recordingOpen() && !controller.captureIdle(),
                "opening audio controls holds background work");
        controller.restorePinnedWindows();
        require(groups.setActiveGroup(*destination), "switch groups during recording");
        auto* restored = waitForRestoredPin(record.id, controller, [] { return true; });
        require(restored && controller.recordingOpen() && !controller.captureIdle(),
                "the selected group is visible without closing the recorder");
        requireFixturePixels(*restored, record.image);
        closeFixturePin(record.id);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(groups.deleteSpecifiedGroup(*destination) && settings.setOutputFormat(previousFormat),
            "remove the temporary group and restore recording preferences");
}

void delayedPresentationWaitsForSuspensionRestoration() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.configuration().setValue(
                QStringLiteral("pin_to_screen/automatic_text_recognition"), false),
            "disable recognition in the isolated restore fixture");
    const auto record =
        pinFixture(QStringLiteral("22222222-2222-4222-8222-222222222222"), Qt::blue);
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
        auto* restored = waitForRestoredPin(
            record.id, controller, [&] { return !controller.blocksApplicationUpdate(false); });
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
    const auto record =
        pinFixture(QStringLiteral("33333333-3333-4333-8333-333333333333"), Qt::green);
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

#ifdef Q_OS_WIN
    if (application.arguments().contains(QStringLiteral("--screen-clip-tests"))) {
        screenClipUsesExistingActions(application);
        screenClipStartupDefersMaintenance(application, temporary);
        return 0;
    }
#endif

    if (application.arguments().contains(QStringLiteral("--recording-shortcut-launch-tests"))) {
        recordingFolderShortcut(application, temporary.path());
        recordingHandoffPreservesEditableSelection();
        audioShortcutOpensWithoutCapturingTheDesktop();
        return 0;
    }

    if (application.arguments().contains(QStringLiteral("--scrolling-interface-tests"))) {
        scrollingInterfacePromptChoices(temporary.path());
        scrollingWaitsForUsableResult();
        scrollingPreservesEditableRegions(QRect(300, 200, 100, 90));
        // A contained target leaves a rectangular outline while retaining two editable regions.
        scrollingPreservesEditableRegions(QRect(90, 110, 30, 40));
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
    groupSwitchRestoresPinsWithAudioControlsOpen();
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
