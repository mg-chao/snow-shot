#include "imagesplit_smart_reference.h"
#include "presentation/capture/screenshotscrollingpipeline.h"
#include "snow_shot/platform/screenshotnative.h"
#include "snow_shot/platform/windowcaptureexclusion.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotoverlaycoordinator.h"
#include "snow_shot/presentation/screenshotoverlayeventsink.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotscrollingcapturecontroller.h"
#include "snow_shot/presentation/imagesplitwindow.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "widgets/checkbox.h"
#include "widgets/modal.h"

#include <QApplication>
#include <QColorSpace>
#include <QElapsedTimer>
#include <QHash>
#include <QMouseEvent>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <mutex>
#include <utility>

namespace snow_shot::platform {
bool snowTestSetWindowExcludedFromCapture(QWidget* window, bool excluded);
std::optional<std::uint32_t> snowTestCaptureWindowId(QWidget* window);
#ifdef Q_OS_MACOS
bool snowTestScrollPermission();
ScrollInputResult snowTestSendScreenshotScroll(const QRect&, const QPoint&);
#else
namespace windows {
ScrollInputResult snowTestSendScrollingWheelStep(const QRect&, const QPoint&);
bool snowTestFlushWindowComposition();
} // namespace windows
#endif
} // namespace snow_shot::platform

namespace {
using namespace snow_shot::capture_detail;
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
template <class Predicate>
void until(Predicate ready, const char* message = "scrolling capture did not complete in time") {
    QElapsedTimer deadline;
    deadline.start();
    while (!ready() && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(ready(), message);
}

struct SourceState {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<QImage> frames;
    bool stopped = false;
    bool holdStop = false;
    void push(const QImage& image) {
        std::lock_guard lock(mutex);
        frames.push_back(image);
        changed.notify_all();
    }
    void holdRetirement(bool held) {
        std::lock_guard lock(mutex);
        holdStop = held;
        changed.notify_all();
    }
    bool stopEntered() {
        std::lock_guard lock(mutex);
        return stopped;
    }
};
std::atomic<int> liveSources = 0;
std::mutex exclusionMutex;
QHash<std::uint32_t, int> excludedSourceCounts;
QHash<QWidget*, std::uint32_t> nativeWindowIds;
std::uint32_t nextNativeWindowId = 11;
class ManualSource final : public ScrollingFrameSource {
  public:
    ManualSource(std::shared_ptr<SourceState> state, QVector<std::uint32_t> excludedIds)
        : m_state(std::move(state)), m_excludedIds(std::move(excludedIds)) {
        const std::lock_guard lock(exclusionMutex);
        for (const auto id : m_excludedIds)
            ++excludedSourceCounts[id];
        ++liveSources;
    }
    ~ManualSource() override {
        const std::lock_guard lock(exclusionMutex);
        for (const auto id : m_excludedIds)
            --excludedSourceCounts[id];
        --liveSources;
    }
    ScrollingSourceEvent receive(int timeout) override {
        std::unique_lock lock(m_state->mutex);
        m_state->changed.wait_for(lock, std::chrono::milliseconds(timeout),
                                  [this] { return m_state->stopped || !m_state->frames.empty(); });
        ScrollingSourceEvent event;
        if (!m_state->frames.empty()) {
            event.kind = ScrollingSourceEvent::Kind::Frame;
            event.frame.image = std::move(m_state->frames.front());
            m_state->frames.pop_front();
        }
        return event;
    }
    void setTargetFps(int) override {}
    ScrollingSourceStats stats() const override {
        return {};
    }
    void stop() override {
        std::unique_lock lock(m_state->mutex);
        m_state->stopped = true;
        m_state->changed.notify_all();
        m_state->changed.wait(lock, [this] { return !m_state->holdStop; });
    }

  private:
    std::shared_ptr<SourceState> m_state;
    QVector<std::uint32_t> m_excludedIds;
};
struct CaptureRequest {
    QRect selection;
    QVector<std::uint32_t> excludedIds;
    quint64 generation;
    std::shared_ptr<SourceState> source;
};
QVector<CaptureRequest> requests;
QVector<QWidget*> excludedWindows;

class OverlayEvents final : public ScreenshotOverlayEventSink {
  public:
    bool shouldHandleOverlayMouseEvent(const ScreenshotOverlayWindow*, const QPointF&,
                                       bool) const override {
        return false;
    }
    void handleOverlayMousePress(ScreenshotOverlayWindow*, const QPointF&) override {}
    void handleOverlayMouseMove(ScreenshotOverlayWindow*, const QPointF&) override {}
    void handleOverlayMouseRelease(ScreenshotOverlayWindow*, const QPointF&) override {}
    ScreenshotOverlayRightClickResult handleOverlayRightClick(ScreenshotOverlayWindow*,
                                                              const QPointF&) override {
        return ScreenshotOverlayRightClickResult::Ignored;
    }
    bool handleOverlayWheel(ScreenshotOverlayWindow*, const QWheelEvent&) override {
        return false;
    }
    bool shouldBlockUnhandledOverlayKeyInput() const override {
        return false;
    }
    void raiseToolbarForCanvasInteraction() override {}
};
class ToolbarCommands final : public ScreenshotToolbarCommandSink,
                              public ScreenshotSelectionToolbarCommandSink {
  public:
    void setMoveTool() override {}
    void setCanvasTool(SnowCanvasTool) override {}
    void setWatermarkConfigFromToolbar(const SnowCanvasWatermarkConfig&) override {}
    void previewWatermarkFromToolbar(const SnowCanvasWatermarkConfig&) override {}
    void setFilterStyleFromToolbar(const SnowCanvasFilterStyle&, quint32) override {}
    void setOcrTool() override {}
    void startScrollingScreenshot() override {}
    void pinSelectionToScreen() override {}
    void cancelCapture() override {}
    void copySelectionToClipboard() override {}
    void startScreenRecording() override {}
    void setShapeStyleFromToolbar(const SnowCanvasShapeStyle&, quint32,
                                  SnowCanvasShapeKind) override {}
    void setTextStyleFromToolbar(const SnowCanvasTextStyle&, quint32) override {}
    void setSequenceNumberStyleFromToolbar(const SnowCanvasSerialNumberStyle&) override {}
    void decrementSelectedSequenceNumbers() override {}
    void incrementSelectedSequenceNumbers() override {}
    void createTextForSelectedSequenceNumber() override {}
    void repositionToolbarForContentChange() override {}
    void hideColorPickersForScreenshotUi() override {}
    void toggleSelectionAspectRatioLockFromToolbar() override {}
    void setSelectionAspectRatioPresetFromToolbar(ScreenshotSelectionAspectRatioPreset) override {}
    void openSelectionResizeModalFromToolbar() override {}
    void adjustSelectionFromToolbar(int, int, int, int) override {}
    void adjustSelectionEffectsFromWheel(int, int) override {}
    void setSelectionCornerRadiusFromToolbar(int) override {}
    void setSelectionEffectWidthFromToolbar(int) override {}
    void setSelectionToolbarHovered(bool) override {}
};

ScreenshotScrollingSnapshot snapshot(ScreenshotScrollingCaptureController& capture) {
    ScreenshotScrollingSnapshot result;
    bool completed = false;
    require(capture.requestTrimmedSnapshot([&](ScreenshotScrollingSnapshot value) {
        result = std::move(value);
        completed = true;
    }),
            "scrolling result must support export");
    until([&] { return completed; });
    require(result.isValid(), "scrolling snapshot must be valid");
    return result;
}

void destructionKeepsControllerAvailableToStateObservers() {
    OverlayEvents events;
    SnowCanvasRuntime runtime;
    snow_shot::presentation::WindowShortcutManager shortcuts;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotOverlayCoordinator coordinator(events, runtime, shortcuts);
    auto capture = std::make_unique<ScreenshotScrollingCaptureController>(
        ScreenshotScrollingCaptureControllerContext{displays, geometry, coordinator});
    QObject observer;
    int notifications = 0;
    auto* retiring = capture.get();
    QObject::connect(retiring, &ScreenshotScrollingCaptureController::stateChanged, &observer, [&] {
        require(!retiring->active() && retiring->canvasSelection().isEmpty(),
                "final scrolling state observers must be able to inspect the retired session");
        ++notifications;
    });
    capture.reset();
    require(notifications == 1, "scrolling destruction must publish its final state once");
}

void firstOverlapUsesVisiblePanelsAndRenderedThumbnail() {
    OverlayEvents events;
    SnowCanvasRuntime runtime;
    snow_shot::presentation::WindowShortcutManager shortcuts;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(events, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(0, 0, 800, 700));
    overlay.show();
    CapturedDisplayModel display;
    display.logicalRect = overlay.captureGeometry();
    display.physicalRect = display.logicalRect;
    display.active = true;
    display.geometryResolved = true;
    display.image = QImage(display.physicalRect.size(), QImage::Format_RGB32);
    display.image.fill(Qt::white);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ToolbarCommands commands;
    ScreenshotOverlayCoordinator coordinator(events, runtime, shortcuts);
    coordinator.setToolbarCommandSinks(commands, commands);
    coordinator.attachToolbarToOverlay(&overlay);
    ScreenshotScrollingCaptureController capture({displays, geometry, coordinator});

    using Mode = ScreenshotScrollingRecognitionMode;
    require(!capture.initialUiOverlapsSelection(QRect(60, 60, 120, 90), Mode::Vertical),
            "space beside the selection must keep the thumbnail clear");
    for (const auto mode : {Mode::Vertical, Mode::Horizontal}) {
        const QRect selection =
            mode == Mode::Vertical ? QRect(400, 100, 380, 200) : QRect(100, 400, 200, 296);
        // A selection flush against both sides on the thumbnail axis forces clamping.
        const QRect cramped = mode == Mode::Vertical ? selection.united(QRect(0, 100, 1, 1))
                                                     : selection.united(QRect(100, 0, 1, 1));
        const QRect planned =
            overlay.initialScrollingThumbnailGeometry(cramped, mode, cramped.size());
        require(capture.initialUiOverlapsSelection(cramped, mode),
                "the preflight must include the constrained first thumbnail before it exists");
        require(overlay.scrollingThumbnailWindow() == nullptr && !capture.active(),
                "preflight must read geometry without creating capture windows");
        overlay.beginScrollingThumbnail(cramped, mode, cramped.size());
        QImage preview(mode == Mode::Vertical ? QSize(128, 64) : QSize(64, 128),
                       QImage::Format_RGBA8888);
        preview.fill(Qt::blue);
        const int extent = mode == Mode::Vertical ? cramped.height() : cramped.width();
        overlay.updateScrollingThumbnail(
            {cramped.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, extent});
        require(overlay.scrollingThumbnailWindow()->geometry() == planned,
                "the predicted footprint must match the first rendered thumbnail");
        overlay.clearScrollingThumbnail();
    }

    auto* toolbar = coordinator.toolbar();
    toolbar->setScrollingScreenshotMode(true);
    coordinator.showToolbar();
    toolbar->resetPositionForSelection(QPoint(90, 290));
    auto* panel = toolbar->palette()->mainPanel();
    const QPoint edge = panel->mapToGlobal(QPoint(panel->width() / 2, 0));
    const QRect touching(edge.x(), edge.y() - 12, 32, 12);
    require(!capture.initialUiOverlapsSelection(touching, Mode::Vertical) &&
                capture.initialUiOverlapsSelection(touching.adjusted(0, 0, 0, 1), Mode::Vertical),
            "touching the toolbar edge must differ from capturing a row of toolbar pixels");
}

QImage scrollingTexture(const QSize& size) {
    QImage image(size, QImage::Format_RGBA8888);
    image.setColorSpace(QColorSpace::SRgb);
    image.fill(Qt::white);
    QPainter painter(&image);
    quint32 random = 1234567;
    for (int y = 0; y < image.height(); y += 7) {
        for (int x = 0; x < image.width(); x += 7) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            painter.fillRect(x, y, 5, 5, QColor::fromRgb(random | 0xff000000U));
        }
    }
    painter.end();
    return image;
}

void changedSettingsRecapture(ScreenshotScrollingRecognitionMode mode, bool autoScroll) {
    const bool supportsExclusion = snow_shot::platform::supportsWindowCaptureExclusion();
    using namespace snow_shot::storage;
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setCaptureUiInScrollingScreenshot(false), "seed excluded capture UI");
    requests.clear();
    OverlayEvents events;
    SnowCanvasRuntime runtime;
    snow_shot::presentation::WindowShortcutManager shortcuts;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(events, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(0, 0, 400, 300));
    overlay.show();
    CapturedDisplayModel display;
    display.logicalRect = overlay.captureGeometry();
    display.physicalRect = display.logicalRect;
    display.canvasRect = display.physicalRect;
    display.active = true;
    display.geometryResolved = true;
    display.image = QImage(display.physicalRect.size(), QImage::Format_RGB32);
    display.image.fill(Qt::red);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ToolbarCommands commands;
    ScreenshotOverlayCoordinator coordinator(events, runtime, shortcuts);
    coordinator.setToolbarCommandSinks(commands, commands);
    coordinator.attachToolbarToOverlay(&overlay);
    auto* toolbar = coordinator.toolbar();
    using FailureKind = snow_shot::CaptureFailure::Kind;
    FailureKind failureKind = FailureKind::None;
    constexpr int limitViewportExtent = 256;
    ScreenshotScrollingCaptureController capture({
        displays,
        geometry,
        coordinator,
        [] { return false; },
        [&] { return settings.captureUiInScrollingScreenshot(); },
        [&] { return settings.preciseScrollingCrop(); },
        [&](const snow_shot::CaptureFailure& failure) { failureKind = failure.kind; },
        [] { return true; },
        std::uint64_t{limitViewportExtent} * limitViewportExtent,
    });
    int restarts = 0;
    auto& configuration = ApplicationStorage::instance().configuration();
    QObject::connect(&configuration, &ConfigurationStore::valueChanged, &capture,
                     [&](const QString& key, const auto&) {
                         if (key ==
                                 QStringLiteral("screenshot/capture_ui_in_scrolling_screenshot") &&
                             capture.restart()) {
                             ++restarts;
                         }
                     });
    require(!capture.restart() && requests.isEmpty(), "inactive capture must not restart");
    const QRect selection(40, 30, 64, 64);
    require(capture.start(selection, mode), "start scrolling capture");
    require(overlay.mask().isEmpty(), "starting scrolling must leave the overlay unmasked");
    capture.setAutoScrollIntervalMs(kScreenshotScrollingAutoScrollIntervalMaximum);
    capture.setAutoScroll(autoScroll);
    toolbar->setScrollingScreenshotMode(true);
    toolbar->palette()->setScrollingRecognitionMode(mode);
    coordinator.showToolbar();
    auto* checkbox = toolbar->palette()->findChild<adqt::widgets::AdCheckbox*>(
        QStringLiteral("screenshotScrollingCaptureInterface"));
    QCoreApplication::processEvents();
    until([] { return liveSources == 1; });
    if (!supportsExclusion) {
        capture.refreshToolbarExclusion();
        require(!checkbox && requests.size() == 1 && requests.back().excludedIds.isEmpty() &&
                    excludedWindows.isEmpty() && !settings.captureUiInScrollingScreenshot(),
                "unsupported systems omit the checkbox and ignore the saved exclusion request");
        capture.stop(false);
        until([] { return liveSources == 0; });
        require(failureKind == FailureKind::None, "unsupported exclusion is not a capture failure");
        return;
    }
    require(checkbox && !checkbox->isChecked(),
            "the checkbox must load the persisted exclusion setting");
    require(requests.size() == 1 && !requests.back().excludedIds.isEmpty(),
            "initial capture must exclude the interface");
    const auto initialIds = requests.back().excludedIds;
    QImage frame(selection.size(), QImage::Format_RGBA8888);
    frame.fill(Qt::red);
    requests.back().source->push(frame);
    until([&] { return capture.state().value(QStringLiteral("ready")).toBool(); });
    require(capture.setTrimRange(8, 40), "seed a trimmed result before recapture");
    const auto previousSnapshot = snapshot(capture);
    const QSize trimmedSize =
        mode == ScreenshotScrollingRecognitionMode::Horizontal ? QSize(32, 64) : QSize(64, 32);
    const QImage trimmed = previousSnapshot.materialize();
    require(trimmed.size() == trimmedSize && trimmed.pixelColor(0, 0) == QColor(Qt::red),
            "initial export must use the same trim range and the original pixels");

    for (const bool captureInterface : {true, false}) {
        const auto previousGeneration = requests.back().generation;
        const auto retired = requests.back().source;
        retired->holdRetirement(true);
        const int previousRestarts = restarts;
        if (captureInterface)
            checkbox->click();
        else
            require(settings.setCaptureUiInScrollingScreenshot(false),
                    "change the shared setting externally");
        require(settings.captureUiInScrollingScreenshot() == captureInterface &&
                    checkbox->isChecked() == captureInterface && restarts == previousRestarts + 1,
                "a changed value must update the checkbox and restart immediately");
        require(settings.setCaptureUiInScrollingScreenshot(captureInterface) &&
                    restarts == previousRestarts + 1,
                "writing the same value must preserve the in-progress restart");
        until([&] { return retired->stopEntered(); });
        require(requests.back().generation == previousGeneration,
                "a source must wait for the previous exclusion lease to retire");
        require(overlay.mask().isEmpty(), "restarting scrolling must leave the overlay unmasked");
        require(capture.active() && capture.canvasSelection() == selection &&
                    capture.recognitionMode() == mode &&
                    capture.state().value(QStringLiteral("auto_scroll")).toBool() == autoScroll,
                "recapture must preserve selection, direction and auto-scroll");
        require(capture.trimmedSize().isEmpty() &&
                    !capture.state().value(QStringLiteral("ready")).toBool(),
                "recapture must discard the previous result and trim");
        retired->holdRetirement(false);
        until([&] { return requests.back().generation > previousGeneration && liveSources == 1; });
        require(requests.back().generation > previousGeneration &&
                    requests.back().selection == selection &&
                    requests.back().excludedIds ==
                        (captureInterface ? QVector<std::uint32_t>{} : initialIds),
                "recapture must create a fresh source with the new interface exclusion policy");
        // Retired workers retain sharing exclusions until native teardown completes.
        until(
            [&] {
                return captureInterface ? excludedWindows.isEmpty() : !excludedWindows.isEmpty();
            },
            "recapture must also reapply the native window sharing policy");
        frame.fill(captureInterface ? Qt::blue : Qt::green);
        requests.back().source->push(frame);
        until([&] { return capture.state().value(QStringLiteral("ready")).toBool(); });
        require(capture.trimmedSize() == selection.size() &&
                    snapshot(capture).materialize().pixelColor(0, 0) ==
                        QColor(captureInterface ? Qt::blue : Qt::green),
                "the new result must contain only recaptured pixels with a reset trim range");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    require(restarts == 2 && requests.size() == 3 &&
                previousSnapshot.materialize().pixelColor(0, 0) == QColor(Qt::red),
            "each changed setting must recapture once while detached snapshots remain valid");

    const auto retired = requests.back().source;
    retired->holdRetirement(true);
    checkbox->click();
    until([&] { return retired->stopEntered(); });
    checkbox->click();
    checkbox->click();
    const auto center = selection.center();
    require(capture.beginSelectionMove(mode, center),
            "selection movement can begin during retirement");
    require(capture.updateSelectionMove(center + QPoint(12, 15)), "move the paused selection");
    const QRect moved = capture.canvasSelection();
    retired->holdRetirement(false);
    ScreenshotScrollingPipeline::waitForShutdowns();
    QCoreApplication::processEvents();
    require(requests.size() == 3, "retiring a capture must respect a new selection pause");
    capture.endSelectionMove();
    until([] { return requests.size() == 4 && liveSources == 1; });
    require(restarts == 5 && requests.back().selection == moved &&
                requests.back().excludedIds.isEmpty() && excludedWindows.isEmpty(),
            "rapid toggles must open one source at the final selection with the latest setting");
    capture.stop(false);
    require(overlay.mask().isEmpty(), "stopping scrolling must leave the overlay unmasked");
    until([] { return liveSources == 0 && excludedWindows.isEmpty(); },
          "teardown must release capture sources and window exclusions");
    require(failureKind == FailureKind::None, "recapture must not fail");

    const QSize viewport(limitViewportExtent, limitViewportExtent);
    constexpr int step = 48;
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const QPoint shift = horizontal ? QPoint(step, 0) : QPoint(0, step);
    const QImage original = scrollingTexture(viewport + QSize(shift.x(), shift.y()));
    require(capture.start(QRect(moved.topLeft(), viewport), mode),
            "start capture for the output-limit error");
    until([] { return requests.size() == 5 && liveSources == 1; });
    const QPoint first = horizontal ? shift : QPoint();
    const QPoint second = horizontal ? QPoint() : shift;
    requests.back().source->push(original.copy(QRect(first, viewport)));
    until([&] { return capture.trimmedSize() == viewport; },
          "the initial frame must stitch at the exact pixel limit");
    requests.back().source->push(original.copy(QRect(second, viewport)));
    until([&] { return failureKind != FailureKind::None; },
          "stitching the next frame must exceed the pixel limit");
    require(!capture.active() && failureKind == FailureKind::OutputTooLarge,
            "the output limit must stop capture and keep its distinct failure kind");
    until([] { return liveSources == 0 && excludedWindows.isEmpty(); });
}

void preciseCropCrossesPointBasedDisplays(ScreenshotScrollingRecognitionMode mode) {
    requests.clear();
    OverlayEvents events;
    SnowCanvasRuntime runtime;
    snow_shot::presentation::WindowShortcutManager shortcuts;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(events, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(0, 0, 800, 700));
    overlay.show();
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const auto point = [horizontal](int axis, int cross) {
        return horizontal ? QPoint(axis, cross) : QPoint(cross, axis);
    };
    // macOS uses desktop points for both origins, but backing pixels for the frame sizes.
    ScreenshotDisplaySession displays;
    CapturedDisplayModel retina;
    retina.active = true;
    retina.canvasUsesPoints = true;
    retina.backingScale = 2;
    retina.capturedLogicalRect = overlay.captureGeometry();
    retina.physicalRect = QRect(QPoint(), retina.capturedLogicalRect.size() * 2);
    retina.image = QImage(retina.physicalRect.size(), QImage::Format_RGB32);
    retina.image.fill(Qt::red);
    displays.appendDisplay(retina, &overlay);
    const int seam =
        horizontal ? retina.capturedLogicalRect.width() : retina.capturedLogicalRect.height();
    CapturedDisplayModel neighbor;
    neighbor.active = true;
    neighbor.canvasUsesPoints = true;
    neighbor.capturedLogicalRect = QRect(point(seam, 0), QSize(800, 700));
    neighbor.physicalRect = neighbor.capturedLogicalRect;
    displays.appendDisplay(neighbor);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotOverlayCoordinator coordinator(events, runtime, shortcuts);
    ScreenshotScrollingCaptureController capture({displays, geometry, coordinator});
    require(capture.start(QRect(40, 30, 200, 200), mode), "start point-based scrolling capture");
    until([] { return liveSources == 1; });
    requests.back().source->push(scrollingTexture(QSize(400, 400)));
    until([&] { return capture.trimmedSize() == QSize(400, 400); });
    require(capture.setTrimRange(12, 400), "set the initial crop inside the first frame");
    auto* thumbnail = overlay.scrollingThumbnailWindow();
    require(thumbnail != nullptr, "point-based capture must show a thumbnail");
    QMouseEvent press(QEvent::MouseButtonPress, point(4, 64), point(seam - 2, 64), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, point(10, 64), point(seam + 4, 64),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &release);
    const auto trim = overlay.scrollingThumbnailTrim();
    capture.stop(false);
    until([] { return liveSources == 0 && excludedWindows.isEmpty(); });
    require(trim == ScreenshotScrollingTrimRange{20, 400},
            "two Retina points and four standard points must advance the crop by eight pixels");
}

void detachedScrollingResultLoadsIntoImageSplitter(ScreenshotScrollingRecognitionMode mode) {
    using namespace snow_shot::presentation;
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    requests.clear();
    OverlayEvents events;
    SnowCanvasRuntime runtime;
    WindowShortcutManager shortcuts;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(events, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(0, 0, 800, 700));
    overlay.show();
    CapturedDisplayModel display;
    display.logicalRect = overlay.captureGeometry();
    display.physicalRect = display.logicalRect;
    display.canvasRect = display.physicalRect;
    display.active = true;
    display.geometryResolved = true;
    display.image = QImage(display.physicalRect.size(), QImage::Format_RGB32);
    display.image.fill(Qt::red);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    const QPoint seam = horizontal ? QPoint(800, 0) : QPoint(0, 700);
    CapturedDisplayModel neighbor;
    neighbor.logicalRect = QRect(seam, QSize(400, 350));
    neighbor.physicalRect = QRect(seam, QSize(800, 700));
    neighbor.logicalToPhysicalScale = 2;
    neighbor.active = true;
    neighbor.geometryResolved = true;
    displays.appendDisplay(neighbor);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ToolbarCommands commands;
    ScreenshotOverlayCoordinator coordinator(events, runtime, shortcuts);
    coordinator.setToolbarCommandSinks(commands, commands);
    coordinator.attachToolbarToOverlay(&overlay);
    ScreenshotScrollingCaptureController capture(
        {displays, geometry, coordinator, [] { return false; }, [] { return false; },
         [] { return snow_shot::storage::ScreenshotSettings().preciseScrollingCrop(); },
         [](auto) { require(false, "split capture must not fail"); }});
    require(!capture.requestTrimmedSnapshot([](auto) {}),
            "inactive scrolling capture must not produce a split source");
    const QRect selection(40, 30, 400, 400);
    require(capture.start(selection, mode), "start scrolling image split fixture");
    require(!capture.requestTrimmedSnapshot([](auto) {}),
            "scrolling capture without a result must not produce a split source");
    capture.setAutoScrollIntervalMs(kScreenshotScrollingAutoScrollIntervalMaximum);
    capture.setAutoScroll(true);
    until([] { return liveSources == 1; });
    const QImage original = scrollingTexture(horizontal ? QSize(450, 400) : QSize(400, 450));
    const QPoint first = horizontal ? QPoint(50, 0) : QPoint();
    const QPoint second = horizontal ? QPoint() : QPoint(0, 50);
    requests.back().source->push(original.copy(QRect(first, selection.size())));
    until([&] { return capture.state().value(QStringLiteral("ready")).toBool(); });
    const auto revision = [&] {
        return capture.state().value(QStringLiteral("content_revision")).toInteger();
    };
    const auto initialRevision = revision();
    emit overlay.scrollingThumbnailTrimBoundaryMoved(ScreenshotScrollingTrimEdge::Head, 12);
    require(revision() == initialRevision + 1 &&
                overlay.scrollingThumbnailTrim() == ScreenshotScrollingTrimRange{12, 400},
            "a thumbnail trim must update the session and the displayed range");
    require(capture.setTrimRange(12, 388) &&
                overlay.scrollingThumbnailTrim() == ScreenshotScrollingTrimRange{12, 388},
            "a programmatic trim must update the same displayed range");
    const auto trimmedRevision = revision();
    require(capture.setTrimRange(12, 388) && revision() == trimmedRevision,
            "repeating an existing trim must not change the session revision");
    requests.back().source->push(original.copy(QRect(second, selection.size())));
    const ScreenshotScrollingTrimRange grown =
        horizontal ? ScreenshotScrollingTrimRange{0, 438} : ScreenshotScrollingTrimRange{12, 450};
    until([&] { return overlay.scrollingThumbnailTrim() == grown; },
          "the session must publish both the appended and prepended trim adjustments");
    require(capture.setTrimRange(12, 438), "trim the stitched image before splitting");
    // The thumbnail is 144 pixels long. Returning 25 source pixels into the canvas
    // uncovers eight preview pixels beside the previously highlighted 128-pixel window.
    auto* thumbnail = overlay.scrollingThumbnailWindow();
    require(thumbnail != nullptr, "the stitched capture must have a thumbnail");
    const auto brightness = [&] {
        QImage rendered(thumbnail->size(), QImage::Format_ARGB32_Premultiplied);
        thumbnail->render(&rendered);
        return qGray(rendered.pixel(horizontal ? QPoint(132, 32) : QPoint(32, 12)));
    };
    const auto beforeMove = revision();
    const int masked = brightness();
    requests.back().source->push(original.copy(QRect((first + second) / 2, selection.size())));
    until([&] { return brightness() > masked; },
          "a covered frame must move the highlight through the controller and overlay");
    require(revision() == beforeMove &&
                overlay.scrollingThumbnailTrim() == ScreenshotScrollingTrimRange{12, 438},
            "moving the viewport must preserve the export revision and trim");
    // The drag crosses from a 100% display to a 200% display. Two logical pixels on
    // the first and four on the second must remove exactly ten original pixels.
    const auto point = [horizontal](int axis) {
        return horizontal ? QPoint(axis, 64) : QPoint(64, axis);
    };
    QMouseEvent press(QEvent::MouseButtonPress, point(4), seam + point(-2), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, point(10), seam + point(4), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &release);
    require(overlay.scrollingThumbnailTrim() == ScreenshotScrollingTrimRange{22, 438},
            "precise crop must use the physical distance across displays");
    const QImage expected =
        original.copy(horizontal ? QRect(22, 0, 416, 400) : QRect(0, 22, 400, 416));
    ImageSplitWindow splitWindow;
    bool delivered = false;
    const auto createdUtc = QDateTime::currentDateTimeUtc();
    const auto initialDirection =
        capture.recognitionMode() == ScreenshotScrollingRecognitionMode::Vertical
            ? ImageSplitDirection::Horizontal
            : ImageSplitDirection::Vertical;
    require(capture.requestTrimmedSnapshot([&](ScreenshotScrollingSnapshot result) {
        require(!capture.active() && !capture.state().value(QStringLiteral("auto_scroll")).toBool(),
                "capture and auto-scroll must end before the result is imported");
        require(result.isValid(), "the accepted result must survive capture teardown");
        splitWindow.presentSource({ScreenshotExportSource::fromScrollingSnapshot(std::move(result)),
                                   {},
                                   createdUtc,
                                   {},
                                   expected.size(),
                                   initialDirection});
        delivered = true;
    }),
            "request the current scrolling image for splitting");
    capture.detachPendingResultRequest();
    coordinator.hideToolbar();
    overlay.hide();
    capture.stop(false);
    require(!capture.active() && !overlay.isVisible() && !splitWindow.modal()->isOpen(),
            "capture presentation must close before asynchronous import starts");
    until([&] { return delivered && !splitWindow.loading(); },
          "the image splitting window must finish loading the scrolling result");
    require(splitWindow.modal()->isOpen() && splitWindow.lastError().isEmpty() &&
                splitWindow.document()->image() == expected,
            "the splitting window must import the current stitched pixels and trim range");
    ImageSplitSettings smartSettings;
    smartSettings.direction =
        horizontal ? ImageSplitDirection::Vertical : ImageSplitDirection::Horizontal;
    const auto smartLayout = image_split_test::referenceSmart(expected, smartSettings);
    require(splitWindow.document()->settings().direction == smartSettings.direction &&
                splitWindow.document()->settings().type == ImageSplitType::Smart &&
                splitWindow.document()->layout().verticalLines == smartLayout.verticalLines &&
                splitWindow.document()->layout().horizontalLines == smartLayout.horizontalLines &&
                splitWindow.document()->layout().outputCount() == 2 &&
                !splitWindow.document()->canUndo(),
            "scrolling results initialize perpendicular Smart guides without an undo entry");
    splitWindow.shutdown();
    until([] { return liveSources == 0 && excludedWindows.isEmpty(); },
          "image splitting must release capture sources and window exclusions");
}
} // namespace

namespace snow_shot::capture_detail {
ScrollingSourceFactory nativeScrollingSource(QRect selection, bool,
                                             const QVector<std::uint32_t>& excludedIds,
                                             quint64 generation) {
    auto state = std::make_shared<SourceState>();
    requests.push_back({selection, excludedIds, generation, state});
    return [state, excludedIds] { return std::make_unique<ManualSource>(state, excludedIds); };
}
} // namespace snow_shot::capture_detail

namespace snow_shot::platform {
bool snowTestSetWindowExcludedFromCapture(QWidget* window, bool excluded) {
    require(supportsWindowCaptureExclusion(), "unsupported capture must skip all native calls");
    if (!excluded) {
        const std::lock_guard lock(exclusionMutex);
        require(
            excludedSourceCounts.value(nativeWindowIds.value(window)) == 0,
            "native sources excluding a window must stop before its sharing policy is restored");
    }
    if (excluded) {
        excludedWindows.push_back(window);
    } else {
        excludedWindows.removeAll(window);
    }
    return true;
}
std::optional<std::uint32_t> snowTestCaptureWindowId(QWidget* window) {
    auto id = nativeWindowIds.find(window);
    if (id == nativeWindowIds.end()) {
        id = nativeWindowIds.insert(window, nextNativeWindowId++);
        // A destroyed native window no longer has a sharing policy to restore.
        QObject::connect(window, &QObject::destroyed, [window] {
            excludedWindows.removeAll(window);
            nativeWindowIds.remove(window);
        });
    }
    return id.value();
}
#ifdef Q_OS_MACOS
bool snowTestScrollPermission() {
    return true;
}
ScrollInputResult snowTestSendScreenshotScroll(const QRect&, const QPoint&) {
    return {ScrollInputResult::Status::Posted, 0};
}
#else
namespace windows {
ScrollInputResult snowTestSendScrollingWheelStep(const QRect&, const QPoint&) {
    return {ScrollInputResult::Status::Posted, 0};
}
bool snowTestFlushWindowComposition() {
    return true;
}
} // namespace windows
#endif
} // namespace snow_shot::platform

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(temporary.isValid() &&
                storage.initialize({temporary.path(), temporary.path(), 60000}).success,
            "scrolling settings tests require isolated storage");
    if (app.arguments().contains(QStringLiteral("--image-split-only"))) {
        detachedScrollingResultLoadsIntoImageSplitter(ScreenshotScrollingRecognitionMode::Vertical);
        detachedScrollingResultLoadsIntoImageSplitter(
            ScreenshotScrollingRecognitionMode::Horizontal);
    } else {
        destructionKeepsControllerAvailableToStateObservers();
        firstOverlapUsesVisiblePanelsAndRenderedThumbnail();
        changedSettingsRecapture(ScreenshotScrollingRecognitionMode::Vertical, false);
        changedSettingsRecapture(ScreenshotScrollingRecognitionMode::Horizontal, true);
        preciseCropCrossesPointBasedDisplays(ScreenshotScrollingRecognitionMode::Vertical);
        preciseCropCrossesPointBasedDisplays(ScreenshotScrollingRecognitionMode::Horizontal);
    }
    storage.shutdown();
    return 0;
}
