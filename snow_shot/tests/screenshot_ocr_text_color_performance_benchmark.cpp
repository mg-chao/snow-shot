#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPainter>

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>

namespace {
constexpr int runs = 20;
using Timings = std::array<double, runs>;

void printTimings(Timings values) {
    std::sort(values.begin(), values.end());
    std::printf(",%.4f,%.4f", (values[9] + values[10]) / 2, values[18]);
}

bool measure(const QImage& image, const ScreenshotOcrPresentation& base, const char* scenario,
             QColor ink, QColor fill, QColor alternateFill = {}) {
    Timings text{}, cachedText{}, background{}, cachedBackground{}, changedInk{}, combined{};
    for (int run = -3; run < runs; ++run) {
        auto result = base;
        QElapsedTimer timer;
        const auto time = [&](auto& timings, auto prepare) {
            timer.start();
            prepare();
            const auto ns = timer.nsecsElapsed();
            if (run >= 0)
                timings[static_cast<std::size_t>(run)] = static_cast<double>(ns) / 1e6;
        };
        const auto prepareText = [&] {
            prepareScreenshotOcrTextColors(result, image, image.rect());
        };
        const auto prepareFill = [&] {
            prepareScreenshotOcrFillColors(result, image, image.rect(), true);
        };
        time(text, prepareText);
        time(background, prepareFill);
        if (run >= 0) {
            const auto index = static_cast<std::size_t>(run);
            combined[index] = text[index] + background[index];
        }
        time(cachedText, prepareText);
        time(cachedBackground, prepareFill);
        for (const auto& line : std::as_const(result.lines)) {
            if (line.sourceTextColor != ink || !line.backgroundFillColor.isValid() ||
                (line.backgroundFillColor != fill && line.backgroundFillColor != alternateFill)) {
                std::fprintf(stderr, "Unexpected ink or fill in %s (%lld lines)\n", scenario,
                             static_cast<long long>(base.lines.size()));
                return false;
            }
        }
        result.lines.front().sourceTextColor = ink.isValid() ? QColor() : QColor(Qt::white);
        time(changedInk, prepareFill);
    }
    const auto count = static_cast<long long>(base.lines.size());
    std::printf("%d,%d,%lld,%s,%lld", image.width(), image.height(), count, scenario,
                ink.isValid() ? count : 0LL);
    for (const auto& timings :
         {text, cachedText, background, cachedBackground, changedInk, combined})
        printTimings(timings);
    std::puts("");
    std::fflush(stdout);
    return true;
}

enum class Caption { Dense, Split, Patch, Blank };

bool measureCaptions(Caption caption, const char* name) {
    QImage image(3840, 2160, QImage::Format_ARGB32_Premultiplied);
    const QColor dark(35, 22, 25), light(174, 148, 127);
    image.fill(dark);
    QPainter painter(&image);
    ScreenshotOcrPresentation base;
    for (int i = 0; i < 500; ++i) {
        const int x = i % 10 * 384 + 12;
        const int y = i / 10 * 43 + 8;
        ScreenshotOcrLine line;
        const QRectF box(x, y, 360, 24);
        line.quad = {box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft()};
        base.lines.push_back(line);
        if (caption != Caption::Dense)
            painter.fillRect(x + 180, y - 8, 190, 40, light);
        if (caption == Caption::Dense) {
            for (int offset = 0; offset < 360; offset += 12) {
                const int value = 251 + offset % 5;
                painter.fillRect(x + offset, y + 1, 9, 22, QColor(value, value, value));
            }
        } else if (caption == Caption::Split) {
            for (int offset = 4; offset < 356; offset += 11)
                painter.fillRect(x + offset, y + 3, 6, 18, Qt::white);
        } else if (caption == Caption::Patch) {
            painter.fillRect(x, y, 120, 24, Qt::white);
        }
    }
    painter.end();
    const bool hasInk = caption == Caption::Dense || caption == Caption::Split;
    return measure(image, base, name, hasInk ? QColor(Qt::white) : QColor(), dark,
                   caption == Caption::Dense ? QColor() : light);
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    std::puts("width,height,lines,scenario,accepted,cold_median_ms,cold_p95_ms,cached_median_ms,"
              "cached_p95_ms,fill_median_ms,fill_p95_ms,cached_fill_median_ms,cached_fill_p95_ms,"
              "one_ink_change_median_ms,one_ink_change_p95_ms,combined_median_ms,combined_p95_ms");
    for (const QSize size : {QSize(1920, 1080), QSize(3840, 2160)}) {
        for (const int count : {100, 500, 1000}) {
            for (const bool rotated : {false, true}) {
                QImage image(size, QImage::Format_RGB32);
                image.fill(Qt::white);
                ScreenshotOcrPresentation base;
                QPainter painter(&image);
                const qreal cellWidth = size.width() / 5.0;
                const qreal cellHeight = size.height() / static_cast<qreal>((count + 4) / 5);
                for (int i = 0; i < count; ++i) {
                    const qreal width = cellWidth - 12;
                    const qreal height = std::min(24.0, cellHeight - 2);
                    QTransform transform;
                    transform.translate((i % 5) * cellWidth + 5, (i / 5) * cellHeight + 1);
                    if (rotated)
                        transform.shear(0, height * 0.15 / width);
                    ScreenshotOcrLine line;
                    line.quad =
                        transform.map(QPolygonF{{0, 0}, {width, 0}, {width, height}, {0, height}});
                    base.lines.push_back(line);
                    painter.save();
                    painter.setTransform(transform);
                    for (int x = 3; x < static_cast<int>(width) - 4; x += 9)
                        painter.fillRect(QRectF(x, 1, 2, height - 2), QColor(26, 13, 171));
                    painter.restore();
                }
                painter.end();
                if (!measure(image, base, rotated ? "skewed" : "flat", QColor(26, 13, 171),
                             Qt::white))
                    return 1;
            }
        }
    }
    if (!measureCaptions(Caption::Dense, "dense") || !measureCaptions(Caption::Split, "split") ||
        !measureCaptions(Caption::Patch, "split-patch") ||
        !measureCaptions(Caption::Blank, "split-blank"))
        return 1;
}
