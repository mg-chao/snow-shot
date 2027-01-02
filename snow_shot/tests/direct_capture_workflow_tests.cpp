#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/platform/screenshotwindownames.h"

#include <QCoreApplication>

#include <cstdlib>
#include <iostream>

using namespace snow_shot::presentation;

namespace {
struct WindowNameLookup {
    std::uintptr_t window = 0;
    QPointF point;
    snow_shot::storage::ScreenshotWindowNameFields fields;
    int calls = 0;
};
WindowNameLookup nameLookup;
} // namespace

namespace snow_shot::platform {
storage::ScreenshotExportContext
screenshotWindowNamesForWindow(std::uintptr_t window, storage::ScreenshotWindowNameFields fields) {
    nameLookup = {window, {}, fields, nameLookup.calls + 1};
    return {QStringLiteral("Focused App"), QStringLiteral("Focused Title")};
}

storage::ScreenshotExportContext
screenshotWindowNamesAtPoint(const QPointF& point, std::span<const std::uintptr_t>,
                             storage::ScreenshotWindowNameFields fields) {
    nameLookup = {0, point, fields, nameLookup.calls + 1};
    return {QStringLiteral("Monitor App"), QStringLiteral("Monitor Title")};
}
} // namespace snow_shot::platform

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

DirectCaptureFrame frame() {
    QImage image(7, 5, QImage::Format_RGB32);
    image.fill(qRgb(12, 34, 56));
    return {image, QRect(-1900, -200, 7, 5), QStringLiteral("target"), 1, {}};
}

struct Fixture {
    std::function<void(DirectCaptureFrame)> acquired;
    DirectCapturePorts::CopyCompletion copied;
    DirectCapturePorts::Completion recorded;
    QVector<DirectCaptureRequest> requests;
    QVector<DirectCaptureRequest> copyRequests;
    QStringList events;
    QImage output;
    bool acceptAcquire = true;
    bool acceptCopy = true;
    bool acceptHistory = true;
    bool stopOnCaptureRequested = false;
    bool stopOnReport = false;
    int completed = 0;
    DirectCaptureWorkflow workflow{DirectCapturePorts{
        [this](const DirectCaptureRequest& request, auto done) {
            requests.push_back(request);
            events << "acquire";
            acquired = std::move(done);
            return acceptAcquire;
        },
        [this](const auto& request, const auto& result, auto done) {
            events << "copy";
            copyRequests.push_back(request);
            output = result.image;
            copied = std::move(done);
            return acceptCopy;
        },
        [this](std::shared_ptr<const DirectCaptureHistory> history, auto done) {
            require(history && workflow.pendingHistory() == history.get(),
                    "history publication must use the confirmed copy's snapshot");
            events << "history";
            output = history->frame.image;
            recorded = std::move(done);
            return acceptHistory;
        },
        [this](const QString&, bool warning) {
            require(!workflow.pendingHistory(), "failed history must be gone before notification");
            events << (warning ? "warning" : "error");
            if (stopOnReport)
                workflow.shutdown();
        },
        [this]() {
            events << "shutter";
            if (stopOnCaptureRequested)
                workflow.shutdown();
        },
        [this]() { ++completed; },
    }};
};

void shutterPlaysImmediatelyForEveryRequest() {
    for (auto target : {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor,
                        DirectCaptureTarget::PreviousSelection}) {
        Fixture f;
        DirectCaptureRequest request;
        request.target = target;
        f.workflow.enqueue(request);
        require(f.events == QStringList({"shutter", "acquire"}),
                "shutter waited for image acquisition instead of acknowledging the request");
        f.workflow.enqueue(request);
        require(f.events == QStringList({"shutter", "acquire", "shutter"}),
                "queued capture delayed its shutter notification");
        f.acquired(frame());
        f.copied(true, {});
        QCoreApplication::processEvents();
        f.acquired({});
        require(f.events.count("shutter") == 2 && f.workflow.pendingCount() == 0,
                "capture completion or failure repeated the shutter notification");
        f.workflow.shutdown();
        f.workflow.enqueue(request);
        require(f.events.count("shutter") == 2, "stopped workflow played a shutter sound");
    }
}

void shutterPreferenceAppliesToEachRequest() {
    for (auto target : {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor,
                        DirectCaptureTarget::PreviousSelection}) {
        Fixture f;
        DirectCaptureRequest request;
        request.target = target;
        request.shutterSoundNotification = false;
        f.workflow.enqueue(request);
        f.workflow.enqueue(request);
        require(f.events == QStringList({"acquire"}),
                "disabled shutter notification played for an active or queued capture");
        request.shutterSoundNotification = true;
        f.workflow.enqueue(request);
        require(f.events == QStringList({"acquire", "shutter"}),
                "reenabling shutter notification did not affect the next request immediately");
        for (int i = 0; i < 3; ++i) {
            f.acquired(frame());
            f.copied(true, {});
            QCoreApplication::processEvents();
        }
        require(f.events.count("shutter") == 1 && f.events.count("copy") == 3 &&
                    f.workflow.pendingCount() == 0,
                "shutter preference changed capture output or repeated a queued notification");
    }
}

void blockingFirstFrameTimeoutFinishesSilently() {
    Fixture f;
    DirectCaptureRequest request;
    request.shutterSoundNotification = false;
    f.workflow.enqueue(request);
    f.workflow.enqueue(request);
    DirectCaptureFrame timedOut;
    timedOut.failure = QStringLiteral("capture timeout");
    timedOut.failure.kind = snow_shot::CaptureFailure::Kind::BlockingFirstFrameTimeout;
    f.acquired(timedOut);
    QCoreApplication::processEvents();
    require(f.events == QStringList({"acquire", "acquire"}) && f.completed == 1,
            "a blocking first-frame timeout must finish silently and advance the queue");
    timedOut.failure.kind = snow_shot::CaptureFailure::Kind::FirstFrameTimeout;
    f.acquired(timedOut);
    require(f.events.back() == "error" && f.completed == 2 && f.workflow.pendingCount() == 0,
            "ordinary timeout must use the usual capture failure path");
}

void outputsKeepRawPixelsAndProcessEveryRequest() {
    Fixture f;
    DirectCaptureRequest first;
    first.target = DirectCaptureTarget::FocusedWindow;
    first.window = 1234;
    first.afterCopy = [&](const auto& result) {
        require(result.image == frame().image, "follow-up tasks lost the captured pixels");
        f.events << "tasks";
    };
    first.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    first.copy.encoding.quality = 35;
    first.copy.encoding.compressionLevel = ScreenshotCompressionLevel::High;
    first.copy.filenameFormat = QStringLiteral("first");
    first.apiMode = capture::ScreenshotApiMode::Gdi;
    f.workflow.enqueue(first);
    DirectCaptureRequest second;
    require(second.copy.encoding.compressionLevel == ScreenshotCompressionLevel::Medium,
            "direct capture requests must default to medium file compression");
    second.monitorName = QStringLiteral("second-monitor");
    second.apiMode = capture::ScreenshotApiMode::Auto;
    f.workflow.enqueue(second);
    second.apiMode = capture::ScreenshotApiMode::Dxgi;
    require(f.requests.size() == 1 && f.requests.front().window == 1234 &&
                f.requests.front().apiMode == capture::ScreenshotApiMode::Gdi &&
                f.requests.front().screenshotType() ==
                    snow_shot::storage::ScreenshotType::FocusedWindow,
            "FIFO target snapshot lost");
    f.acquired(frame());
    require(f.output == frame().image, "capture pixels were styled or resampled");
    require(f.events.back() == "copy", "automatic saving delayed clipboard publication");
    require(!f.copyRequests.back().copy.includeFile,
            "auto save incorrectly selected file clipboard mode");
    f.copied(true, {});
    require(f.workflow.pendingCount() == 2, "next capture began before history completion");
    f.recorded({});
    QCoreApplication::processEvents();
    require(f.requests.size() == 2 && f.requests.back().monitorName == second.monitorName &&
                f.requests.back().apiMode == capture::ScreenshotApiMode::Auto &&
                f.requests.back().screenshotType() ==
                    snow_shot::storage::ScreenshotType::CurrentMonitor,
            "mixed direct captures were dropped or reordered");
    f.acquired(frame());
    f.copied(true, {});
    require(f.workflow.pendingCount() == 0 && f.completed == 2,
            "successful queue did not drain or release each export");
    require(f.events == QStringList({"shutter", "acquire", "shutter", "copy", "tasks", "history",
                                     "acquire", "copy"}),
            "output ordering changed");
}

void tasksRequireAConfirmedCopy() {
    for (const auto target :
         {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor,
          DirectCaptureTarget::PreviousSelection}) {
        for (int outcome = 0; outcome < 4; ++outcome) {
            Fixture f;
            DirectCaptureRequest request;
            request.target = target;
            request.afterCopy = [&](const auto&) { f.events << "tasks"; };
            request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
            f.acceptCopy = outcome != 0;
            f.workflow.enqueue(request);
            f.workflow.enqueue({});
            f.acquired(frame());
            require(!f.workflow.pendingHistory(), "an unconfirmed copy became a repeat target");
            const bool published = outcome == 3;
            if (f.acceptCopy)
                f.copied(published, outcome == 1 ? QStringLiteral("clipboard error") : QString{});
            require(bool(f.workflow.pendingHistory()) == published &&
                        f.events.count("tasks") == int(published) &&
                        f.events.count("history") == int(published),
                    "rejection, failure and supersession must skip post-copy work");
            if (published)
                f.recorded({});
            require(!f.workflow.pendingHistory(), "completed history remained pending");
            QCoreApplication::processEvents();
            require(f.requests.size() == 2, "post-copy work stalled the next capture");
        }
    }
}

void pendingHistoryFollowsTheConfirmedCopy() {
    using snow_shot::storage::CaptureHistoryMode;
    for (const auto mode : {CaptureHistoryMode::Disabled, CaptureHistoryMode::ResultsOnly,
                            CaptureHistoryMode::Full}) {
        Fixture f;
        DirectCaptureRequest request;
        request.historyMode = mode;
        QString pendingId;
        request.afterCopy = [&](const DirectCaptureFrame& copied) {
            const auto* history = f.workflow.pendingHistory();
            require(bool(history) == (mode != CaptureHistoryMode::Disabled),
                    "only copies with history enabled should be visible to follow-up tasks");
            if (history) {
                pendingId = history->id;
                require(!pendingId.isEmpty() &&
                            history->frame.sourceBounds() == copied.sourceBounds(),
                        "a post-copy task must see the confirmed capture's identity and area");
            }
        };
        f.workflow.enqueue(request);
        f.acquired(frame());
        f.copied(true, {});
        if (mode == CaptureHistoryMode::Disabled) {
            require(!f.workflow.pendingHistory() && !f.recorded, "disabled history leaked a copy");
            continue;
        }
        f.workflow.enqueue({});
        require(f.workflow.pendingHistory() && f.workflow.pendingHistory()->id == pendingId,
                "queueing another request must keep the confirmed copy until publication ends");
        f.workflow.shutdown();
        f.recorded({});
        require(!f.workflow.pendingHistory(), "shutdown retained the pending capture");
    }
}

void fileCopyHistoryFailureAndLateCallbacks() {
    Fixture f;
    DirectCaptureRequest request;
    request.copy.includeFile = true;
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    f.workflow.enqueue(request);
    auto oldAcquired = f.acquired;
    f.acquired(frame());
    require(f.copyRequests.back().copy.includeFile,
            "file copy must prepare its own temporary file without automatic saving");
    f.copied(true, {});
    auto oldRecorded = f.recorded;
    f.recorded(QStringLiteral("history failed"));
    oldRecorded({});
    oldAcquired(frame());
    require(f.workflow.pendingCount() == 0 && f.events.count("copy") == 1,
            "duplicate callbacks repeated output");
    f.workflow.enqueue({});
    auto late = f.acquired;
    f.workflow.shutdown();
    late(frame());
    f.workflow.enqueue({});
    require(f.workflow.pendingCount() == 0 && f.events.count("copy") == 1,
            "shutdown allowed late output");
}

void rejectedOperationsFinishAndDestroyedReceiversIgnoreResults() {
    for (int stage = 0; stage < 3; ++stage) {
        Fixture f;
        f.acceptAcquire = stage != 0;
        f.acceptCopy = stage != 1;
        f.acceptHistory = stage != 2;
        DirectCaptureRequest request;
        request.copy.includeFile = true;
        request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
        f.workflow.enqueue(request);
        if (stage > 0)
            f.acquired(frame());
        if (stage > 1)
            f.copied(true, {});
        require(f.workflow.pendingCount() == 0, "rejected operation left the request stuck");
    }
    std::function<void(DirectCaptureFrame)> late;
    {
        Fixture f;
        f.workflow.enqueue({});
        late = f.acquired;
    }
    late(frame());
}

void queuedRequestsRetainTargetsAndOutputSettings() {
    Fixture f;
    DirectCaptureRequest request;
    request.target = DirectCaptureTarget::FocusedWindow;
    request.window = 8765;
    request.requestedAt = QDateTime::fromMSecsSinceEpoch(123456).toUTC();
    request.copy.includeFile = true;
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    request.copy.format = ScreenshotImageFileFormat::Pdf;
    request.copy.encoding.quality = 42;
    request.copy.encoding.compressionLevel = ScreenshotCompressionLevel::High;
    request.copy.pdf.page = snow_shot::pdf::PageSettings{snow_shot::pdf::PaperSize::A4,
                                                         snow_shot::pdf::Orientation::Landscape};
    request.copy.filenameFormat = QStringLiteral("original-filename");
    f.workflow.enqueue({});
    for (int i = 0; i < 12; ++i) {
        request.window = static_cast<quintptr>(8765 + i);
        f.workflow.enqueue(request);
    }
    request = {};
    require(f.requests.size() == 1, "queued requests acquired pixels before reaching the head");
    f.acquired(frame());
    f.copied(true, {});
    for (int i = 0; i < 12; ++i) {
        QCoreApplication::processEvents();
        const auto& queued = f.requests.back();
        require(queued.target == DirectCaptureTarget::FocusedWindow &&
                    queued.window == static_cast<quintptr>(8765 + i) && queued.copy.includeFile &&
                    queued.historyMode == snow_shot::storage::CaptureHistoryMode::Full &&
                    queued.requestedAt.toMSecsSinceEpoch() == 123456 &&
                    queued.copy.format == ScreenshotImageFileFormat::Pdf &&
                    queued.copy.encoding.quality == 42 &&
                    queued.copy.encoding.compressionLevel == ScreenshotCompressionLevel::High &&
                    queued.copy.pdf.page ==
                        snow_shot::pdf::PageSettings{snow_shot::pdf::PaperSize::A4,
                                                     snow_shot::pdf::Orientation::Landscape} &&
                    queued.copy.filenameFormat == QStringLiteral("original-filename"),
                "queued target or settings changed after invocation");
        f.acquired(frame());
        f.copied(true, {});
        f.recorded({});
    }
    require(f.requests.size() == 13 && f.workflow.pendingCount() == 0,
            "burst requests were coalesced or dropped");
}

void windowNamesResolveAfterAcquisitionForTheQueuedTarget() {
    using namespace snow_shot::storage;
    Fixture f;
    DirectCaptureRequest withoutNames;
    withoutNames.monitorName = QStringLiteral("monitor");
    withoutNames.copy.filenameFormat = QStringLiteral("{YYYY}");
    f.workflow.enqueue(withoutNames);

    const QPointF cursor(-1800, -210);
    DirectCaptureRequest focused;
    focused.target = DirectCaptureTarget::FocusedWindow;
    focused.window = 1234;
    focused.copy.filenameFormat = QStringLiteral("{WN}");
    const QString folder = QStringLiteral("captures/{AN}");
    focused.exportDirectory = folder;
    f.workflow.enqueue(focused);

    DirectCaptureRequest monitor;
    monitor.monitorName = QStringLiteral("monitor");
    monitor.monitorCursor = cursor;
    monitor.copy.filenameFormat = QStringLiteral("{AN}_{WN}");
    f.workflow.enqueue(monitor);

    focused.window = 4321;
    focused.copy.filenameFormat = QStringLiteral("{YYYY}");
    monitor.monitorCursor = QPointF(100, 200);
    require(nameLookup.calls == 0, "queuing a capture must not look up names before acquiring it");

    f.acquired(frame());
    require(nameLookup.calls == 0 &&
                f.copyRequests.back().exportContext == ScreenshotExportContext{},
            "templates without window variables must skip window lookup");
    f.copied(true, {});
    QCoreApplication::processEvents();
    require(nameLookup.calls == 0, "starting acquisition must not look up window names");
    f.acquired(frame());
    require(nameLookup.calls == 1 && nameLookup.window == 1234 &&
                nameLookup.fields == ScreenshotWindowNameFields{true, true},
            "focused export must look up its queued window and include directory variables");
    const auto& focusedOutput = f.copyRequests.back();
    require(expandScreenshotExportDirectory(folder, {}, focusedOutput.exportContext) ==
                    QStringLiteral("captures/Focused App") &&
                expandScreenshotExportVariables(focusedOutput.copy.filenameFormat, {},
                                                focusedOutput.exportContext) ==
                    QStringLiteral("Focused Title"),
            "queued focused exports must keep application and window names");
    f.copied(true, {});
    QCoreApplication::processEvents();
    require(nameLookup.calls == 1, "starting monitor acquisition must not look up window names");
    f.acquired(frame());
    require(nameLookup.calls == 2 && nameLookup.window == 0 && nameLookup.point == cursor &&
                nameLookup.fields == ScreenshotWindowNameFields{true, true},
            "monitor export must use the cursor position saved with the request");
    const auto& monitorOutput = f.copyRequests.back();
    require(expandScreenshotExportVariables(monitorOutput.copy.filenameFormat, {},
                                            monitorOutput.exportContext) ==
                QStringLiteral("Monitor App_Monitor Title"),
            "queued monitor exports must use names resolved before copying");
    f.copied(true, {});

    f.workflow.enqueue(monitor);
    f.acquired({});
    require(nameLookup.calls == 2 && f.copyRequests.size() == 3,
            "failed capture must skip export naming and clipboard output");

    DirectCaptureRequest repeat;
    repeat.target = DirectCaptureTarget::PreviousSelection;
    repeat.copy.filenameFormat = QStringLiteral("{WN}");
    repeat.previousSelection.emplace().selection = QRect(-90, 10, 40, 30);
    f.workflow.enqueue(repeat);
    repeat.previousSelection.reset();
    repeat.window = 123;
    f.workflow.enqueue(repeat);
    f.acquired(frame());
    require(nameLookup.calls == 3 && nameLookup.point == QPointF(-70, 25),
            "repeat export names must use the saved area center");
    f.copied(true, {});
    QCoreApplication::processEvents();
    f.acquired(frame());
    require(nameLookup.calls == 4 && nameLookup.window == 123,
            "the fallback must name the window selected when repeat was invoked");
    f.copied(true, {});
}

void shutdownDuringNotificationsStopsOutputs() {
    {
        Fixture f;
        f.stopOnCaptureRequested = true;
        f.workflow.enqueue({});
        require(f.workflow.pendingCount() == 0 && f.events == QStringList({"shutter"}),
                "request notification shutdown allowed acquisition or output");
    }
    for (int stage = 0; stage < 3; ++stage) {
        Fixture f;
        f.stopOnReport = true;
        DirectCaptureRequest request;
        request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
        f.workflow.enqueue(request);
        f.workflow.enqueue({});
        if (stage == 0)
            f.acquired({});
        else {
            f.acquired(frame());
            f.copied(stage != 1, stage == 1 ? QStringLiteral("copy failed") : QString());
            if (stage == 2)
                f.recorded(QStringLiteral("history failed"));
        }
        QCoreApplication::processEvents();
        require(f.workflow.pendingCount() == 0 && f.requests.size() == 1 &&
                    (stage != 1 || !f.events.contains("save")),
                "error notification shutdown allowed further output or acquisition");
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    blockingFirstFrameTimeoutFinishesSilently();
    shutterPlaysImmediatelyForEveryRequest();
    shutterPreferenceAppliesToEachRequest();
    outputsKeepRawPixelsAndProcessEveryRequest();
    tasksRequireAConfirmedCopy();
    pendingHistoryFollowsTheConfirmedCopy();
    fileCopyHistoryFailureAndLateCallbacks();
    rejectedOperationsFinishAndDestroyedReceiversIgnoreResults();
    queuedRequestsRetainTargetsAndOutputSettings();
    windowNamesResolveAfterAcquisitionForTheQueuedTarget();
    shutdownDuringNotificationsStopsOutputs();
    return 0;
}
