#pragma once

#include <QSize>
#include <QtMath>
#include <cmath>

namespace snow_shot::presentation {
// Exports can stream rows. Pins and flat callers need a complete raster. Documents
// must keep the cursor available for later edits, even when initially hidden.
enum class DirectCaptureOutput { Export, Image, EditableDocument };

[[nodiscard]] inline bool validDirectCaptureScale(double scale) {
    return std::isfinite(scale) && scale >= 0.1 && scale <= 4.0;
}

[[nodiscard]] inline QSize directCaptureScaledSize(QSize size, double scale) {
    return {qMax(1, qRound(size.width() * scale)), qMax(1, qRound(size.height() * scale))};
}

// Native preparation supplies the actual raster shape before allocating it.
// Check both extents against the document source limit. Only flat images hold
// the native and scaled rasters at the same time during acquisition.
[[nodiscard]] inline qint64
directCapturePeakRasterBytes(QSize size, double scale,
                             DirectCaptureOutput output = DirectCaptureOutput::Image) {
    if (!validDirectCaptureScale(scale))
        return -1;
    const auto rasterBytes = [](QSize size) -> qint64 {
        const qint64 pixels = static_cast<qint64>(size.width()) * size.height();
        return size.width() > 0 && size.height() > 0 && pixels <= 64000000 ? pixels * 8 : -1;
    };
    const auto native = rasterBytes(size);
    if (native < 0)
        return -1;
    const auto scaled =
        scale == 1.0
            ? 0
            : rasterBytes(QSize(qCeil(size.width() * scale), qCeil(size.height() * scale)));
    if (scaled < 0)
        return -1;
    return output == DirectCaptureOutput::Image ? native + scaled : native;
}
} // namespace snow_shot::presentation
