// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_draw_qt/snow_canvas_image.h"
#include <QImage>
#include <QScopeGuard>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <functional>
#include <new>

namespace snow_shot::presentation::crop {

// Never queue work behind a caller that may itself be a pool worker. Only
// the caller polls cancellation. A failed chunk invalidates the whole raster.
template <typename Process>
bool runChunks(QThreadPool& pool, int workers, int chunks, const std::function<bool()>& cancelled,
               Process process) {
    std::atomic<int> next = 0;
    std::atomic<bool> failed = false;
    const auto stop = [&] {
        failed.store(true, std::memory_order_relaxed);
        next.store(chunks, std::memory_order_relaxed);
    };
    const auto consume = [&](bool caller) {
        for (;;) {
            if (caller && cancelled && cancelled())
                return stop();
            const int chunk = next.fetch_add(1, std::memory_order_relaxed);
            if (chunk >= chunks)
                return;
            process(chunk);
        }
    };
    QSemaphore finished;
    const auto helper = [&] {
        const auto release = qScopeGuard([&] { finished.release(); });
        try {
            consume(false);
        } catch (...) {
            // A pool task cannot unwind into the calling export or preview.
            stop();
        }
    };
    int pending = 0;
    {
        const auto join = qScopeGuard([&] { finished.acquire(pending); });
        try {
            while (pending + 1 < workers && pool.tryStart(helper))
                ++pending;
            consume(true);
        } catch (const std::bad_alloc&) {
            stop();
        }
    }
    // A helper may fail after the caller has exhausted the queue.
    return !failed.load(std::memory_order_relaxed);
}

template <typename Process>
bool forRanges(int count, int grain, bool parallel, const std::function<bool()>& cancelled,
               Process process) {
    const int chunks = 1 + (count - 1) / grain;
    const int workers =
        !parallel ? 1 : std::clamp(QThread::idealThreadCount() / 2, 1, std::min(8, chunks));
    return runChunks(*QThreadPool::globalInstance(), workers, chunks, cancelled, [&](int chunk) {
        const int first = chunk * grain;
        process(first, first + std::min(grain, count - first));
    });
}

template <typename Copy>
bool copyRows(QImage& result, const std::function<bool()>& cancelled, Copy copy) {
    const int height = result.height();
    const auto stride = result.bytesPerLine();
    auto* pixels = result.bits();
    if (!pixels)
        return false;
    constexpr qsizetype chunkBytes = 1024 * 1024;
    // Narrow preview columns have short rows. Group enough of them to avoid
    // scheduling hundreds of tiny writes, keeping cancellation polls frequent.
    const int rows =
        static_cast<int>(std::clamp<qsizetype>(chunkBytes / stride, 1, cancelled ? 64 : 512));
    return forRanges(
        height, rows, result.sizeInBytes() >= 2 * chunkBytes, cancelled,
        [&](int first, int end) { copy(pixels + first * stride, stride, first, end); });
}

// Opaque grayscale and RGB channels expand exactly to the matching alpha
// format. Keep palette and other layout conversions in snowCanvasConvertImage.
using ConvertSpan = void (*)(uchar*, const uchar*, int);
inline ConvertSpan directConversion(QImage::Format source, QImage::Format destination) {
    if (source == QImage::Format_Grayscale16 &&
        destination == QImage::Format_RGBA64_Premultiplied) {
        return [](uchar* bytes, const uchar* in, int count) {
            auto* out = reinterpret_cast<QRgba64*>(bytes);
            const auto* gray = reinterpret_cast<const quint16*>(in);
            for (int i = 0; i < count; ++i)
                out[i] = QRgba64::fromRgba64(gray[i], gray[i], gray[i], 65535);
        };
    }
    if (destination != QImage::Format_ARGB32_Premultiplied)
        return nullptr;
    switch (source) {
    case QImage::Format_RGB888:
        return [](uchar* bytes, const uchar* in, int count) {
            auto* out = reinterpret_cast<QRgb*>(bytes);
            for (int i = 0; i < count; ++i, in += 3)
                out[i] = qRgb(in[0], in[1], in[2]);
        };
    case QImage::Format_BGR888:
        return [](uchar* bytes, const uchar* in, int count) {
            auto* out = reinterpret_cast<QRgb*>(bytes);
            for (int i = 0; i < count; ++i, in += 3)
                out[i] = qRgb(in[2], in[1], in[0]);
        };
    case QImage::Format_Grayscale8:
        return [](uchar* bytes, const uchar* in, int count) {
            auto* out = reinterpret_cast<QRgb*>(bytes);
            for (int i = 0; i < count; ++i)
                out[i] = qRgb(in[i], in[i], in[i]);
        };
    default:
        return nullptr;
    }
}

// Read-only view shared by the workers copying a preview tile or retained pixels.
// The uncommon formats are copied unchanged and converted by Qt afterwards.
struct PixelSource {
    const QImage& image;
    QImage::Format format;
    ConvertSpan convert = directConversion(image.format(), format);
    qsizetype bytes = image.depth() / 8;
    qsizetype stride = image.bytesPerLine();
    const uchar* data = image.constBits();

    QImage allocate(QSize size) const {
        // Let Qt propagate the converted format's metadata on a single pixel.
        const auto model = convert ? image.copy(0, 0, 1, 1).convertToFormat(format) : image;
        auto result = snowCanvasAllocateImageLike(model, size);
        if (image.format() == QImage::Format_RGB32 &&
            format == QImage::Format_ARGB32_Premultiplied && !result.reinterpretAsFormat(format))
            return {};
        return result;
    }

    void copySpan(uchar* out, const uchar* in, int count) const {
        if (convert)
            convert(out, in, count);
        else
            std::memcpy(out, in, static_cast<std::size_t>(count * bytes));
    }

    void copyRect(uchar* out, qsizetype outStride, const QRect& area) const {
        if (area.isEmpty())
            return;
        const auto* start = data + area.top() * stride + area.left() * bytes;
        if (!convert && stride == outStride && area.width() * bytes == stride) {
            std::memcpy(out, start, static_cast<std::size_t>(area.height() * stride));
            return;
        }
        for (int row = 0; row < area.height(); ++row)
            copySpan(out + row * outStride, start + row * stride, area.width());
    }
};

} // namespace snow_shot::presentation::crop
