#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_canvas_filter_render.h"
#include "snow_canvas_filter_simd.h"
#include "snow_canvas_render_diagnostics.h"

#include <QThread>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstdint>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif

namespace snow_canvas_filter_render {
namespace {

constexpr std::size_t kParallelPixelThreshold = 64u * 1024u;
constexpr std::size_t kTargetPixelsPerJob = 64u * 1024u;
constexpr double kEmbossStrengthScale = 10.0;
thread_local bool g_insideFilterWorker = false;

class FilterWorkerPool {
  public:
    struct Barrier {
        std::mutex mutex;
        std::condition_variable ready;
        int remaining = 0;
        // First kernel failure, guarded by mutex. Stored instead of unwinding
        // so the submitter can rethrow it after wait() completes.
        std::exception_ptr failure;
    };

    struct Task {
        void* context = nullptr;
        void (*invoke)(void*, int, int) = nullptr;
        int begin = 0;
        int end = 0;
        Barrier* barrier = nullptr;
    };

    explicit FilterWorkerPool(std::chrono::milliseconds expiry = std::chrono::seconds(2))
        : m_expiry(expiry) {
        const int ideal = QThread::idealThreadCount();
        m_workerLimit = static_cast<std::size_t>(
            std::clamp(ideal > 1 ? ideal - 1 : 1, 1, static_cast<int>(m_threads.size())));
    }

    ~FilterWorkerPool() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopping = true;
        }
        m_ready.notify_all();
        for (std::thread& thread : m_threads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
    }

    std::size_t workerCount() const {
        return m_workerLimit;
    }

    void submit(Task task) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_busyWorkers + m_tasks.size() >= m_liveWorkers && m_liveWorkers < m_workerLimit) {
                // Allocate a thread before publishing the job. If construction throws,
                // the caller still owns the unsubmitted job and its barrier slot.
                auto slot =
                    std::find_if(m_threads.begin(), m_threads.end(),
                                 [](const std::thread& thread) { return !thread.joinable(); });
                *slot = std::thread([this, slot] { workerLoop(*slot); });
                ++m_liveWorkers;
            }
            m_tasks.push_back(task);
        }
        m_ready.notify_one();
    }

    void wait(Barrier& barrier) {
        std::unique_lock<std::mutex> lock(barrier.mutex);
        barrier.ready.wait(lock, [&barrier] { return barrier.remaining == 0; });
    }

  private:
    void workerLoop(std::thread& self) {
        g_insideFilterWorker = true;
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            if (!m_ready.wait_for(lock, m_expiry,
                                  [this] { return m_stopping || !m_tasks.empty(); })) {
                // No pool state is accessed after unlocking on return. The slot is
                // reusable immediately and the system can reclaim the thread's stack.
                self.detach();
                --m_liveWorkers;
                return;
            }
            if (m_stopping && m_tasks.empty()) {
                return;
            }
            const Task task = m_tasks.front();
            m_tasks.pop_front();
            ++m_busyWorkers;
            lock.unlock();
            std::exception_ptr failure;
            try {
                task.invoke(task.context, task.begin, task.end);
            } catch (...) {
                // A kernel must never unwind through the pool loop: that would
                // terminate the worker and strand the barrier. Capture the
                // failure and hand it to the joining caller instead.
                failure = std::current_exception();
            }
            {
                std::lock_guard<std::mutex> barrierLock(task.barrier->mutex);
                if (failure && task.barrier->failure == nullptr) {
                    task.barrier->failure = failure;
                }
                --task.barrier->remaining;
                // wait() may return and destroy the stack barrier once this lock is released.
                // Finish every barrier access, including notification, before unlocking.
#ifdef SNOW_CANVAS_FILTER_TEST_BEFORE_NOTIFY
                SNOW_CANVAS_FILTER_TEST_BEFORE_NOTIFY();
#endif
                task.barrier->ready.notify_one();
            }
            lock.lock();
            --m_busyWorkers;
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::deque<Task> m_tasks;
    std::array<std::thread, 8> m_threads;
    const std::chrono::milliseconds m_expiry;
    std::size_t m_workerLimit;
    std::size_t m_liveWorkers = 0;
    std::size_t m_busyWorkers = 0;
    bool m_stopping = false;
};

// Every dispatch joins its jobs through wait() before returning. Short-lived
// idle workers keep consecutive filter frames warm without holding their
// stacks for the lifetime of the renderer.
FilterWorkerPool& workerPool() {
    static FilterWorkerPool pool;
    return pool;
}

template <typename Function>
std::size_t parallelRows(int rowCount, int width, bool singleThreaded, Function&& function) {
    const std::size_t pixels = static_cast<std::size_t>(std::max(0, rowCount)) *
                               static_cast<std::size_t>(std::max(0, width));
    if (rowCount <= 1 || singleThreaded || g_insideFilterWorker ||
        pixels <= kParallelPixelThreshold) {
        function(0, rowCount);
        return 0;
    }

    FilterWorkerPool& pool = workerPool();
    const int usefulJobs =
        static_cast<int>((pixels + kTargetPixelsPerJob - 1) / kTargetPixelsPerJob);
    const int jobCount =
        std::min<int>(rowCount, std::min(usefulJobs, static_cast<int>(pool.workerCount()) + 1));
    if (jobCount <= 1) {
        function(0, rowCount);
        return 0;
    }
    const int rowsPerJob = (rowCount + jobCount - 1) / jobCount;
    FilterWorkerPool::Barrier barrier;
    barrier.remaining = jobCount - 1;
    using FunctionType = std::remove_reference_t<Function>;
    const auto invoke = [](void* context, int begin, int end) {
        (*static_cast<FunctionType*>(context))(begin, end);
    };
    std::exception_ptr failure;
    int submitted = 0;
    for (int job = 0; job + 1 < jobCount; ++job) {
        const int begin = job * rowsPerJob;
        const int end = std::min(rowCount, begin + rowsPerJob);
        try {
            pool.submit(FilterWorkerPool::Task{&function, invoke, begin, end, &barrier});
            ++submitted;
        } catch (...) {
            if (failure == nullptr) {
                failure = std::current_exception();
            }
            break;
        }
    }
    if (submitted == jobCount - 1) {
        const int callerBegin = (jobCount - 1) * rowsPerJob;
        try {
            function(callerBegin, rowCount);
        } catch (...) {
            if (failure == nullptr) {
                failure = std::current_exception();
            }
        }
    } else {
        // Jobs that were never submitted will never reach the barrier; account
        // for them so the unconditional wait below cannot block forever.
        std::lock_guard<std::mutex> lock(barrier.mutex);
        barrier.remaining -= jobCount - 1 - submitted;
    }
    // Always join: submitted jobs still reference the stack barrier and the
    // caller's data, so returning without waiting would race the unwind.
    pool.wait(barrier);
    {
        std::lock_guard<std::mutex> lock(barrier.mutex);
        if (failure == nullptr) {
            failure = barrier.failure;
        }
    }
    if (failure != nullptr) {
        std::rethrow_exception(failure);
    }
    return static_cast<std::size_t>(jobCount - 1);
}

std::array<int, 3> gaussianBoxRadii(double sigma) {
    if (!(sigma > 0.0)) {
        return {0, 0, 0};
    }
    constexpr int passCount = 3;
    const double idealWidth = std::sqrt((12.0 * sigma * sigma / passCount) + 1.0);
    int lowerWidth = static_cast<int>(std::floor(idealWidth));
    if ((lowerWidth & 1) == 0) {
        --lowerWidth;
    }
    lowerWidth = qMax(1, lowerWidth);
    const int upperWidth = lowerWidth + 2;
    const double numerator = 12.0 * sigma * sigma - passCount * lowerWidth * lowerWidth -
                             4.0 * passCount * lowerWidth - 3.0 * passCount;
    const double denominator = -4.0 * lowerWidth - 4.0;
    const int lowerPasses = qBound(0, qRound(numerator / denominator), passCount);
    std::array<int, 3> radii{};
    for (int index = 0; index < passCount; ++index) {
        radii[static_cast<std::size_t>(index)] =
            ((index < lowerPasses) ? lowerWidth : upperWidth) / 2;
    }
    return radii;
}

struct BoxAverage {
    int count = 1;
    std::uint32_t reciprocal = 1u << 24;

    int operator()(int sum) const {
        return std::min(
            255,
            static_cast<int>((static_cast<std::uint64_t>(sum) * reciprocal + (1u << 23)) >> 24));
    }
};

BoxAverage boxAverage(int count) {
    if (count <= 1) {
        return {};
    }
    constexpr std::uint32_t scale = 1u << 24;
    return {count, static_cast<std::uint32_t>(
                       (static_cast<std::uint64_t>(scale) + static_cast<std::uint64_t>(count / 2)) /
                       static_cast<std::uint64_t>(count))};
}

inline QRgb averagePixel(int alpha, int red, int green, int blue, const BoxAverage& average) {
    return qRgba(average(red), average(green), average(blue), average(alpha));
}

struct MosaicGrid {
    int block = 1;
    int firstX = 0;
    int firstY = 0;
    int columnCount = 0;
    int rowCount = 0;
};

MosaicGrid mosaicGrid(const QSize& size, const Parameters& parameters) {
    MosaicGrid grid;
    grid.block = mosaicBlockPixels(parameters);
    const int originX = qRound(parameters.gridOriginInImage.x());
    const int originY = qRound(parameters.gridOriginInImage.y());
    grid.firstX =
        originX +
        static_cast<int>(std::floor(-originX / static_cast<double>(grid.block))) * grid.block;
    grid.firstY =
        originY +
        static_cast<int>(std::floor(-originY / static_cast<double>(grid.block))) * grid.block;
    grid.columnCount = (size.width() - grid.firstX + grid.block - 1) / grid.block;
    grid.rowCount = (size.height() - grid.firstY + grid.block - 1) / grid.block;
    return grid;
}

void collectMosaicSamples(const ConstImageView& source, const MosaicGrid& grid, int firstColumn,
                          int columnCount, int firstRow, int rowCount,
                          snow::memory::PixelArray<QRgb>& samples) {
    for (int localRow = 0; localRow < rowCount; ++localRow) {
        const int row = firstRow + localRow;
        const int sampleY =
            qBound(0, grid.firstY + row * grid.block + grid.block / 2, source.height - 1);
        const auto* sampleLine = reinterpret_cast<const QRgb*>(
            source.data + static_cast<qsizetype>(sampleY) * source.stride);
        for (int localColumn = 0; localColumn < columnCount; ++localColumn) {
            const int column = firstColumn + localColumn;
            const int sampleX =
                qBound(0, grid.firstX + column * grid.block + grid.block / 2, source.width - 1);
            samples[static_cast<std::size_t>(localRow) * static_cast<std::size_t>(columnCount) +
                    static_cast<std::size_t>(localColumn)] = sampleLine[sampleX];
        }
    }
}

inline QRgb blendPremultiplied(QRgb current, QRgb to, int mix) {
    const std::uint64_t inverse = static_cast<std::uint64_t>(255 - mix);
    const auto blendPair = [inverse, mix](std::uint32_t first, std::uint32_t second) {
        std::uint64_t value = static_cast<std::uint64_t>(first) * inverse +
                              static_cast<std::uint64_t>(second) * static_cast<std::uint64_t>(mix) +
                              0x007f007full;
        value += 0x00010001ull + ((value >> 8) & 0x00ff00ffull);
        return static_cast<std::uint32_t>((value >> 8) & 0x00ff00ffull);
    };
    const std::uint32_t redBlue = blendPair(current & 0x00ff00ffu, to & 0x00ff00ffu);
    const std::uint32_t alphaGreen =
        blendPair((current >> 8) & 0x00ff00ffu, (to >> 8) & 0x00ff00ffu);
    return redBlue | (alphaGreen << 8);
}

double normalizedStrength(double strength) {
    if (std::isnan(strength)) {
        strength = 1.0;
    } else if (!std::isfinite(strength)) {
        strength = strength < 0.0 ? 0.0 : 1.0;
    }
    return qBound(0.0, strength, 1.0);
}

int normalizedStrengthMix(double strength) {
    return qBound(0, qRound(normalizedStrength(strength) * 255.0), 255);
}

inline int combineCoverage(int first, int second) {
    return (first * second + 127) / 255;
}

inline QRgb transformedColor(QRgb pixel, std::uint32_t type) {
    const int alpha = qAlpha(pixel);
    if (type == 2) {
        const int luminance =
            qMin(alpha, (qRed(pixel) * 54 + qGreen(pixel) * 183 + qBlue(pixel) * 19 + 128) >> 8);
        return qRgba(luminance, luminance, luminance, alpha);
    }
    if (type == 3) {
        return qRgba(alpha - qRed(pixel), alpha - qGreen(pixel), alpha - qBlue(pixel), alpha);
    }
    return pixel;
}

// Resolve the intensity once per dispatch. Neutral brightness returns before detaching
// shared images; other values operate directly on the requested pixels with no scratch image.
bool brightnessRect(const QImage& source, QImage& destination, AlphaView mask,
                    const QPoint& maskOrigin, const QRect& pixels, double strength, int coverage,
                    RenderWorkspace* workspace, const ExecutionOptions& options) {
    const int scale = qRound(normalizedStrength(strength) * 131072.0);
    if (scale == 65536 || coverage == 0 || pixels.isEmpty()) {
        return true;
    }
    if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                workspace->ownsWritablePixels(destination))) {
        return false;
    }
    const ImageView destinationView = view(destination);
    const ConstImageView sourceView = view(source);
    std::atomic_bool usedSimd{false};
    const std::size_t jobs = parallelRows(
        pixels.height(), pixels.width(), options.singleThreaded, [&](int begin, int end) {
            const QRect rows(pixels.left(), pixels.top() + begin, pixels.width(), end - begin);
            if (!options.forceScalar && selectedSimdBackend() != SimdBackend::Scalar &&
                detail::brightnessRectSimd(sourceView, destinationView, mask, maskOrigin, rows,
                                           scale, coverage)) {
                usedSimd.store(true, std::memory_order_relaxed);
                return;
            }
            for (int y = rows.top(); y <= rows.bottom(); ++y) {
                const auto* from = reinterpret_cast<const QRgb*>(
                    sourceView.data + static_cast<qsizetype>(y) * sourceView.stride);
                auto* to = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                const auto* alpha =
                    mask.data == nullptr
                        ? nullptr
                        : mask.data + static_cast<qsizetype>(y - maskOrigin.y()) * mask.stride;
                for (int x = pixels.left(); x <= pixels.right(); ++x) {
                    const int mix = alpha == nullptr
                                        ? coverage
                                        : combineCoverage(alpha[x - maskOrigin.x()], coverage);
                    if (mix == 0) {
                        continue;
                    }
                    const QRgb result = detail::brightnessPixel(from[x], scale);
                    to[x] = mix == 255 ? result : blendPremultiplied(to[x], result, mix);
                }
            }
        });
    if (workspace != nullptr) {
        auto& diagnostics = const_cast<KernelDiagnostics&>(workspace->diagnostics());
        diagnostics.parallelJobs += jobs;
        if (usedSimd.load(std::memory_order_relaxed)) {
            diagnostics.backend = selectedSimdBackend();
        }
    }
    return true;
}

int embossSamplingRadius(const Parameters& parameters) {
    return qMax(1, qCeil(qMax(0.0, parameters.logicalSamplingRadius) *
                         qMax<qreal>(1.0, parameters.devicePixelRatio)));
}

// CPU adaptation of PixiJS Filters' emboss shader:
// https://github.com/pixijs/filters/tree/main/src/emboss
// The RGB-sum difference has only 1531 possible values. Resolve strength and
// clamping once per dispatch, preserving the shader's floating-point ordering.
class EmbossResponse {
  public:
    explicit EmbossResponse(double strength) {
        for (int delta = -765; delta <= 765; ++delta) {
            m_gray[static_cast<std::size_t>(delta + 765)] =
                qBound(0.0, 0.5 + strength * delta / (3.0 * 255.0), 1.0);
        }
    }

    QRgb pixel(QRgb negative, QRgb positive, int alpha) const {
        const int delta = qRed(positive) + qGreen(positive) + qBlue(positive) - qRed(negative) -
                          qGreen(negative) - qBlue(negative);
        const int gray = qRound(m_gray[static_cast<std::size_t>(delta + 765)] * alpha);
        return qRgba(gray, gray, gray, alpha);
    }

    const double* table() const {
        return m_gray.data();
    }

  private:
    std::array<double, 1531> m_gray;
};

struct EmbossRow {
    const QRgb* negative;
    const QRgb* positive;
    const QRgb* center;
    int lastX;
    int radius;

    EmbossRow(const QRgb* negativeRow, const QRgb* positiveRow, const QRgb* centerRow, int width)
        : negative(negativeRow), positive(positiveRow), center(centerRow), lastX(width - 1),
          radius(1) {}

    EmbossRow(ConstImageView source, int y, int samplingRadius)
        : lastX(source.width - 1), radius(samplingRadius) {
        const auto line = [source](int row) {
            return reinterpret_cast<const QRgb*>(source.data +
                                                 static_cast<qsizetype>(row) * source.stride);
        };
        negative = line(qMax(0, y - radius));
        positive = line(qMin(source.height - 1, y + radius));
        center = line(y);
    }

    template <bool Masked>
    void renderSpan(QRgb* destination, int left, int right, const EmbossResponse& response,
                    const uchar* mask, int maskOriginX, int constantMix, bool useSimd) const {
        const auto paint = [&](int x, QRgb from, QRgb to) {
            const int mix = Masked ? mask[x - maskOriginX] : constantMix;
            if (mix == 0)
                return;
            const QRgb embossed = response.pixel(from, to, qAlpha(center[x]));
            destination[x] =
                mix == 255 ? embossed : blendPremultiplied(destination[x], embossed, mix);
        };
        if (useSimd) {
            const int first = qBound(left, radius, right);
            const int last = qBound(first, lastX - radius + 1, right);
            if (last - first >= 8) {
                forEachPixel(left, first, paint);
                const auto* coverage = Masked ? mask + (first - maskOriginX) : nullptr;
                left = first + detail::embossSpanAvx2(negative + (first - radius),
                                                      positive + (first + radius), center + first,
                                                      destination + first, coverage, last - first,
                                                      response.table(), constantMix);
            }
        }
        forEachPixel(left, right, paint);
    }

    template <class Paint> void forEachPixel(int left, int right, Paint paint) const {
        // Only the border pixels need to clamp their neighboring samples.
        const int interiorStart = qBound(left, radius, right);
        const int interiorEnd = qBound(interiorStart, lastX - radius + 1, right);
        for (int x = left; x < interiorStart; ++x)
            paint(x, negative[qMax(0, x - radius)], positive[qMin(lastX, x + radius)]);
        for (int x = interiorStart; x < interiorEnd; ++x)
            paint(x, negative[x - radius], positive[x + radius]);
        for (int x = interiorEnd; x < right; ++x)
            paint(x, negative[qMax(0, x - radius)], positive[qMin(lastX, x + radius)]);
    }
};

std::optional<std::size_t> embossAdjacentRows(QImage& image, const Parameters& parameters,
                                              bool singleThreaded) {
    constexpr int bandHeight = 64;
    const int width = image.width();
    const int height = image.height();
    if (height <= bandHeight || width > std::numeric_limits<int>::max() / bandHeight ||
        embossSamplingRadius(parameters) != 1) {
        return std::nullopt;
    }
    const int bandCount = 1 + (height - 1) / bandHeight;
    const auto rowSize = static_cast<std::size_t>(width);
    const auto rowBytes = rowSize * sizeof(QRgb);
    snow::memory::PixelArray<QRgb> storage;
    try {
        storage.resize((static_cast<std::size_t>(bandCount) * 4 - 2) * rowSize);
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    }
    const ImageView pixels = view(image);
    const auto imageRow = [pixels](int y) {
        return reinterpret_cast<QRgb*>(pixels.data + static_cast<qsizetype>(y) * pixels.stride);
    };
    const auto scratchRow = [&](std::size_t y) { return storage.data() + y * rowSize; };
    const std::size_t historyOffset = static_cast<std::size_t>(bandCount - 1) * 2;
    // Save both sides of every band boundary before any worker can overwrite them.
    for (int band = 1; band < bandCount; ++band) {
        const auto seam = static_cast<std::size_t>(band - 1) * 2;
        std::memcpy(scratchRow(seam), imageRow(band * bandHeight - 1), rowBytes);
        std::memcpy(scratchRow(seam + 1), imageRow(band * bandHeight), rowBytes);
    }
    const EmbossResponse response(normalizedStrength(parameters.strength) * kEmbossStrengthScale);
    return parallelRows(bandCount, width * bandHeight, singleThreaded, [&](int begin, int end) {
        for (int band = begin; band < end; ++band) {
            const auto index = static_cast<std::size_t>(band);
            const int first = band * bandHeight;
            const int last = first + std::min(bandHeight, height - first) - 1;
            auto* current = scratchRow(historyOffset + index * 2);
            auto* previous = scratchRow(historyOffset + index * 2 + 1);
            for (int y = first; y <= last; ++y) {
                auto* destination = imageRow(y);
                std::memcpy(current, destination, rowBytes);
                const auto* negative =
                    y == first ? (band == 0 ? current : scratchRow((index - 1) * 2)) : previous;
                const auto* positive = y < last          ? imageRow(y + 1)
                                       : y == height - 1 ? current
                                                         : scratchRow(index * 2 + 1);
                const EmbossRow row(negative, positive, current, width);
                row.forEachPixel(0, width, [&](int x, QRgb from, QRgb to) {
                    destination[x] = response.pixel(from, to, qAlpha(current[x]));
                });
                std::swap(current, previous);
            }
        }
    });
}

std::size_t embossRect(const QImage& source, QImage& destination, const QRect& pixels,
                       const Parameters& parameters, int constantMix,
                       const ExecutionOptions& options) {
    if (pixels.isEmpty() || constantMix <= 0) {
        return 0;
    }
    const ConstImageView sourceView{source.constBits(), source.width(), source.height(),
                                    source.bytesPerLine()};
    const ImageView destinationView{destination.bits(), destination.width(), destination.height(),
                                    destination.bytesPerLine()};
    const int samplingRadius = embossSamplingRadius(parameters);
    const EmbossResponse response(normalizedStrength(parameters.strength) * kEmbossStrengthScale);
    const bool useSimd = !options.forceScalar && selectedSimdBackend() == SimdBackend::Avx2;
    return parallelRows(
        pixels.height(), pixels.width(), options.singleThreaded, [&](int begin, int end) {
            for (int localY = begin; localY < end; ++localY) {
                const int y = pixels.top() + localY;
                const EmbossRow row(sourceView, y, samplingRadius);
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                row.renderSpan<false>(destinationLine, pixels.left(), pixels.right() + 1, response,
                                      nullptr, 0, constantMix, useSimd);
            }
        });
}

std::size_t embossMaskedRect(const QImage& source, QImage& destination, AlphaView mask,
                             const QPoint& maskOriginPixels, const QRect& pixels,
                             const Parameters& parameters, const ExecutionOptions& options) {
    if (pixels.isEmpty()) {
        return 0;
    }
    const ConstImageView sourceView{source.constBits(), source.width(), source.height(),
                                    source.bytesPerLine()};
    const ImageView destinationView{destination.bits(), destination.width(), destination.height(),
                                    destination.bytesPerLine()};
    const int samplingRadius = embossSamplingRadius(parameters);
    const EmbossResponse response(normalizedStrength(parameters.strength) * kEmbossStrengthScale);
    const bool useSimd = !options.forceScalar && selectedSimdBackend() == SimdBackend::Avx2;
    return parallelRows(
        pixels.height(), pixels.width(), options.singleThreaded, [&](int begin, int end) {
            for (int localY = begin; localY < end; ++localY) {
                const int y = pixels.top() + localY;
                const EmbossRow row(sourceView, y, samplingRadius);
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                const auto* alphaLine =
                    mask.data + static_cast<qsizetype>(y - maskOriginPixels.y()) * mask.stride;
                row.renderSpan<true>(destinationLine, pixels.left(), pixels.right() + 1, response,
                                     alphaLine, maskOriginPixels.x(), 255, useSimd);
            }
        });
}

std::size_t horizontalBoxBlur(const QImage& source, QImage& destination, int radius,
                              const BoxAverage& average, const ExecutionOptions& options) {
    const int width = source.width();
    const int height = source.height();
    if (radius <= 0) {
        std::memcpy(destination.bits(), source.constBits(),
                    static_cast<std::size_t>(source.sizeInBytes()));
        return 0;
    }
    const ImageView outputView = view(destination);
    return parallelRows(height, width, options.singleThreaded, [&](int begin, int end) {
#if defined(Q_PROCESSOR_ARM_64)
        if (!options.forceScalar && detail::horizontalBoxBlurNeon(view(source), outputView, radius,
                                                                  average.reciprocal, begin, end))
            return;
#else
        if (!options.forceScalar && selectedSimdBackend() == SimdBackend::Avx2 &&
            detail::horizontalSmallBoxBlurAvx2(view(source), outputView, radius, begin, end))
            return;
#endif
        for (int y = begin; y < end; ++y) {
            const auto* input = reinterpret_cast<const QRgb*>(source.constScanLine(y));
            auto* output =
                reinterpret_cast<QRgb*>(outputView.data + qsizetype(y) * outputView.stride);
            int alpha = 0;
            int red = 0;
            int green = 0;
            int blue = 0;
            for (int offset = -radius; offset <= radius; ++offset) {
                const QRgb pixel = input[qBound(0, offset, width - 1)];
                alpha += qAlpha(pixel);
                red += qRed(pixel);
                green += qGreen(pixel);
                blue += qBlue(pixel);
            }
            for (int x = 0; x < width; ++x) {
                output[x] = averagePixel(alpha, red, green, blue, average);
                const QRgb removed = input[qBound(0, x - radius, width - 1)];
                const QRgb added = input[qBound(0, x + radius + 1, width - 1)];
                alpha += qAlpha(added) - qAlpha(removed);
                red += qRed(added) - qRed(removed);
                green += qGreen(added) - qGreen(removed);
                blue += qBlue(added) - qBlue(removed);
            }
        }
    });
}

std::size_t verticalBoxBlur(const QImage& source, QImage& destination, int radius,
                            const BoxAverage& average, const ExecutionOptions& options) {
    const int width = source.width();
    const int height = source.height();
    if (radius <= 0) {
        std::memcpy(destination.bits(), source.constBits(),
                    static_cast<std::size_t>(source.sizeInBytes()));
        return 0;
    }
    const ImageView outputView = view(destination);
    return parallelRows(height, width, options.singleThreaded, [&](int begin, int end) {
        int firstColumn = 0;
        if (!options.forceScalar && selectedSimdBackend() != SimdBackend::Scalar)
            firstColumn = detail::verticalBoxBlurSimd(view(source), outputView, radius,
                                                      average.reciprocal, begin, end);
        if (firstColumn == width)
            return;
        const int remainingWidth = width - firstColumn;
        // Pool threads outlive captures; keep pixel scratch within this operation.
        std::vector<int> sums(static_cast<std::size_t>(remainingWidth) * 4u, 0);
        auto* alpha = sums.data();
        auto* red = alpha + remainingWidth;
        auto* green = red + remainingWidth;
        auto* blue = green + remainingWidth;
        for (int offset = -radius; offset <= radius; ++offset) {
            const auto* line = reinterpret_cast<const QRgb*>(
                                   source.constScanLine(qBound(0, begin + offset, height - 1))) +
                               firstColumn;
            for (int x = 0; x < remainingWidth; ++x) {
                alpha[x] += qAlpha(line[x]);
                red[x] += qRed(line[x]);
                green[x] += qGreen(line[x]);
                blue[x] += qBlue(line[x]);
            }
        }
        for (int y = begin; y < end; ++y) {
            auto* output =
                reinterpret_cast<QRgb*>(outputView.data + qsizetype(y) * outputView.stride) +
                firstColumn;
            for (int x = 0; x < remainingWidth; ++x) {
                output[x] = averagePixel(alpha[x], red[x], green[x], blue[x], average);
            }
            const auto* removed = reinterpret_cast<const QRgb*>(
                                      source.constScanLine(qBound(0, y - radius, height - 1))) +
                                  firstColumn;
            const auto* added = reinterpret_cast<const QRgb*>(
                                    source.constScanLine(qBound(0, y + radius + 1, height - 1))) +
                                firstColumn;
            for (int x = 0; x < remainingWidth; ++x) {
                alpha[x] += qAlpha(added[x]) - qAlpha(removed[x]);
                red[x] += qRed(added[x]) - qRed(removed[x]);
                green[x] += qGreen(added[x]) - qGreen(removed[x]);
                blue[x] += qBlue(added[x]) - qBlue(removed[x]);
            }
        }
    });
}

std::size_t downsample(const QImage& source, const QRect& sourcePixels, QImage& destination,
                       int factor, bool singleThreaded, bool useSimd, bool* simdExecuted) {
    std::atomic_bool executed = false;
    if (factor <= 1) {
        const std::size_t jobs = parallelRows(
            destination.height(), destination.width(), singleThreaded, [&](int begin, int end) {
                if (useSimd && sourcePixels == source.rect() &&
                    detail::copyRowsAvx2(view(source), view(destination), begin, end)) {
                    executed.store(true, std::memory_order_relaxed);
                    return;
                }
                const std::size_t rowBytes =
                    static_cast<std::size_t>(destination.width()) * sizeof(QRgb);
                for (int y = begin; y < end; ++y) {
                    std::memcpy(destination.scanLine(y),
                                source.constScanLine(sourcePixels.top() + y) +
                                    static_cast<qsizetype>(sourcePixels.left()) *
                                        static_cast<qsizetype>(sizeof(QRgb)),
                                rowBytes);
                }
            });
        if (simdExecuted != nullptr) {
            *simdExecuted = executed.load(std::memory_order_relaxed);
        }
        return jobs;
    }
    const std::size_t jobs = parallelRows(
        destination.height(), destination.width(), singleThreaded, [&](int begin, int end) {
            if (useSimd &&
                detail::downsampleFourTapSimd(view(source), sourcePixels.left(), sourcePixels.top(),
                                              sourcePixels.right() + 1, sourcePixels.bottom() + 1,
                                              view(destination), factor, begin, end)) {
                executed.store(true, std::memory_order_relaxed);
                return;
            }
            for (int y = begin; y < end; ++y) {
                auto* output = reinterpret_cast<QRgb*>(destination.scanLine(y));
                const int top = sourcePixels.top() + y * factor;
                const int bottom = std::min(sourcePixels.bottom() + 1, top + factor);
                for (int x = 0; x < destination.width(); ++x) {
                    const int left = sourcePixels.left() + x * factor;
                    const int right = std::min(sourcePixels.right() + 1, left + factor);
                    // Four stratified taps cap reduction cost independently of the factor;
                    // the following blur and bilinear reconstruction suppress the aliasing.
                    const int sampleX[] = {
                        left + (right - left) / 4,
                        left + ((right - left) * 3) / 4,
                    };
                    const int sampleY[] = {
                        top + (bottom - top) / 4,
                        top + ((bottom - top) * 3) / 4,
                    };
                    const int xCount = sampleX[0] == sampleX[1] ? 1 : 2;
                    const int yCount = sampleY[0] == sampleY[1] ? 1 : 2;
                    int alpha = 0;
                    int red = 0;
                    int green = 0;
                    int blue = 0;
                    for (int sy = 0; sy < yCount; ++sy) {
                        const auto* input =
                            reinterpret_cast<const QRgb*>(source.constScanLine(sampleY[sy]));
                        for (int sx = 0; sx < xCount; ++sx) {
                            const QRgb pixel = input[sampleX[sx]];
                            alpha += qAlpha(pixel);
                            red += qRed(pixel);
                            green += qGreen(pixel);
                            blue += qBlue(pixel);
                        }
                    }
                    const int count = xCount * yCount;
                    if (count == 4) {
                        output[x] = qRgba(red >> 2, green >> 2, blue >> 2, alpha >> 2);
                    } else if (count == 2) {
                        output[x] = qRgba(red >> 1, green >> 1, blue >> 1, alpha >> 1);
                    } else {
                        output[x] = qRgba(red, green, blue, alpha);
                    }
                }
            }
        });
    if (simdExecuted != nullptr) {
        *simdExecuted = executed.load(std::memory_order_relaxed);
    }
    return jobs;
}

std::size_t downsample(const QImage& source, QImage& destination, int factor, bool singleThreaded,
                       bool useSimd, bool* simdExecuted) {
    return downsample(source, source.rect(), destination, factor, singleThreaded, useSimd,
                      simdExecuted);
}

struct AxisSample {
    int first = 0;
    int second = 0;
    int weight = 0;
};

template <int Factor> AxisSample axisSample(int coordinate, int extent) {
    constexpr int denominator = Factor * 2;
    const int numerator = coordinate * 2 + 1 - Factor;
    const int base =
        numerator >= 0 ? numerator / denominator : -((-numerator + denominator - 1) / denominator);
    const int remainder = numerator - base * denominator;
    return {
        qBound(0, base, extent - 1),
        qBound(0, base + 1, extent - 1),
        (remainder * 256 + Factor) / denominator,
    };
}

inline QRgb interpolatePixel(QRgb first, QRgb second, int weight) {
    if (weight <= 0 || first == second) {
        return first;
    }
    if (weight >= 256) {
        return second;
    }
    constexpr std::uint32_t lanes = 0x00ff00ffu;
    constexpr std::uint32_t rounding = 0x00800080u;
    const std::uint32_t inverse = static_cast<std::uint32_t>(256 - weight);
    const std::uint32_t mix = static_cast<std::uint32_t>(weight);
    const std::uint32_t redBlue =
        ((((first & lanes) * inverse) + ((second & lanes) * mix) + rounding) >> 8) & lanes;
    const std::uint32_t alphaGreen =
        (((((first >> 8) & lanes) * inverse) + (((second >> 8) & lanes) * mix) + rounding) >> 8) &
        lanes;
    return redBlue | (alphaGreen << 8);
}

template <int Factor>
void prepareAxisSamples(std::vector<AxisSample>& samples, int firstCoordinate, int count,
                        int extent) {
    samples.resize(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        samples[static_cast<std::size_t>(index)] =
            axisSample<Factor>(firstCoordinate + index, extent);
    }
}

template <int Factor>
std::size_t upsampleBilinearImpl(const QImage& source, QImage& destination, bool singleThreaded,
                                 bool useSimd, bool* simdExecuted) {
    std::vector<AxisSample> xSamples;
    std::vector<AxisSample> ySamples;
    prepareAxisSamples<Factor>(xSamples, 0, destination.width(), source.width());
    prepareAxisSamples<Factor>(ySamples, 0, destination.height(), source.height());
    const AxisSample* const horizontalSamples = xSamples.data();
    const AxisSample* const verticalSamples = ySamples.data();
    std::atomic_bool executed = false;
    const std::size_t jobs = parallelRows(
        destination.height(), destination.width(), singleThreaded, [&](int begin, int end) {
            snow::memory::PixelArray<QRgb> firstExpanded;
            snow::memory::PixelArray<QRgb> secondExpanded;
            firstExpanded.resize(static_cast<std::size_t>(destination.width()));
            secondExpanded.resize(static_cast<std::size_t>(destination.width()));
            int firstSourceRow = -1;
            int secondSourceRow = -1;
            const auto expandRow = [&](int sourceRow, snow::memory::PixelArray<QRgb>& expanded) {
                const auto* line = reinterpret_cast<const QRgb*>(source.constScanLine(sourceRow));
                for (int x = 0; x < destination.width(); ++x) {
                    const AxisSample horizontal = horizontalSamples[x];
                    expanded[static_cast<std::size_t>(x)] = interpolatePixel(
                        line[horizontal.first], line[horizontal.second], horizontal.weight);
                }
            };
            for (int y = begin; y < end; ++y) {
                auto* output = reinterpret_cast<QRgb*>(destination.scanLine(y));
                const AxisSample vertical = verticalSamples[y];
                if (vertical.first == secondSourceRow) {
                    firstExpanded.swap(secondExpanded);
                    firstSourceRow = secondSourceRow;
                    secondSourceRow = -1;
                }
                if (vertical.first != firstSourceRow) {
                    expandRow(vertical.first, firstExpanded);
                    firstSourceRow = vertical.first;
                }
                if (vertical.second != firstSourceRow && vertical.second != secondSourceRow) {
                    expandRow(vertical.second, secondExpanded);
                    secondSourceRow = vertical.second;
                }
                const QRgb* const line0 = firstExpanded.data();
                const QRgb* const line1 = vertical.second == firstSourceRow ? firstExpanded.data()
                                                                            : secondExpanded.data();
                int x = useSimd ? detail::interpolateAndBlendConstantSimd(line0, line1, output,
                                                                          destination.width(),
                                                                          vertical.weight, 255)
                                : 0;
                if (x > 0) {
                    executed.store(true, std::memory_order_relaxed);
                }
                for (; x < destination.width(); ++x) {
                    output[x] = interpolatePixel(line0[x], line1[x], vertical.weight);
                }
            }
        });
    if (simdExecuted != nullptr && executed.load(std::memory_order_relaxed)) {
        *simdExecuted = true;
    }
    return jobs;
}

std::size_t upsampleBilinear(const QImage& source, QImage& destination, int factor,
                             bool singleThreaded, bool useSimd, bool* simdExecuted) {
    if (factor <= 1) {
        std::memcpy(destination.bits(), source.constBits(),
                    static_cast<std::size_t>(destination.sizeInBytes()));
        return 0;
    }
    switch (factor) {
    case 2:
        return upsampleBilinearImpl<2>(source, destination, singleThreaded, useSimd, simdExecuted);
    case 4:
        return upsampleBilinearImpl<4>(source, destination, singleThreaded, useSimd, simdExecuted);
    case 8:
        return upsampleBilinearImpl<8>(source, destination, singleThreaded, useSimd, simdExecuted);
    case 16:
        return upsampleBilinearImpl<16>(source, destination, singleThreaded, useSimd, simdExecuted);
    case 32:
        return upsampleBilinearImpl<32>(source, destination, singleThreaded, useSimd, simdExecuted);
    default:
        return upsampleBilinearImpl<64>(source, destination, singleThreaded, useSimd, simdExecuted);
    }
}

template <int Factor>
std::size_t upsampleBilinearCompositedImpl(const QImage& source, QImage& destination,
                                           AlphaView maskView, const QPoint& maskOrigin,
                                           const QRect& destinationPixels,
                                           const QRect& sourcePixels, int constantMix,
                                           bool singleThreaded, bool useSimd, bool* simdExecuted) {
    const ConstImageView sourceView = view(source);
    const ImageView destinationView = view(destination);
    std::vector<AxisSample> xSamples;
    std::vector<AxisSample> ySamples;
    prepareAxisSamples<Factor>(xSamples, destinationPixels.left() - sourcePixels.left(),
                               destinationPixels.width(), source.width());
    prepareAxisSamples<Factor>(ySamples, destinationPixels.top() - sourcePixels.top(),
                               destinationPixels.height(), source.height());
    const AxisSample* const horizontalSamples = xSamples.data();
    const AxisSample* const verticalSamples = ySamples.data();
    std::atomic_bool executed = false;
    const std::size_t jobs = parallelRows(
        destinationPixels.height(), destinationPixels.width(), singleThreaded,
        [&](int begin, int end) {
            snow::memory::PixelArray<QRgb> firstExpanded;
            snow::memory::PixelArray<QRgb> secondExpanded;
            firstExpanded.resize(static_cast<std::size_t>(destinationPixels.width()));
            secondExpanded.resize(static_cast<std::size_t>(destinationPixels.width()));
            int firstSourceRow = -1;
            int secondSourceRow = -1;
            const auto expandRow = [&](int sourceRow, snow::memory::PixelArray<QRgb>& expanded) {
                const auto* line = reinterpret_cast<const QRgb*>(
                    sourceView.data + static_cast<qsizetype>(sourceRow) * sourceView.stride);
                for (int localX = 0; localX < destinationPixels.width(); ++localX) {
                    const AxisSample horizontal = horizontalSamples[localX];
                    expanded[static_cast<std::size_t>(localX)] = interpolatePixel(
                        line[horizontal.first], line[horizontal.second], horizontal.weight);
                }
            };
            for (int localY = begin; localY < end; ++localY) {
                const int y = destinationPixels.top() + localY;
                auto* output = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                const auto* alphaLine =
                    maskView.data == nullptr
                        ? nullptr
                        : maskView.data +
                              static_cast<qsizetype>(y - maskOrigin.y()) * maskView.stride;
                const AxisSample vertical = verticalSamples[localY];
                if (vertical.first == secondSourceRow) {
                    firstExpanded.swap(secondExpanded);
                    firstSourceRow = secondSourceRow;
                    secondSourceRow = -1;
                }
                if (vertical.first != firstSourceRow) {
                    expandRow(vertical.first, firstExpanded);
                    firstSourceRow = vertical.first;
                }
                if (vertical.second != firstSourceRow && vertical.second != secondSourceRow) {
                    expandRow(vertical.second, secondExpanded);
                    secondSourceRow = vertical.second;
                }
                const QRgb* const line0 = firstExpanded.data();
                const QRgb* const line1 = vertical.second == firstSourceRow ? firstExpanded.data()
                                                                            : secondExpanded.data();
                int localX = 0;
                if (useSimd) {
                    localX = alphaLine == nullptr
                                 ? detail::interpolateAndBlendConstantSimd(
                                       line0, line1, output + destinationPixels.left(),
                                       destinationPixels.width(), vertical.weight, constantMix)
                                 : detail::interpolateAndBlendMaskedSimd(
                                       line0, line1, output + destinationPixels.left(),
                                       alphaLine + destinationPixels.left() - maskOrigin.x(),
                                       destinationPixels.width(), vertical.weight);
                    if (localX > 0) {
                        executed.store(true, std::memory_order_relaxed);
                    }
                }
                for (; localX < destinationPixels.width(); ++localX) {
                    const int x = destinationPixels.left() + localX;
                    const int mix =
                        alphaLine == nullptr ? constantMix : alphaLine[x - maskOrigin.x()];
                    if (mix == 0) {
                        continue;
                    }
                    const QRgb effect =
                        interpolatePixel(line0[localX], line1[localX], vertical.weight);
                    output[x] = mix == 255 ? effect : blendPremultiplied(output[x], effect, mix);
                }
            }
        });
    if (simdExecuted != nullptr && executed.load(std::memory_order_relaxed)) {
        *simdExecuted = true;
    }
    return jobs;
}

std::size_t upsampleBilinearComposited(const QImage& source, QImage& destination, AlphaView mask,
                                       const QPoint& maskOrigin, const QRect& destinationPixels,
                                       const QRect& sourcePixels, int factor, int constantMix,
                                       bool singleThreaded, bool useSimd, bool* simdExecuted) {
    switch (factor) {
    case 1: {
        // A factor of one has zero interpolation weight. Rectangles entirely inside
        // the samples can read the blur directly without expanding two rows per job.
        if (!sourcePixels.contains(destinationPixels)) {
            return upsampleBilinearCompositedImpl<1>(source, destination, mask, maskOrigin,
                                                     destinationPixels, sourcePixels, constantMix,
                                                     singleThreaded, useSimd, simdExecuted);
        }
        const auto from = view(source);
        const auto to = view(destination);
        const int left = destinationPixels.left();
        const int width = destinationPixels.width();
        std::atomic_bool executed = false;
        const auto jobs = parallelRows(
            destinationPixels.height(), width, singleThreaded, [&](int begin, int end) {
                bool usedSimd = false;
                for (int row = begin; row < end; ++row) {
                    const int y = destinationPixels.top() + row;
                    const auto* input =
                        reinterpret_cast<const QRgb*>(
                            from.data + qsizetype(y - sourcePixels.top()) * from.stride) +
                        (left - sourcePixels.left());
                    auto* output =
                        reinterpret_cast<QRgb*>(to.data + qsizetype(y) * to.stride) + left;
                    if (mask.data == nullptr && constantMix == 255) {
                        std::memcpy(output, input, static_cast<std::size_t>(width) * sizeof(QRgb));
                        continue;
                    }
                    const auto* alpha = mask.data == nullptr
                                            ? nullptr
                                            : mask.data +
                                                  qsizetype(y - maskOrigin.y()) * mask.stride +
                                                  (left - maskOrigin.x());
                    int x = 0;
                    if (useSimd) {
                        x = alpha == nullptr
                                ? detail::interpolateAndBlendConstantSimd(input, input, output,
                                                                          width, 0, constantMix)
                                : detail::interpolateAndBlendMaskedSimd(input, input, output, alpha,
                                                                        width, 0);
                        usedSimd = usedSimd || x > 0;
                    }
                    for (; x < width; ++x) {
                        const int mix = alpha == nullptr ? constantMix : alpha[x];
                        if (mix != 0)
                            output[x] = mix == 255 ? input[x]
                                                   : blendPremultiplied(output[x], input[x], mix);
                    }
                }
                if (usedSimd)
                    executed.store(true, std::memory_order_relaxed);
            });
        if (simdExecuted != nullptr && executed.load(std::memory_order_relaxed))
            *simdExecuted = true;
        return jobs;
    }
    case 2:
        return upsampleBilinearCompositedImpl<2>(source, destination, mask, maskOrigin,
                                                 destinationPixels, sourcePixels, constantMix,
                                                 singleThreaded, useSimd, simdExecuted);
    case 4:
        return upsampleBilinearCompositedImpl<4>(source, destination, mask, maskOrigin,
                                                 destinationPixels, sourcePixels, constantMix,
                                                 singleThreaded, useSimd, simdExecuted);
    case 8:
        return upsampleBilinearCompositedImpl<8>(source, destination, mask, maskOrigin,
                                                 destinationPixels, sourcePixels, constantMix,
                                                 singleThreaded, useSimd, simdExecuted);
    case 16:
        return upsampleBilinearCompositedImpl<16>(source, destination, mask, maskOrigin,
                                                  destinationPixels, sourcePixels, constantMix,
                                                  singleThreaded, useSimd, simdExecuted);
    case 32:
        return upsampleBilinearCompositedImpl<32>(source, destination, mask, maskOrigin,
                                                  destinationPixels, sourcePixels, constantMix,
                                                  singleThreaded, useSimd, simdExecuted);
    default:
        return upsampleBilinearCompositedImpl<64>(source, destination, mask, maskOrigin,
                                                  destinationPixels, sourcePixels, constantMix,
                                                  singleThreaded, useSimd, simdExecuted);
    }
}

GaussianBlurPlan makeGaussianBlurPlan(const Parameters& parameters) {
    const double sigma =
        std::max(0.0, parameters.logicalSigma * static_cast<double>(parameters.devicePixelRatio));
    // Keep the reduced kernel compact. Bilinear reconstruction supplies the final
    // low-pass stage, so product rendering can reduce one level more aggressively
    // than the reference-quality plan without exposing block boundaries.
    constexpr std::array<std::pair<double, int>, 7> bands{{
        {2.0, 1},
        {4.0, 2},
        {8.0, 4},
        {16.0, 8},
        {32.0, 16},
        {128.0, 32},
        {std::numeric_limits<double>::infinity(), 64},
    }};
    int factor = 1;
    for (const auto& [upperSigma, reduction] : bands) {
        if (sigma < upperSigma) {
            factor = reduction;
            break;
        }
    }

    GaussianBlurPlan plan;
    plan.reductionFactor = factor;
    plan.passCount = 3;
    const std::array<int, 3> radii = gaussianBoxRadii(sigma / factor);
    for (int index = 0; index < plan.passCount; ++index) {
        plan.radii[index] = radii[static_cast<std::size_t>(index)];
    }
    const int reducedSupport = plan.radii[0] + plan.radii[1] + plan.radii[2];
    // One reduced pixel covers the bilinear neighbor and one covers the farthest
    // stratified downsample tap. Box support itself is the sum of pass radii.
    plan.physicalSupportRadius = reducedSupport * factor + (factor > 1 ? 2 * factor : 0);
    return plan;
}

template <typename Function>
void measureStage(bool enabled, std::uint64_t& destination, Function&& function) {
    if (!enabled) {
        function();
        return;
    }
    const auto begin = std::chrono::steady_clock::now();
    function();
    destination += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                  std::chrono::steady_clock::now() - begin)
                                                  .count());
}

bool blur(QImage& image, const Parameters& parameters, RenderWorkspace& workspace,
          const ExecutionOptions& options) {
    const GaussianBlurPlan plan = makeGaussianBlurPlan(parameters);
    const int factor = plan.reductionFactor;
    const bool instrument = snow_canvas_render_diagnostics::isEnabled();
    KernelDiagnostics& diagnostics = const_cast<KernelDiagnostics&>(workspace.diagnostics());
    diagnostics.adaptiveBlurFactor = factor;
    const bool useSimd = !options.forceScalar && selectedSimdBackend() != SimdBackend::Scalar;
    if (factor == 1) {
        QImage& scratch = workspace.argbScratchB(image.size(), image.devicePixelRatio());
        if (scratch.isNull()) {
            return false;
        }
        measureStage(instrument, diagnostics.reducedBlurNanoseconds, [&] {
            for (int index = 0; index < plan.passCount; ++index) {
                const int radius = plan.radii[index];
                if (radius <= 0) {
                    continue;
                }
                const BoxAverage average = boxAverage(radius * 2 + 1);
                diagnostics.parallelJobs +=
                    horizontalBoxBlur(image, scratch, radius, average, options);
                diagnostics.parallelJobs +=
                    verticalBoxBlur(scratch, image, radius, average, options);
                ++diagnostics.gaussianPasses;
            }
        });
        return true;
    }
    const QSize reducedSize((image.width() + factor - 1) / factor,
                            (image.height() + factor - 1) / factor);
    QImage& a = workspace.argbScratchA(reducedSize, image.devicePixelRatio());
    QImage& b = workspace.argbScratchB(reducedSize, image.devicePixelRatio());
    if (a.isNull() || b.isNull()) {
        return false;
    }
    bool downsampleSimdExecuted = false;
    bool reconstructionSimdExecuted = false;
    measureStage(instrument, diagnostics.downsampleNanoseconds, [&] {
        diagnostics.parallelJobs +=
            downsample(image, a, factor, options.singleThreaded, useSimd, &downsampleSimdExecuted);
    });
    diagnostics.copiedBytes +=
        static_cast<std::size_t>(image.sizeInBytes()) + static_cast<std::size_t>(a.sizeInBytes());

    measureStage(instrument, diagnostics.reducedBlurNanoseconds, [&] {
        for (int index = 0; index < plan.passCount; ++index) {
            const int radius = plan.radii[index];
            if (radius <= 0) {
                continue;
            }
            const BoxAverage average = boxAverage(radius * 2 + 1);
            diagnostics.parallelJobs += horizontalBoxBlur(a, b, radius, average, options);
            diagnostics.parallelJobs += verticalBoxBlur(b, a, radius, average, options);
            ++diagnostics.gaussianPasses;
        }
    });
    measureStage(instrument, diagnostics.reconstructionNanoseconds, [&] {
        diagnostics.parallelJobs += upsampleBilinear(a, image, factor, options.singleThreaded,
                                                     useSimd, &reconstructionSimdExecuted);
    });
    diagnostics.copiedBytes += static_cast<std::size_t>(image.sizeInBytes());
    if (downsampleSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianDownsampleNeonExecutions;
        } else {
            ++diagnostics.gaussianDownsampleAvx2Executions;
        }
    }
    if (reconstructionSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianReconstructionNeonExecutions;
        } else {
            ++diagnostics.gaussianReconstructionAvx2Executions;
        }
    }
    if (downsampleSimdExecuted || reconstructionSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianNeonExecutions;
        } else {
            ++diagnostics.gaussianAvx2Executions;
        }
        diagnostics.backend = selectedSimdBackend();
    }
    return true;
}

bool blurMasked(const QImage& source, QImage& destination, AlphaView mask, const QPoint& maskOrigin,
                const QRegion& destinationRegion, int constantMix, const Parameters& parameters,
                RenderWorkspace& workspace, const ExecutionOptions& options,
                const QPoint& destinationOriginInSource = {}) {
    const QRect destinationPixels = destinationRegion.boundingRect();
    const GaussianBlurPlan plan = makeGaussianBlurPlan(parameters);
    const int support = plan.physicalSupportRadius;
    const int factor = plan.reductionFactor;
    const QRect requestedSourcePixels = destinationPixels.translated(destinationOriginInSource)
                                            .adjusted(-support, -support, support, support)
                                            .intersected(source.rect());
    if (requestedSourcePixels.isEmpty()) {
        return true;
    }
    const auto alignDown = [factor](int value, int origin) {
        int remainder = static_cast<int>((qint64(value) - origin) % factor);
        if (remainder < 0) {
            remainder += factor;
        }
        return value - remainder;
    };
    const auto alignUp = [&](int value, int origin) {
        const int aligned = alignDown(value, origin);
        return aligned == value ? value : aligned + factor;
    };
    const int originX = qRound(parameters.gridOriginInImage.x());
    const int originY = qRound(parameters.gridOriginInImage.y());
    const int left = alignUp(requestedSourcePixels.left(), originX);
    const int top = alignUp(requestedSourcePixels.top(), originY);
    const int rightExclusive = alignDown(requestedSourcePixels.right() + 1, originX);
    const int bottomExclusive = alignDown(requestedSourcePixels.bottom() + 1, originY);
    const QRect alignedSourcePixels(left, top, rightExclusive - left, bottomExclusive - top);
    const QRect sourcePixels =
        alignedSourcePixels.isEmpty() ? requestedSourcePixels : alignedSourcePixels;
    const QSize reducedSize((sourcePixels.width() + factor - 1) / factor,
                            (sourcePixels.height() + factor - 1) / factor);
    QImage& a = workspace.argbScratchA(reducedSize, source.devicePixelRatio());
    QImage& b = workspace.argbScratchB(reducedSize, source.devicePixelRatio());
    if (a.isNull() || b.isNull()) {
        return false;
    }
    KernelDiagnostics& diagnostics = const_cast<KernelDiagnostics&>(workspace.diagnostics());
    diagnostics.adaptiveBlurFactor = factor;
    const bool instrument = snow_canvas_render_diagnostics::isEnabled();
    bool downsampleSimdExecuted = false;
    bool reconstructionSimdExecuted = false;
    const bool useSimd = !options.forceScalar && selectedSimdBackend() != SimdBackend::Scalar;
    measureStage(instrument, diagnostics.downsampleNanoseconds, [&] {
        diagnostics.parallelJobs +=
            downsample(source, sourcePixels, a, factor, options.singleThreaded, useSimd,
                       &downsampleSimdExecuted);
    });
    diagnostics.copiedBytes += static_cast<std::size_t>(sourcePixels.width()) *
                                   static_cast<std::size_t>(sourcePixels.height()) * sizeof(QRgb) +
                               static_cast<std::size_t>(a.sizeInBytes());
    measureStage(instrument, diagnostics.reducedBlurNanoseconds, [&] {
        for (int index = 0; index < plan.passCount; ++index) {
            const int radius = plan.radii[index];
            if (radius <= 0) {
                continue;
            }
            const BoxAverage average = boxAverage(radius * 2 + 1);
            diagnostics.parallelJobs += horizontalBoxBlur(a, b, radius, average, options);
            diagnostics.parallelJobs += verticalBoxBlur(b, a, radius, average, options);
            ++diagnostics.gaussianPasses;
        }
    });
    measureStage(instrument, diagnostics.reconstructionNanoseconds, [&] {
        for (const QRect& rect : destinationRegion) {
            diagnostics.parallelJobs += upsampleBilinearComposited(
                a, destination, mask, maskOrigin, rect,
                sourcePixels.translated(-destinationOriginInSource), factor, constantMix,
                options.singleThreaded, useSimd, &reconstructionSimdExecuted);
        }
    });
    for (const QRect& rect : destinationRegion) {
        diagnostics.copiedBytes += static_cast<std::size_t>(rect.width()) *
                                   static_cast<std::size_t>(rect.height()) * sizeof(QRgb);
    }
    if (downsampleSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianDownsampleNeonExecutions;
        } else {
            ++diagnostics.gaussianDownsampleAvx2Executions;
        }
    }
    if (reconstructionSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianReconstructionNeonExecutions;
        } else {
            ++diagnostics.gaussianReconstructionAvx2Executions;
        }
    }
    if (downsampleSimdExecuted || reconstructionSimdExecuted) {
        if (selectedSimdBackend() == SimdBackend::Neon) {
            ++diagnostics.gaussianNeonExecutions;
        } else {
            ++diagnostics.gaussianAvx2Executions;
        }
        diagnostics.backend = selectedSimdBackend();
    }
    return true;
}

std::size_t mosaic(QImage& image, const Parameters& parameters, RenderWorkspace& workspace,
                   bool singleThreaded) {
    const MosaicGrid grid = mosaicGrid(image.size(), parameters);
    snow::memory::PixelArray<QRgb>& samples = workspace.mosaicSampleScratch(
        static_cast<std::size_t>(grid.columnCount) * static_cast<std::size_t>(grid.rowCount));
    collectMosaicSamples(view(static_cast<const QImage&>(image)), grid, 0, grid.columnCount, 0,
                         grid.rowCount, samples);
    const ImageView output = view(image);
    const auto rowBytes = static_cast<std::size_t>(image.width()) * sizeof(QRgb);
    const auto lineAt = [output](int y) {
        return reinterpret_cast<QRgb*>(output.data + static_cast<qsizetype>(y) * output.stride);
    };
    return parallelRows(image.height(), image.width(), singleThreaded, [&](int begin, int end) {
        for (int py = begin; py < end;) {
            auto* line = lineAt(py);
            const int row = (py - grid.firstY) / grid.block;
            const std::size_t sampleOffset =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(grid.columnCount);
            for (int column = 0; column < grid.columnCount; ++column) {
                const int left = qMax(0, grid.firstX + column * grid.block);
                const int right = qMin(image.width(), grid.firstX + (column + 1) * grid.block);
                std::fill(line + left, line + right,
                          samples[sampleOffset + static_cast<std::size_t>(column)]);
            }
            // Every row within the same block band has identical colors. Jobs
            // build their own first row so no worker reads another worker's output.
            const int bandEnd = static_cast<int>(
                qMin<qint64>(end, grid.firstY + (static_cast<qint64>(row) + 1) * grid.block));
            for (++py; py < bandEnd; ++py)
                std::memcpy(lineAt(py), line, rowBytes);
        }
    });
}

std::size_t mosaicRect(ConstImageView sourceView, ImageView destinationView, const QRect& pixels,
                       const Parameters& parameters, AlphaView maskView,
                       const QPoint& maskOriginPixels, int constantMix, RenderWorkspace& workspace,
                       const ExecutionOptions& options) {
    const MosaicGrid grid = mosaicGrid(QSize(sourceView.width, sourceView.height), parameters);
    const int firstColumn = (pixels.left() - grid.firstX) / grid.block;
    const int lastColumn = (pixels.right() - grid.firstX) / grid.block;
    const int firstRow = (pixels.top() - grid.firstY) / grid.block;
    const int lastRow = (pixels.bottom() - grid.firstY) / grid.block;
    const int sampleColumnCount = lastColumn - firstColumn + 1;
    const int sampleRowCount = lastRow - firstRow + 1;
    snow::memory::PixelArray<QRgb>& samples = workspace.mosaicSampleScratch(
        static_cast<std::size_t>(sampleColumnCount) * static_cast<std::size_t>(sampleRowCount));
    collectMosaicSamples(sourceView, grid, firstColumn, sampleColumnCount, firstRow, sampleRowCount,
                         samples);
    const bool useWideBlend = pixels.width() >= 64 && pixels.height() >= 4 &&
                              !options.forceScalar && selectedSimdBackend() == SimdBackend::Avx2;
    return parallelRows(
        pixels.height(), pixels.width(), options.singleThreaded, [&](int begin, int end) {
            if (useWideBlend) {
                // Expand a bounded strip once per mosaic band and use it for every row in the band.
                constexpr int stripWidth = 256;
                std::array<QRgb, stripWidth> colors;
                const int right = pixels.right() + 1;
                for (int y = pixels.top() + begin; y < pixels.top() + end;) {
                    const int blockRow = (y - grid.firstY) / grid.block;
                    const int bandEnd = static_cast<int>(qMin<qint64>(
                        pixels.top() + end,
                        grid.firstY + (static_cast<qint64>(blockRow) + 1) * grid.block));
                    const auto* bandSamples =
                        samples.data() + static_cast<std::size_t>(blockRow - firstRow) *
                                             static_cast<std::size_t>(sampleColumnCount);
                    for (int left = pixels.left(); left < right;) {
                        const int count = qMin(stripWidth, right - left);
                        const int stripEnd = left + count;
                        int column = (left - grid.firstX) / grid.block;
                        for (int x = left; x < stripEnd; ++column) {
                            const int spanEnd = static_cast<int>(qMin<qint64>(
                                stripEnd,
                                grid.firstX + (static_cast<qint64>(column) + 1) * grid.block));
                            std::fill(colors.data() + (x - left), colors.data() + (spanEnd - left),
                                      bandSamples[column - firstColumn]);
                            x = spanEnd;
                        }
                        for (int row = y; row < bandEnd; ++row) {
                            auto* destinationLine = reinterpret_cast<QRgb*>(
                                destinationView.data + qsizetype(row) * destinationView.stride);
                            const auto* coverage =
                                maskView.data == nullptr
                                    ? nullptr
                                    : maskView.data +
                                          qsizetype(row - maskOriginPixels.y()) * maskView.stride +
                                          (left - maskOriginPixels.x());
                            if (coverage == nullptr && constantMix == 255)
                                std::memcpy(destinationLine + left, colors.data(),
                                            static_cast<std::size_t>(count) * sizeof(QRgb));
                            else
                                detail::blendMosaicRowAvx2(destinationLine + left, colors.data(),
                                                           coverage, count, constantMix);
                        }
                        left = stripEnd;
                    }
                    y = bandEnd;
                }
                return;
            }
            for (int localY = begin; localY < end; ++localY) {
                const int y = pixels.top() + localY;
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                const auto* alphaLine =
                    maskView.data == nullptr
                        ? nullptr
                        : maskView.data + qsizetype(y - maskOriginPixels.y()) * maskView.stride;
                const int sampleRow = (y - grid.firstY) / grid.block - firstRow;
                const std::size_t sampleOffset = static_cast<std::size_t>(sampleRow) *
                                                 static_cast<std::size_t>(sampleColumnCount);
                int column = firstColumn;
                int x = pixels.left();
                while (x <= pixels.right()) {
                    const int spanEnd =
                        qMin(pixels.right() + 1, grid.firstX + (column + 1) * grid.block);
                    const QRgb sample =
                        samples[sampleOffset + static_cast<std::size_t>(column - firstColumn)];
                    if (alphaLine == nullptr) {
                        if (constantMix == 255) {
                            std::fill(destinationLine + x, destinationLine + spanEnd, sample);
                        } else {
                            for (int columnX = x; columnX < spanEnd; ++columnX) {
                                destinationLine[columnX] = blendPremultiplied(
                                    destinationLine[columnX], sample, constantMix);
                            }
                        }
                        x = spanEnd;
                    }
                    while (x < spanEnd) {
                        const int maskX = x - maskOriginPixels.x();
                        if (alphaLine[maskX] == 0) {
                            ++x;
                            continue;
                        }
                        if (alphaLine[maskX] == 255) {
                            const int opaqueBegin = x;
                            do {
                                ++x;
                            } while (x < spanEnd && alphaLine[x - maskOriginPixels.x()] == 255);
                            std::fill(destinationLine + opaqueBegin, destinationLine + x, sample);
                            continue;
                        }
                        destinationLine[x] = blendPremultiplied(
                            destinationLine[x], sample, alphaLine[x - maskOriginPixels.x()]);
                        ++x;
                    }
                    ++column;
                }
            }
        });
}

std::size_t colorEffect(QImage& image, std::uint32_t type, int mix, bool singleThreaded,
                        bool forceScalar, bool* usedSimd) {
    if (mix <= 0) {
        return 0;
    }
    std::atomic_bool simdExecuted{false};
    const ImageView imageView = view(image);
    const std::size_t jobs =
        parallelRows(image.height(), image.width(), singleThreaded, [&](int begin, int end) {
            if (!forceScalar && selectedSimdBackend() != SimdBackend::Scalar) {
                const bool executed = type == 2 ? detail::grayscaleSimd(imageView, begin, end, mix)
                                                : detail::invertSimd(imageView, begin, end, mix);
                if (executed) {
                    simdExecuted.store(true, std::memory_order_relaxed);
                    return;
                }
            }
            for (int y = begin; y < end; ++y) {
                auto* line = reinterpret_cast<QRgb*>(imageView.data +
                                                     static_cast<qsizetype>(y) * imageView.stride);
                for (int x = 0; x < imageView.width; ++x) {
                    const QRgb pixel = line[x];
                    const QRgb transformed = transformedColor(pixel, type);
                    line[x] =
                        mix == 255 ? transformed : blendPremultiplied(pixel, transformed, mix);
                }
            }
        });
    if (usedSimd != nullptr && simdExecuted.load(std::memory_order_relaxed)) {
        *usedSimd = true;
    }
    return jobs;
}

std::size_t colorEffectRect(const QImage& source, QImage& destination, const QRect& pixels,
                            std::uint32_t type, int mix, bool singleThreaded, bool forceScalar,
                            bool* usedSimd) {
    if (pixels.isEmpty() || mix <= 0) {
        return 0;
    }
    const ConstImageView sourceView = view(source);
    const ImageView destinationView = view(destination);
    std::atomic_bool simdExecuted{false};
    const std::size_t jobs =
        parallelRows(pixels.height(), pixels.width(), singleThreaded, [&](int begin, int end) {
            if (!forceScalar && selectedSimdBackend() != SimdBackend::Scalar) {
                const bool executed =
                    type == 2
                        ? detail::grayscaleRectSimd(sourceView, destinationView, pixels.left(),
                                                    pixels.top() + begin, pixels.right() + 1,
                                                    pixels.top() + end, mix)
                        : detail::invertRectSimd(sourceView, destinationView, pixels.left(),
                                                 pixels.top() + begin, pixels.right() + 1,
                                                 pixels.top() + end, mix);
                if (executed) {
                    simdExecuted.store(true, std::memory_order_relaxed);
                    return;
                }
            }
            for (int localY = begin; localY < end; ++localY) {
                const int y = pixels.top() + localY;
                const auto* sourceLine = reinterpret_cast<const QRgb*>(
                    sourceView.data + static_cast<qsizetype>(y) * sourceView.stride);
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                for (int x = pixels.left(); x <= pixels.right(); ++x) {
                    const QRgb transformed = transformedColor(sourceLine[x], type);
                    destinationLine[x] =
                        mix == 255 ? transformed
                                   : blendPremultiplied(destinationLine[x], transformed, mix);
                }
            }
        });
    if (usedSimd != nullptr && simdExecuted.load(std::memory_order_relaxed)) {
        *usedSimd = true;
    }
    return jobs;
}

} // namespace

struct RenderWorkspace::PoolEntry {
    QImage storage;
    QImage::Format format = QImage::Format_Invalid;
    std::uint64_t lastUsed = 0;
    int lease = -1;
};

RenderWorkspace::RenderWorkspace(std::size_t retainedByteLimit)
    : m_retainedByteLimit(retainedByteLimit) {}

RenderWorkspace::~RenderWorkspace() = default;

void RenderWorkspace::releaseLease(PoolEntry*& entry, QImage& image) {
    image = {};
    if (entry != nullptr) {
        entry->lease = -1;
        entry->lastUsed = ++m_poolClock;
        entry = nullptr;
    }
}

QImage& RenderWorkspace::ensureImage(QImage& image, PoolEntry*& entry, int lease, const QSize& size,
                                     QImage::Format format, qreal dpr, bool* initiallyTransparent) {
    if (initiallyTransparent != nullptr)
        *initiallyTransparent = false;
    if (size.isEmpty() || m_failAllocationsForTests) {
        releaseLease(entry, image);
        return image;
    }
    const auto bucket = [](int value) { return ((std::max(1, value) + 63) / 64) * 64; };
    const QSize bucketSize =
        m_retainedByteLimit == 0 ? size : QSize(bucket(size.width()), bucket(size.height()));
    if (entry != nullptr && entry->storage.size() == bucketSize && entry->format == format) {
        ++m_diagnostics.scratchReuseCount;
    } else {
        releaseLease(entry, image);
        auto found = std::find_if(m_pool.begin(), m_pool.end(), [&](const PoolEntry& candidate) {
            return candidate.lease < 0 && candidate.format == format &&
                   candidate.storage.size() == bucketSize;
        });
        if (found == m_pool.end()) {
            QImage storage = snowCanvasAllocateImage(bucketSize, format);
            if (storage.isNull()) {
                return image;
            }
            // Large owned rasters start as zeroed VM pages. Small Qt heap images and
            // recycled entries must still be initialized by the renderer.
            if (initiallyTransparent != nullptr)
                *initiallyTransparent =
                    storage.sizeInBytes() >= qsizetype(snow::memory::kMappedPixelBufferMinimum);
            m_diagnostics.allocatedBytes += static_cast<std::size_t>(storage.sizeInBytes());
            m_pool.push_back(PoolEntry{std::move(storage), format, ++m_poolClock, lease});
            m_diagnostics.peakPoolBytes = std::max(m_diagnostics.peakPoolBytes, retainedBytes());
            entry = &m_pool.back();
        } else {
            entry = &*found;
            entry->lease = lease;
            entry->lastUsed = ++m_poolClock;
            ++m_diagnostics.scratchReuseCount;
        }
    }
    entry->lease = lease;
    entry->lastUsed = ++m_poolClock;
    image = QImage(entry->storage.bits(), size.width(), size.height(),
                   entry->storage.bytesPerLine(), format);
    image.setDevicePixelRatio(dpr);
    return image;
}

QImage& RenderWorkspace::argbScratchA(const QSize& size, qreal devicePixelRatio) {
    return ensureImage(m_argbA, m_argbAEntry, 0, size, QImage::Format_ARGB32_Premultiplied,
                       devicePixelRatio);
}

QImage& RenderWorkspace::argbScratchB(const QSize& size, qreal devicePixelRatio) {
    return ensureImage(m_argbB, m_argbBEntry, 1, size, QImage::Format_ARGB32_Premultiplied,
                       devicePixelRatio);
}

QImage& RenderWorkspace::sceneScratch(const QSize& size, qreal devicePixelRatio,
                                      bool* initiallyTransparent) {
    return ensureImage(m_scene, m_sceneEntry, 3, size, QImage::Format_ARGB32_Premultiplied,
                       devicePixelRatio, initiallyTransparent);
}

QImage& RenderWorkspace::preLayerScratch(const QSize& size, qreal devicePixelRatio) {
    return ensureImage(m_preLayer, m_preLayerEntry, 4, size, QImage::Format_ARGB32_Premultiplied,
                       devicePixelRatio);
}

QImage& RenderWorkspace::originalBackgroundScratch(const QSize& size, qreal devicePixelRatio) {
    return ensureImage(m_originalBackground, m_originalBackgroundEntry, 5, size,
                       QImage::Format_ARGB32_Premultiplied, devicePixelRatio);
}

QImage& RenderWorkspace::alphaScratch(const QSize& size, qreal devicePixelRatio) {
    return ensureImage(m_alpha, m_alphaEntry, 2, size, QImage::Format_Alpha8, devicePixelRatio);
}

snow::memory::PixelArray<QRgb>& RenderWorkspace::mosaicSampleScratch(std::size_t count) {
    if (m_mosaicSamples.capacity() < count) {
        const std::size_t previousCapacity = m_mosaicSamples.capacity();
        m_mosaicSamples.reserve(count);
        m_diagnostics.allocatedBytes +=
            (m_mosaicSamples.capacity() - previousCapacity) * sizeof(QRgb);
        m_diagnostics.peakPoolBytes = std::max(m_diagnostics.peakPoolBytes, retainedBytes());
    } else {
        ++m_diagnostics.scratchReuseCount;
    }
    m_mosaicSamples.resize(count);
    return m_mosaicSamples;
}

bool RenderWorkspace::ownsWritablePixels(QImage& image) {
    const std::array<QImage*, 6> leases{
        &m_argbA, &m_argbB, &m_scene, &m_preLayer, &m_originalBackground, &m_alpha};
    return !image.isNull() && std::any_of(leases.begin(), leases.end(), [&](QImage* lease) {
        return lease->data_ptr() == image.data_ptr();
    });
}

void RenderWorkspace::clear() {
    releaseLease(m_originalBackgroundEntry, m_originalBackground);
    releaseLease(m_argbAEntry, m_argbA);
    releaseLease(m_argbBEntry, m_argbB);
    releaseLease(m_sceneEntry, m_scene);
    releaseLease(m_preLayerEntry, m_preLayer);
    releaseLease(m_alphaEntry, m_alpha);
    m_pool.clear();
    snow::memory::PixelArray<QRgb>().swap(m_mosaicSamples);
    m_poolClock = 0;
    m_diagnostics = {};
}

void RenderWorkspace::finishFrame(bool releaseAll) {
    constexpr qsizetype kMaximumRetainedScratchBytes = 16 * 1024 * 1024;
    releaseLease(m_originalBackgroundEntry, m_originalBackground);
    releaseLease(m_argbAEntry, m_argbA);
    releaseLease(m_argbBEntry, m_argbB);
    releaseLease(m_sceneEntry, m_scene);
    releaseLease(m_preLayerEntry, m_preLayer);
    releaseLease(m_alphaEntry, m_alpha);
    if (releaseAll) {
        m_pool.clear();
        snow::memory::PixelArray<QRgb>().swap(m_mosaicSamples);
    } else {
        for (auto iterator = m_pool.begin(); iterator != m_pool.end();) {
            if (iterator->lease < 0 &&
                iterator->storage.sizeInBytes() > kMaximumRetainedScratchBytes) {
                iterator = m_pool.erase(iterator);
            } else {
                ++iterator;
            }
        }
        if (m_mosaicSamples.capacity() * sizeof(QRgb) >
            static_cast<std::size_t>(kMaximumRetainedScratchBytes)) {
            snow::memory::PixelArray<QRgb>().swap(m_mosaicSamples);
        }
        while (retainedBytes() > m_retainedByteLimit && !m_pool.empty()) {
            const auto victim = std::min_element(m_pool.begin(), m_pool.end(),
                                                 [](const PoolEntry& left, const PoolEntry& right) {
                                                     return left.lastUsed < right.lastUsed;
                                                 });
            m_pool.erase(victim);
        }
        if (retainedBytes() > m_retainedByteLimit) {
            snow::memory::PixelArray<QRgb>().swap(m_mosaicSamples);
        }
    }
    m_diagnostics.retainedBytes = retainedBytes();
}

const KernelDiagnostics& RenderWorkspace::diagnostics() const {
    return m_diagnostics;
}
void RenderWorkspace::resetDiagnostics() {
    m_diagnostics = {};
    m_diagnostics.peakPoolBytes = retainedBytes();
}

std::size_t RenderWorkspace::retainedBytes() const {
    std::size_t retained = m_mosaicSamples.capacity() * sizeof(QRgb);
    for (const PoolEntry& entry : m_pool) {
        retained += static_cast<std::size_t>(entry.storage.sizeInBytes());
    }
    return retained;
}

void RenderWorkspace::setAllocationFailureForTests(bool fail) {
    m_failAllocationsForTests = fail;
}

ConstImageView view(const QImage& image) {
    return {image.constBits(), image.width(), image.height(), image.bytesPerLine()};
}

ImageView view(QImage& image) {
    return {image.bits(), image.width(), image.height(), image.bytesPerLine()};
}

AlphaView alphaView(const QImage& image) {
    return {image.constBits(), image.width(), image.height(), image.bytesPerLine()};
}

SimdBackend selectedSimdBackend() {
    static const SimdBackend backend = [] {
#if defined(Q_PROCESSOR_ARM_64)
        return SimdBackend::Neon;
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        int registers[4]{};
        __cpuid(registers, 1);
        const bool osxsave = (registers[2] & (1 << 27)) != 0;
        const bool avx = (registers[2] & (1 << 28)) != 0;
        if (!osxsave || !avx || (_xgetbv(0) & 0x6) != 0x6) {
            return SimdBackend::Scalar;
        }
        __cpuidex(registers, 7, 0);
        return (registers[1] & (1 << 5)) != 0 ? SimdBackend::Avx2 : SimdBackend::Scalar;
#elif (defined(__x86_64__) || defined(__i386__)) && defined(__GNUC__)
        return __builtin_cpu_supports("avx2") ? SimdBackend::Avx2 : SimdBackend::Scalar;
#else
        return SimdBackend::Scalar;
#endif
    }();
    return backend;
}

const char* simdBackendName(SimdBackend backend) {
    switch (backend) {
    case SimdBackend::Avx2:
        return "avx2";
    case SimdBackend::Neon:
        return "neon";
    case SimdBackend::Scalar:
        return "scalar";
    }
    return "scalar";
}

int mosaicBlockPixels(const Parameters& parameters) {
    return qMax(1, qRound(parameters.logicalBlockSize * parameters.devicePixelRatio));
}

int samplingRadiusPixels(const Parameters& parameters) {
    if (parameters.type == 0) {
        // The sample is at the center of each rounded device-pixel block.
        return mosaicBlockPixels(parameters) / 2;
    }
    if (parameters.type == 1) {
        return makeGaussianBlurPlan(parameters).physicalSupportRadius;
    }
    if (parameters.type == 4) {
        return embossSamplingRadius(parameters);
    }
    return qMax(0, qCeil(parameters.logicalSamplingRadius * parameters.devicePixelRatio));
}

GaussianBlurPlan gaussianBlurPlan(const Parameters& parameters) {
    return makeGaussianBlurPlan(parameters);
}

bool GaussianBlurPlan::operator==(const GaussianBlurPlan& other) const {
    return reductionFactor == other.reductionFactor && passCount == other.passCount &&
           physicalSupportRadius == other.physicalSupportRadius &&
           std::equal(std::begin(radii), std::end(radii), std::begin(other.radii));
}

void apply(QImage& image, const Parameters& parameters, RenderWorkspace* workspace,
           const ExecutionOptions& options) {
    if (image.isNull() ||
        (parameters.type == 6 && normalizedStrength(parameters.strength) == 0.5)) {
        return;
    }
    if ((parameters.type == 2 || parameters.type == 3) &&
        normalizedStrengthMix(parameters.strength) == 0) {
        return;
    }
    if (image.format() != QImage::Format_ARGB32_Premultiplied) {
        QImage converted = snowCanvasConvertImage(image, QImage::Format_ARGB32_Premultiplied);
        if (converted.isNull()) {
            return;
        }
        image = std::move(converted);
    }
    const bool borrowedPixels = workspace != nullptr && workspace->ownsWritablePixels(image);
    if (!snowCanvasDetachImage(image, borrowedPixels)) {
        return;
    }
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    KernelDiagnostics& diagnostics = const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
    switch (parameters.type) {
    case 6:
        brightnessRect(image, image, {}, {}, image.rect(), parameters.strength, 255, workspace,
                       options);
        break;
    case 0:
        diagnostics.parallelJobs +=
            mosaic(image, parameters, activeWorkspace, options.singleThreaded);
        break;
    case 1:
        (void)blur(image, parameters, activeWorkspace, options);
        break;
    case 2:
    case 3: {
        bool usedSimd = false;
        diagnostics.parallelJobs +=
            colorEffect(image, parameters.type, normalizedStrengthMix(parameters.strength),
                        options.singleThreaded, options.forceScalar, &usedSimd);
        if (usedSimd) {
            diagnostics.backend = selectedSimdBackend();
        }
        break;
    }
    case 4: {
        // A published result must own its pixels independently of a workspace lease.
        const auto jobs = borrowedPixels
                              ? std::nullopt
                              : embossAdjacentRows(image, parameters, options.singleThreaded);
        if (jobs) {
            diagnostics.parallelJobs += *jobs;
            break;
        }
        const QImage source = image;
        if (!snowCanvasDetachImage(image)) {
            return;
        }
        diagnostics.parallelJobs +=
            embossRect(source, image, image.rect(), parameters, 255, options);
        break;
    }
    default:
        break;
    }
    if (workspace == nullptr) {
        localWorkspace.finishFrame(true);
    }
}

bool applyMasked(const QImage& source, QImage& destination, const QImage& mask,
                 const QRect& destinationPixels, const Parameters& parameters,
                 RenderWorkspace* workspace, const ExecutionOptions& options) {
    return applyMasked(source, destination, mask, QPoint(), destinationPixels, parameters,
                       workspace, options);
}

bool applyMasked(const QImage& source, QImage& destination, const QImage& mask,
                 const QPoint& maskOriginPixels, const QRect& destinationPixels,
                 const Parameters& parameters, RenderWorkspace* workspace,
                 const ExecutionOptions& options) {
    if (source.size() != destination.size() ||
        source.format() != QImage::Format_ARGB32_Premultiplied ||
        destination.format() != QImage::Format_ARGB32_Premultiplied ||
        mask.format() != QImage::Format_Alpha8) {
        return false;
    }
    const QRect pixels = destinationPixels.intersected(destination.rect());
    if (pixels.isEmpty()) {
        return true;
    }
    if (!QRect(maskOriginPixels, mask.size()).contains(pixels)) {
        return false;
    }
    if (parameters.type == 6) {
        return brightnessRect(source, destination, alphaView(mask), maskOriginPixels, pixels,
                              parameters.strength, 255, workspace, options);
    }
    const bool colorEffectType = parameters.type == 2 || parameters.type == 3;
    const int strengthMix = colorEffectType ? normalizedStrengthMix(parameters.strength) : 255;
    if (colorEffectType && strengthMix == 0) {
        return true;
    }
    QImage embossSource;
    if (parameters.type == 4 && source.constBits() == destination.constBits()) {
        embossSource = source;
    }
    if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                workspace->ownsWritablePixels(destination))) {
        return false;
    }
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    KernelDiagnostics& diagnostics = const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
    if (parameters.type == 1) {
        const bool succeeded =
            blurMasked(source, destination, alphaView(mask), maskOriginPixels, QRegion(pixels), -1,
                       parameters, activeWorkspace, options);
        if (workspace == nullptr) {
            localWorkspace.finishFrame(true);
        }
        return succeeded;
    }
    if (parameters.type == 4) {
        const QImage& sampledSource = embossSource.isNull() ? source : embossSource;
        diagnostics.parallelJobs += embossMaskedRect(sampledSource, destination, alphaView(mask),
                                                     maskOriginPixels, pixels, parameters, options);
        if (workspace == nullptr) {
            localWorkspace.finishFrame(true);
        }
        return true;
    }
    const ConstImageView sourceView = view(source);
    const ImageView destinationView = view(destination);
    const AlphaView maskView = alphaView(mask);
    if (parameters.type == 0) {
        diagnostics.parallelJobs +=
            mosaicRect(sourceView, destinationView, pixels, parameters, maskView, maskOriginPixels,
                       0, activeWorkspace, options);
        if (workspace == nullptr) {
            localWorkspace.finishFrame(true);
        }
        return true;
    }
    std::atomic_bool simdExecuted{false};
    const std::size_t jobs = parallelRows(
        pixels.height(), pixels.width(), options.singleThreaded, [&](int begin, int end) {
            if (colorEffectType && !options.forceScalar &&
                selectedSimdBackend() != SimdBackend::Scalar) {
                const bool executed =
                    parameters.type == 2
                        ? detail::grayscaleMaskedSimd(
                              sourceView, destinationView, maskView, maskOriginPixels.x(),
                              maskOriginPixels.y(), pixels.left(), pixels.top() + begin,
                              pixels.right() + 1, pixels.top() + end, strengthMix)
                        : detail::invertMaskedSimd(
                              sourceView, destinationView, maskView, maskOriginPixels.x(),
                              maskOriginPixels.y(), pixels.left(), pixels.top() + begin,
                              pixels.right() + 1, pixels.top() + end, strengthMix);
                if (executed) {
                    simdExecuted.store(true, std::memory_order_relaxed);
                    return;
                }
            }
            for (int localY = begin; localY < end; ++localY) {
                const int y = pixels.top() + localY;
                const auto* sourceLine = reinterpret_cast<const QRgb*>(
                    sourceView.data + static_cast<qsizetype>(y) * sourceView.stride);
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(y) * destinationView.stride);
                const auto* alphaLine =
                    maskView.data +
                    static_cast<qsizetype>(y - maskOriginPixels.y()) * maskView.stride;
                for (int x = pixels.left(); x <= pixels.right(); ++x) {
                    const int mix =
                        combineCoverage(alphaLine[x - maskOriginPixels.x()], strengthMix);
                    if (mix == 0) {
                        continue;
                    }
                    const QRgb from = sourceLine[x];
                    const QRgb to = transformedColor(from, parameters.type);
                    destinationLine[x] =
                        mix == 255 ? to : blendPremultiplied(destinationLine[x], to, mix);
                }
            }
        });
    diagnostics.parallelJobs += jobs;
    if (simdExecuted.load(std::memory_order_relaxed)) {
        diagnostics.backend = selectedSimdBackend();
    }
    if (workspace == nullptr) {
        localWorkspace.finishFrame(true);
    }
    return true;
}

bool applyMaskedSparse(const QImage& source, QImage& destination, const QImage& mask,
                       const QPoint& maskOriginPixels, const QRect& destinationPixels,
                       const std::vector<MaskSpan>& spans, const std::vector<QRect>& occupiedBlocks,
                       const Parameters& parameters, RenderWorkspace* workspace,
                       const ExecutionOptions& options) {
    if (source.size() != destination.size() ||
        source.format() != QImage::Format_ARGB32_Premultiplied ||
        destination.format() != QImage::Format_ARGB32_Premultiplied ||
        mask.format() != QImage::Format_Alpha8) {
        return false;
    }
    const QRect pixels = destinationPixels.intersected(destination.rect());
    if (pixels.isEmpty() || spans.empty()) {
        return true;
    }
    if (!QRect(maskOriginPixels, mask.size()).contains(pixels)) {
        return false;
    }
    if (parameters.type == 6) {
        for (const MaskSpan& span : spans) {
            const QRect row =
                QRect(span.beginX, span.y, span.endX - span.beginX, 1).intersected(pixels);
            if (!brightnessRect(source, destination, alphaView(mask), maskOriginPixels, row,
                                parameters.strength, 255, workspace, options)) {
                return false;
            }
        }
        return true;
    }
    const bool colorEffectType = parameters.type == 2 || parameters.type == 3;
    const int strengthMix = colorEffectType ? normalizedStrengthMix(parameters.strength) : 255;
    if (colorEffectType && strengthMix == 0) {
        return true;
    }

    QImage embossSource;
    if (parameters.type == 4 && source.constBits() == destination.constBits()) {
        embossSource = source;
    }
    if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                workspace->ownsWritablePixels(destination))) {
        return false;
    }
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    KernelDiagnostics& diagnostics = const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
    try {
        if (parameters.type == 1) {
            struct Cluster {
                QRegion blocks;
                QRect expandedBounds;
            };
            const int support = makeGaussianBlurPlan(parameters).physicalSupportRadius;
            std::vector<Cluster> clusters;
            for (const QRect& block : occupiedBlocks) {
                Cluster next{
                    QRegion(block),
                    block.adjusted(-support, -support, support, support),
                };
                for (std::size_t index = 0; index < clusters.size();) {
                    if (!clusters[index].expandedBounds.intersects(next.expandedBounds)) {
                        ++index;
                        continue;
                    }
                    next.blocks += clusters[index].blocks;
                    next.expandedBounds =
                        next.expandedBounds.united(clusters[index].expandedBounds);
                    clusters.erase(clusters.begin() + static_cast<std::ptrdiff_t>(index));
                    index = 0;
                }
                clusters.push_back(std::move(next));
            }
            bool succeeded = true;
            for (const Cluster& cluster : clusters) {
                QRegion sparseRegion;
                for (const MaskSpan& span : spans) {
                    if (span.y < pixels.top() || span.y > pixels.bottom()) {
                        continue;
                    }
                    const int begin = qMax(span.beginX, pixels.left());
                    const int end = qMin(span.endX, pixels.right() + 1);
                    if (begin >= end) {
                        continue;
                    }
                    const QRegion row =
                        cluster.blocks.intersected(QRegion(QRect(begin, span.y, end - begin, 1)));
                    sparseRegion += row;
                }
                if (sparseRegion.isEmpty()) {
                    continue;
                }
                succeeded = blurMasked(source, destination, alphaView(mask), maskOriginPixels,
                                       sparseRegion, -1, parameters, activeWorkspace, options) &&
                            succeeded;
                if (!succeeded) {
                    break;
                }
            }
            if (workspace == nullptr) {
                localWorkspace.finishFrame(true);
            }
            return succeeded;
        }

        const ConstImageView sourceView = view(source);
        const ImageView destinationView = view(destination);
        const AlphaView maskView = alphaView(mask);
        if (parameters.type == 0) {
            const MosaicGrid grid = mosaicGrid(source.size(), parameters);
            const int firstColumn = (pixels.left() - grid.firstX) / grid.block;
            const int lastColumn = (pixels.right() - grid.firstX) / grid.block;
            const int firstRow = (pixels.top() - grid.firstY) / grid.block;
            const int lastRow = (pixels.bottom() - grid.firstY) / grid.block;
            const int sampleColumnCount = lastColumn - firstColumn + 1;
            const int sampleRowCount = lastRow - firstRow + 1;
            snow::memory::PixelArray<QRgb>& samples =
                activeWorkspace.mosaicSampleScratch(static_cast<std::size_t>(sampleColumnCount) *
                                                    static_cast<std::size_t>(sampleRowCount));
            collectMosaicSamples(sourceView, grid, firstColumn, sampleColumnCount, firstRow,
                                 sampleRowCount, samples);
            for (const MaskSpan& span : spans) {
                if (span.y < pixels.top() || span.y > pixels.bottom()) {
                    continue;
                }
                const int begin = qMax(span.beginX, pixels.left());
                const int end = qMin(span.endX, pixels.right() + 1);
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(span.y) * destinationView.stride);
                const auto* alphaLine =
                    maskView.data +
                    static_cast<qsizetype>(span.y - maskOriginPixels.y()) * maskView.stride;
                const int sampleRow = (span.y - grid.firstY) / grid.block - firstRow;
                const std::size_t sampleOffset = static_cast<std::size_t>(sampleRow) *
                                                 static_cast<std::size_t>(sampleColumnCount);
                for (int x = begin; x < end; ++x) {
                    const int sampleColumn = (x - grid.firstX) / grid.block - firstColumn;
                    const QRgb sample =
                        samples[sampleOffset + static_cast<std::size_t>(sampleColumn)];
                    const int mix = alphaLine[x - maskOriginPixels.x()];
                    destinationLine[x] =
                        mix == 255 ? sample : blendPremultiplied(destinationLine[x], sample, mix);
                }
            }
            if (workspace == nullptr) {
                localWorkspace.finishFrame(true);
            }
            return true;
        }

        if (parameters.type == 4) {
            const QImage& sampledSource = embossSource.isNull() ? source : embossSource;
            const ConstImageView embossSourceView = view(sampledSource);
            const int samplingRadius = embossSamplingRadius(parameters);
            const EmbossResponse response(normalizedStrength(parameters.strength) *
                                          kEmbossStrengthScale);
            const bool useSimd = !options.forceScalar && selectedSimdBackend() == SimdBackend::Avx2;
            for (const MaskSpan& span : spans) {
                if (span.y < pixels.top() || span.y > pixels.bottom()) {
                    continue;
                }
                const int begin = qMax(span.beginX, pixels.left());
                const int end = qMin(span.endX, pixels.right() + 1);
                if (begin >= end) {
                    continue;
                }
                auto* destinationLine = reinterpret_cast<QRgb*>(
                    destinationView.data + static_cast<qsizetype>(span.y) * destinationView.stride);
                const auto* alphaLine =
                    maskView.data +
                    static_cast<qsizetype>(span.y - maskOriginPixels.y()) * maskView.stride;
                const EmbossRow row(embossSourceView, span.y, samplingRadius);
                row.renderSpan<true>(destinationLine, begin, end, response, alphaLine,
                                     maskOriginPixels.x(), 255, useSimd);
            }
            if (workspace == nullptr) {
                localWorkspace.finishFrame(true);
            }
            return true;
        }

        bool simdExecuted = false;
        const bool useSimd =
            colorEffectType && !options.forceScalar && selectedSimdBackend() != SimdBackend::Scalar;
        for (const MaskSpan& span : spans) {
            if (span.y < pixels.top() || span.y > pixels.bottom()) {
                continue;
            }
            const int begin = qMax(span.beginX, pixels.left());
            const int end = qMin(span.endX, pixels.right() + 1);
            if (begin >= end) {
                continue;
            }
            if (useSimd) {
                const bool executed =
                    parameters.type == 2
                        ? detail::grayscaleMaskedSimd(sourceView, destinationView, maskView,
                                                      maskOriginPixels.x(), maskOriginPixels.y(),
                                                      begin, span.y, end, span.y + 1, strengthMix)
                        : detail::invertMaskedSimd(sourceView, destinationView, maskView,
                                                   maskOriginPixels.x(), maskOriginPixels.y(),
                                                   begin, span.y, end, span.y + 1, strengthMix);
                if (executed) {
                    simdExecuted = true;
                    continue;
                }
            }
            const auto* sourceLine = reinterpret_cast<const QRgb*>(
                sourceView.data + static_cast<qsizetype>(span.y) * sourceView.stride);
            auto* destinationLine = reinterpret_cast<QRgb*>(
                destinationView.data + static_cast<qsizetype>(span.y) * destinationView.stride);
            const auto* alphaLine =
                maskView.data +
                static_cast<qsizetype>(span.y - maskOriginPixels.y()) * maskView.stride;
            for (int x = begin; x < end; ++x) {
                const int mix = combineCoverage(alphaLine[x - maskOriginPixels.x()], strengthMix);
                if (mix == 0) {
                    continue;
                }
                const QRgb to = transformedColor(sourceLine[x], parameters.type);
                destinationLine[x] =
                    mix == 255 ? to : blendPremultiplied(destinationLine[x], to, mix);
            }
        }
        if (simdExecuted) {
            diagnostics.backend = selectedSimdBackend();
        }
        if (workspace == nullptr) {
            localWorkspace.finishFrame(true);
        }
        return true;
    } catch (const std::bad_alloc&) {
        if (workspace == nullptr) {
            localWorkspace.finishFrame(true);
        }
        return false;
    }
}

bool applyRect(const QImage& source, QImage& destination, const QRect& destinationPixels,
               double opacity, const Parameters& parameters, RenderWorkspace* workspace,
               const ExecutionOptions& options) {
    const bool supported = parameters.type == 0 || parameters.type == 1 || parameters.type == 2 ||
                           parameters.type == 3 || parameters.type == 4 || parameters.type == 6;
    if (!supported || source.size() != destination.size() ||
        source.format() != QImage::Format_ARGB32_Premultiplied ||
        destination.format() != QImage::Format_ARGB32_Premultiplied) {
        return false;
    }
    const QRect pixels = destinationPixels.intersected(destination.rect());
    int mix = qBound(0, qRound(opacity * 255.0), 255);
    if (parameters.type == 2 || parameters.type == 3) {
        mix = combineCoverage(mix, normalizedStrengthMix(parameters.strength));
    }
    if (pixels.isEmpty() || mix == 0) {
        return true;
    }
    if (parameters.type == 6) {
        return brightnessRect(source, destination, {}, {}, pixels, parameters.strength, mix,
                              workspace, options);
    }
    QImage embossSource;
    if (parameters.type == 4 && source.constBits() == destination.constBits()) {
        embossSource = source;
    }
    if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                workspace->ownsWritablePixels(destination))) {
        return false;
    }
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    bool succeeded = true;
    if (parameters.type == 1) {
        succeeded = blurMasked(source, destination, {}, {}, QRegion(pixels), mix, parameters,
                               activeWorkspace, options);
    } else if (parameters.type == 0) {
        auto& diagnostics = const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
        diagnostics.parallelJobs += mosaicRect(view(source), view(destination), pixels, parameters,
                                               {}, {}, mix, activeWorkspace, options);
    } else if (parameters.type == 4) {
        KernelDiagnostics& diagnostics =
            const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
        const QImage& sampledSource = embossSource.isNull() ? source : embossSource;
        diagnostics.parallelJobs +=
            embossRect(sampledSource, destination, pixels, parameters, mix, options);
    } else {
        bool usedSimd = false;
        KernelDiagnostics& diagnostics =
            const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
        diagnostics.parallelJobs +=
            colorEffectRect(source, destination, pixels, parameters.type, mix,
                            options.singleThreaded, options.forceScalar, &usedSimd);
        if (usedSimd) {
            diagnostics.backend = selectedSimdBackend();
        }
    }
    if (workspace == nullptr) {
        localWorkspace.finishFrame(true);
    }
    return succeeded;
}

bool applyRegion(const QImage& source, QImage& destination, const QRegion& destinationPixels,
                 const Parameters& parameters, RenderWorkspace* workspace,
                 const ExecutionOptions& options) {
    const bool supported = parameters.type == 1 || parameters.type == 2 || parameters.type == 3 ||
                           parameters.type == 4 || parameters.type == 6;
    if (!supported || source.size() != destination.size() ||
        source.format() != QImage::Format_ARGB32_Premultiplied ||
        destination.format() != QImage::Format_ARGB32_Premultiplied) {
        return false;
    }
    const QRegion pixels = destinationPixels.intersected(destination.rect());
    if (pixels.isEmpty()) {
        return true;
    }
    const int colorMix = parameters.type == 2 || parameters.type == 3
                             ? normalizedStrengthMix(parameters.strength)
                             : 255;
    if (colorMix == 0) {
        return true;
    }
    if (parameters.type == 6) {
        for (const QRect& rect : pixels) {
            if (!brightnessRect(source, destination, {}, {}, rect, parameters.strength, 255,
                                workspace, options)) {
                return false;
            }
        }
        return true;
    }
    QImage embossSource;
    if (parameters.type == 4 && source.constBits() == destination.constBits()) {
        embossSource = source;
    }
    if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                workspace->ownsWritablePixels(destination))) {
        return false;
    }
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    bool succeeded = true;
    if (parameters.type == 1) {
        succeeded = blurMasked(source, destination, {}, {}, pixels, 255, parameters,
                               activeWorkspace, options);
    } else if (parameters.type == 4) {
        KernelDiagnostics& diagnostics =
            const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
        const QImage& sampledSource = embossSource.isNull() ? source : embossSource;
        for (const QRect& rect : pixels) {
            diagnostics.parallelJobs +=
                embossRect(sampledSource, destination, rect, parameters, 255, options);
        }
    } else {
        bool usedSimd = false;
        KernelDiagnostics& diagnostics =
            const_cast<KernelDiagnostics&>(activeWorkspace.diagnostics());
        for (const QRect& rect : pixels) {
            diagnostics.parallelJobs +=
                colorEffectRect(source, destination, rect, parameters.type, colorMix,
                                options.singleThreaded, options.forceScalar, &usedSimd);
        }
        if (usedSimd) {
            diagnostics.backend = selectedSimdBackend();
        }
    }
    if (workspace == nullptr) {
        localWorkspace.finishFrame(true);
    }
    return succeeded;
}

bool applyGaussianCrop(const QImage& source, QImage& destination, const QRect& sourceRect,
                       const Parameters& parameters, RenderWorkspace* workspace,
                       const ExecutionOptions& options) {
    const double physicalSigma =
        std::max(0.0, parameters.logicalSigma) * static_cast<double>(parameters.devicePixelRatio);
    const double maximumInteger = std::numeric_limits<int>::max();
    // The reduced three-box plan uses integer squared widths. Keep both those
    // intermediates and source-coordinate expansion representable before dispatch.
    const double maximumPhysicalSigma = (std::sqrt(maximumInteger / 3.0) - 2.0) * 32.0;
    const auto validGridCoordinate = [maximumInteger](qreal value) {
        return std::isfinite(value) && value > -maximumInteger && value < maximumInteger;
    };
    if (parameters.type != 1 || source.isNull() || destination.isNull() ||
        &source == &destination || source.format() != QImage::Format_ARGB32_Premultiplied ||
        destination.format() != QImage::Format_ARGB32_Premultiplied || sourceRect.isEmpty() ||
        !source.rect().contains(sourceRect) || destination.size() != sourceRect.size() ||
        !std::isfinite(parameters.strength) || !std::isfinite(parameters.logicalSigma) ||
        !std::isfinite(parameters.logicalSamplingRadius) ||
        !std::isfinite(parameters.devicePixelRatio) || parameters.devicePixelRatio <= 0.0 ||
        !std::isfinite(physicalSigma) || physicalSigma > maximumPhysicalSigma ||
        !validGridCoordinate(parameters.gridOriginInImage.x()) ||
        !validGridCoordinate(parameters.gridOriginInImage.y())) {
        return false;
    }
    const int support = makeGaussianBlurPlan(parameters).physicalSupportRadius;
    if (support > (std::numeric_limits<int>::max() - std::max(source.width(), source.height())) / 2)
        return false;
    RenderWorkspace localWorkspace(0);
    RenderWorkspace& activeWorkspace = workspace != nullptr ? *workspace : localWorkspace;
    try {
        const auto overlapsSource = [&] {
            const auto sourceStart = reinterpret_cast<std::uintptr_t>(source.constBits());
            const auto destinationStart = reinterpret_cast<std::uintptr_t>(destination.constBits());
            const auto sourceBytes = static_cast<std::uintptr_t>(source.sizeInBytes());
            const auto destinationBytes = static_cast<std::uintptr_t>(destination.sizeInBytes());
            return sourceStart <= destinationStart
                       ? destinationStart - sourceStart < sourceBytes
                       : sourceStart - destinationStart < destinationBytes;
        };
        if (destination.isDetached() && overlapsSource())
            return false;
        if (!snowCanvasDetachImage(destination, workspace != nullptr &&
                                                    workspace->ownsWritablePixels(destination)))
            return false;
        if (overlapsSource())
            return false;
        const bool succeeded =
            blurMasked(source, destination, {}, {}, QRegion(destination.rect()), 255, parameters,
                       activeWorkspace, options, sourceRect.topLeft());
        if (workspace == nullptr)
            localWorkspace.finishFrame(true);
        return succeeded;
    } catch (const std::bad_alloc&) {
        if (workspace == nullptr)
            localWorkspace.finishFrame(true);
        return false;
    }
}

void blendOverSource(QImage& filtered, const QImage& source, double opacity,
                     const ExecutionOptions& options, KernelDiagnostics* diagnostics) {
    if (filtered.size() != source.size() ||
        filtered.format() != QImage::Format_ARGB32_Premultiplied ||
        source.format() != QImage::Format_ARGB32_Premultiplied) {
        return;
    }
    const int mix = qBound(0, qRound(opacity * 256.0), 256);
    if (!snowCanvasDetachImage(filtered)) {
        return;
    }
    const std::size_t jobs = parallelRows(
        filtered.height(), filtered.width(), options.singleThreaded, [&](int begin, int end) {
            for (int y = begin; y < end; ++y) {
                auto* destination = reinterpret_cast<QRgb*>(filtered.scanLine(y));
                const auto* base = reinterpret_cast<const QRgb*>(source.constScanLine(y));
                for (int x = 0; x < filtered.width(); ++x) {
                    const QRgb from = base[x];
                    const QRgb to = destination[x];
                    const auto interpolate = [mix](int first, int second) {
                        const int scaled = (second - first) * mix;
                        return first + (scaled + (scaled >= 0 ? 128 : -128)) / 256;
                    };
                    const int alpha = interpolate(qAlpha(from), qAlpha(to));
                    destination[x] = qRgba(qMin(alpha, interpolate(qRed(from), qRed(to))),
                                           qMin(alpha, interpolate(qGreen(from), qGreen(to))),
                                           qMin(alpha, interpolate(qBlue(from), qBlue(to))), alpha);
                }
            }
        });
    if (diagnostics != nullptr) {
        diagnostics->parallelJobs += jobs;
        diagnostics->copiedBytes += static_cast<std::size_t>(filtered.sizeInBytes()) +
                                    static_cast<std::size_t>(source.sizeInBytes());
    }
}

} // namespace snow_canvas_filter_render
