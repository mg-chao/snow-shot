#include "snow_shot/presentation/capture/nativecapturefailure.h"
#include "screenshotscrollingpipeline.h"
#include "screenshotscrollingdiagnostics.h"
#include "snow_capture.h"

#include <QColorSpace>
#include <limits>

namespace snow_shot::capture_detail {
namespace {
class NativeScrollingSource final : public ScrollingFrameSource {
  public:
    explicit NativeScrollingSource(SnowCaptureStream* stream, quint64 generation)
        : m_stream(stream), m_generation(generation) {}
    ~NativeScrollingSource() override {
        stop();
        if (m_stream)
            snow_capture_stream_destroy(m_stream);
    }
    ScrollingSourceEvent receive(int timeoutMilliseconds) override {
        SnowCaptureStreamEvent event{};
        ScrollingSourceEvent result;
        if (snow_capture_stream_receive(m_stream, static_cast<std::uint32_t>(timeoutMilliseconds),
                                        &event) == 0) {
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure = lastCaptureFailure();
            return result;
        }
        switch (event.kind) {
        case SNOW_CAPTURE_STREAM_EVENT_FRAME: {
            SnowCaptureStreamFrameInfo info{};
            if (!event.frame || snow_capture_stream_frame_info(event.frame, &info) == 0 ||
                !info.rgba_bytes || info.width == 0 || info.height == 0 ||
                info.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max() / 4) ||
                info.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
                info.stride_bytes != info.width * 4 ||
                info.rgba_len < static_cast<std::size_t>(info.stride_bytes) * info.height) {
                if (event.frame)
                    snow_capture_stream_frame_release(event.frame);
                result.kind = ScrollingSourceEvent::Kind::Error;
                result.failure = QStringLiteral("capture stream returned an invalid frame");
                return result;
            }
            if (m_backend != info.backend_kind) {
                m_backend = info.backend_kind;
                logScrollingEvent("scrolling.backend_selected", m_generation,
                                  {{QStringLiteral("backend"), m_backend},
                                   {QStringLiteral("width"), static_cast<qint64>(info.width)},
                                   {QStringLiteral("height"), static_cast<qint64>(info.height)}});
            }
            result.kind = ScrollingSourceEvent::Kind::Frame;
            result.frame.duplicate = info.is_duplicate != 0;
            result.frame.image = QImage(
                info.rgba_bytes, static_cast<int>(info.width), static_cast<int>(info.height),
                static_cast<int>(info.stride_bytes), QImage::Format_RGBA8888,
                [](void* frame) {
                    snow_capture_stream_frame_release(static_cast<SnowCaptureStreamFrame*>(frame));
                },
                event.frame);
            result.frame.image.setColorSpace(QColorSpace::SRgb);
            break;
        }
#ifdef Q_OS_MACOS
        case SNOW_CAPTURE_STREAM_EVENT_RESOLUTION_CHANGED:
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure =
                QStringLiteral("display reconfiguration invalidated the scrolling viewport");
            break;
#endif
        case SNOW_CAPTURE_STREAM_EVENT_FRAMES_DROPPED:
            result.kind = ScrollingSourceEvent::Kind::Dropped;
            break;
        case SNOW_CAPTURE_STREAM_EVENT_ERROR:
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure = lastCaptureFailure();
            break;
        case SNOW_CAPTURE_STREAM_EVENT_ENDED:
            result.kind = ScrollingSourceEvent::Kind::Ended;
            break;
        default:
            break;
        }
        return result;
    }
    void setTargetFps(int fps) override {
        if (m_stream && fps != m_targetFps &&
            snow_capture_stream_set_target_fps(m_stream, static_cast<std::uint32_t>(fps)) != 0) {
            m_targetFps = fps;
        }
    }
    ScrollingSourceStats stats() const override {
        SnowCaptureStreamStats stats{};
        if (!m_stream || snow_capture_stream_stats(m_stream, &stats) == 0)
            return {};
        return {stats.capture_latency_ns, stats.buffer_fill, stats.frames_dropped};
    }
    void stop() override {
        if (m_stream)
            static_cast<void>(snow_capture_stream_stop(m_stream));
    }

  private:
    SnowCaptureStream* m_stream;
    int m_targetFps = 30;
    int m_backend = -1;
    quint64 m_generation;
};
} // namespace

ScrollingSourceFactory nativeScrollingSource(QRect selection, bool restoreOriginalColors,
                                             const QVector<std::uint32_t>& excludedWindowIds,
                                             quint64 generation) {
    return [selection, restoreOriginalColors, excludedWindowIds,
            generation]() -> ScrollingSourceOpen {
        if (selection.isEmpty())
            return CaptureFailure(QStringLiteral("empty scrolling capture selection"));
        SnowCaptureStreamConfig config{};
        config.version = SNOW_CAPTURE_STREAM_CONFIG_VERSION;
        config.struct_size = sizeof(config);
        config.x = selection.x();
        config.y = selection.y();
        config.width = static_cast<std::uint32_t>(selection.width());
        config.height = static_cast<std::uint32_t>(selection.height());
        config.target_fps = 30;
        config.min_fps = 1;
        config.buffer_depth = 3;
        config.max_consecutive_errors = 30;
        config.capture_retry_count = 1;
        config.wgc_update_mode = SNOW_CAPTURE_WGC_UPDATE_MODE_COMPLETE_ONLY;
        // Auto tries WGC first, then DXGI and GDI on eligible capture failures.
        config.capture_backend = SNOW_CAPTURE_BACKEND_AUTO;
        config.pixel_format = SNOW_CAPTURE_PIXEL_FORMAT_RGBA8;
        config.adaptive_fps = 1;
        config.include_cursor = 0;
        config.restore_original_colors = restoreOriginalColors ? 1 : 0;
        config.exclusions.windows = excludedWindowIds.constData();
        config.exclusions.window_count = static_cast<size_t>(excludedWindowIds.size());
        logScrollingEvent("scrolling.native_create", generation,
                          {{QStringLiteral("physical_selection"), scrollingRect(selection)},
                           {QStringLiteral("backend"), static_cast<int>(config.capture_backend)},
                           {QStringLiteral("mode"), static_cast<int>(config.wgc_update_mode)}});
        auto* stream = snow_capture_stream_create_region(&config);
        if (!stream)
            return lastCaptureFailure("could not initialize scrolling frame source");
        return std::make_unique<NativeScrollingSource>(stream, generation);
    };
}
} // namespace snow_shot::capture_detail
