// SPDX-License-Identifier: GPL-3.0-or-later
#include "directcapturepixels.h"
#include "snowimageqtcodec.h"
#include "snow_shot/presentation/screenshotcursorlayers.h"

#include <QElapsedTimer>
#include <algorithm>
#include <array>
#include <iostream>
#include <string_view>

namespace {
using namespace snow_shot;
using namespace snow_shot::presentation;

// Measure preparation and one sequential encoder pass. The native input is held by history
// throughout. Keep compression and OS capture latency out of the comparison.
bool measure(QSize size) {
    QImage clean(size, QImage::Format_RGB32);
    clean.fill(Qt::red);
    QImage pointer(32, 32, clean.format());
    pointer.fill(QColor(127, 0, 128));
    const auto origin = clean.rect().center();
    const ScreenshotCursorPatch cursor{pointer, QRect(origin, pointer.size())};
    constexpr int batch = 32;
    const qsizetype stride = clean.bytesPerLine();
    QByteArray buffer(stride * batch, Qt::Uninitialized);
    auto* bytes = reinterpret_cast<uchar*>(buffer.data());
    constexpr size_t samples = 50;
    std::array<double, samples> copied{}, streamed{};
    for (size_t i = 0; i < samples + 5; ++i) {
        // Alternate order to balance warm caches.
        for (const bool stream : {i % 2 == 0, i % 2 != 0}) {
            QElapsedTimer timer;
            timer.start();
            const auto rows = stream ? directCaptureRows(clean, cursor)
                                     : image_codec::srgbRowSource(cursor.composited(clean));
            if (!rows.isValid())
                return false;
            for (int y = 0; y < size.height(); y += batch) {
                const int count = std::min(batch, size.height() - y);
                if (!rows.readRows(y, count, stride, bytes, buffer.size()))
                    return false;
                if (origin.y() >= y && origin.y() < y + count) {
                    const auto* pixel = bytes + (origin.y() - y) * stride + origin.x() * 4;
                    if (pixel[0] != 127 || pixel[2] != 128 || pixel[3] != 255)
                        return false;
                }
            }
            if (i >= 5)
                (stream ? streamed : copied)[i - 5] = double(timer.nsecsElapsed()) / 1e6;
        }
    }
    std::sort(copied.begin(), copied.end());
    std::sort(streamed.begin(), streamed.end());
    std::cout << size.width() << 'x' << size.height()
              << " median_ms full_copy=" << copied[samples / 2] << " rows=" << streamed[samples / 2]
              << " native_bytes=" << clean.sizeInBytes() << '\n';
    return clean.pixelColor(origin) == QColor(Qt::red);
}
// Measure cursor preparation separately from the final canvas render.
bool measureCursorScaling() {
    QImage clean(3840, 2160, QImage::Format_RGB32);
    clean.fill(Qt::red);
    QImage pointer(32, 32, clean.format());
    pointer.fill(QColor(127, 0, 128));
    const ScreenshotCursorPatch cursor{pointer, QRect(clean.rect().center(), pointer.size())};
    for (double factor : {0.5, 0.75, 1.5, 2.0, 3.0}) {
        const auto output = clean.size() * factor;
        std::array<double, 21> samples{};
        qsizetype stripBytes = 0;
        for (size_t i = 0; i < samples.size() + 3; ++i) {
            QElapsedTimer timer;
            timer.start();
            const auto layers =
                screenshotImageLayers(clean, clean.rect(), cursor, true, clean.rect(), output);
            const auto elapsed = timer.nsecsElapsed();
            if (layers.isEmpty())
                return false;
            const auto& strip = layers.back();
            const auto origin =
                cursor.pixelRect.topLeft() - strip.imageCanvasRect.topLeft().toPoint();
            stripBytes = strip.image.sizeInBytes();
            if (stripBytes >= clean.sizeInBytes() ||
                strip.image.pixelColor(origin) != QColor(127, 0, 128))
                return false;
            if (i >= 3)
                samples[i - 3] = double(elapsed) / 1000;
        }
        std::sort(samples.begin(), samples.end());
        std::cout << "3840x2160 cursor=32x32 scale=" << factor
                  << " median_us=" << samples[samples.size() / 2] << " strip_bytes=" << stripBytes
                  << '\n';
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--scaling-only")
        return measureCursorScaling() ? 0 : 1;
    return measure({1920, 1080}) && measure({3840, 2160}) && measureCursorScaling() ? 0 : 1;
}
