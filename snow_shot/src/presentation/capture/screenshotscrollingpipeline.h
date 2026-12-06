#pragma once

#include "snow_shot/capturefailure.h"
#include "adaptivescrollingcapturecadence.h"
#include "screenshotscrollingperfinstrumentation.h"
#include "snow_shot/presentation/screenshotscrollingsnapshot.h"
#include "snow_shot/presentation/screenshotscrollingtypes.h"

#include <QImage>
#include <QObject>
#include <QRect>
#include <QString>

#include <chrono>
#include <functional>
#include <variant>
#include <memory>
#include <optional>
#include <QVector>
#include <cstdint>

namespace snow_shot::capture_detail {
using ScrollClock = std::chrono::steady_clock;

struct ScrollingSourceFrame {
    QImage image;
    bool duplicate = false;
    scrolling_perf::FrameTrace trace;
};

struct ScrollingSourceEvent {
    enum class Kind { Frame, Timeout, Dropped, Error, Ended };
    Kind kind = Kind::Timeout;
    ScrollingSourceFrame frame;
    CaptureFailure failure;
};

struct ScrollingSourceStats {
    std::uint64_t captureLatencyNs = 0;
    std::uint32_t bufferedFrames = 0;
    std::uint64_t droppedFrames = 0;
};

// receive() runs on the consumer thread; control/statistics methods run on the
// producer's Qt thread. stop() must wake a blocked receive().
class ScrollingFrameSource {
  public:
    virtual ~ScrollingFrameSource() = default;
    virtual ScrollingSourceEvent receive(int timeoutMilliseconds) = 0;
    virtual void setTargetFps(int fps) = 0;
    [[nodiscard]] virtual ScrollingSourceStats stats() const = 0;
    virtual void stop() = 0;
};

using ScrollingSourceOpen = std::variant<std::unique_ptr<ScrollingFrameSource>, CaptureFailure>;
using ScrollingSourceFactory = std::function<ScrollingSourceOpen()>;
[[nodiscard]] ScrollingSourceFactory
nativeScrollingSource(QRect physicalSelection, bool restoreOriginalColors,
                      const QVector<std::uint32_t>& excludedWindowIds, quint64 generation = 0);

struct ScrollingPipelineFrame {
    quint64 generation = 0;
    ScrollClock::duration processingDuration{};
    bool changed = false;
    bool fatalError = false;
    CaptureFailure::Kind failureKind = CaptureFailure::Kind::Other;
    int event = -1;
    ScreenshotScrollingStitchChange change = ScreenshotScrollingStitchChange::Replaced;
    int addedRows = 0;
    QImage previewImage;
    QSize sourceSize;
    int replacedPreviewRows = 0;
    bool previewReplaced = false;
    scrolling_perf::FrameTrace trace;
};

class ScreenshotScrollingPipeline final : public QObject {
  public:
    using FrameCallback = std::function<void(ScrollingPipelineFrame)>;
    using ErrorCallback = std::function<void(quint64, CaptureFailure)>;
    using SnapshotCallback = std::function<void(ScreenshotScrollingSnapshot)>;
    using ViewportPreviewCallback = std::function<void(QImage)>;

    ScreenshotScrollingPipeline(FrameCallback frameCallback, ErrorCallback errorCallback,
                                QObject* parent = nullptr,
                                std::optional<std::uint64_t> maxOutputPixels = std::nullopt);
    ~ScreenshotScrollingPipeline() override;
    // Terminal, nonblocking teardown. Native source shutdown and accepted snapshot jobs finish
    // off the caller's thread; completion is then queued to receiver. Destroying the pipeline
    // also tears it down asynchronously, but does not cancel an accepted completion.
    void shutdown(QObject* receiver, std::function<void()> completed);
    // Terminal application teardown joins all submitted cleanup threads without dispatching
    // GUI events. Owners must be destroyed first, while services used by capture remain alive.
    static void waitForShutdowns();
    void begin(quint64 generation, QSize viewport, ScreenshotScrollingRecognitionMode mode,
               ScrollingSourceFactory source, AdaptiveScrollingCaptureCadence::Config cadence = {});
    void reset(quint64 generation);
    // Acknowledgment follows native source shutdown and all committed stitch-result deliveries.
    // A later control operation cancels the acknowledgment.
    void pause(quint64 generation, std::function<void()> acknowledged = {});
    void resume(quint64 generation, QSize viewport, ScrollingSourceFactory source,
                AdaptiveScrollingCaptureCadence::Config cadence = {});
    [[nodiscard]] bool idle() const;
    void finishInput(std::function<void()> callback);
    [[nodiscard]] bool requestSnapshot(int top, int bottom, QObject* receiver,
                                       SnapshotCallback callback);
    // Extracts the requested stitching-axis range on the worker thread, padding beyond the result
    // with black. Invalid ranges or a later control operation yield a null image;
    // destruction cancels delivery.
    [[nodiscard]] bool requestViewportPreview(int start, int end, QObject* receiver,
                                              ViewportPreviewCallback callback);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace snow_shot::capture_detail
