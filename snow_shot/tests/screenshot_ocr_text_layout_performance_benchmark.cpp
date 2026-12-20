#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrtranslationspace.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>

namespace {
using snow_shot::presentation::TranslationFitter;

// Measure reflow of an individual streaming paragraph separately from grid throughput.
// Each fit starts without cached measurements, but shares the immutable page scan.
void benchmarkLongTranslation(const QFont& font) {
    QImage image(1024, 600, QImage::Format_RGB32);
    image.fill(Qt::white);
    ScreenshotOcrLine line;
    line.quad = {{50, 60}, {350, 60}, {350, 120}, {50, 120}};
    line.sourceLineQuads = {{{50, 60}, {350, 60}, {350, 84}, {50, 84}},
                            {{50, 96}, {350, 96}, {350, 120}, {50, 120}}};
    line.paragraph = true;
    line.smartMergeTranslation = true;
    line.fontSizeCapRatio = 0.33;
    line.sourceTextColor = Qt::black;
    line.textState = ScreenshotOcrTextState::StreamingTranslation;
    const auto space =
        snow_shot::presentation::analyzeTranslationSpace(image, image.rect(), {line});
    for (int repeats : {8, 12, 16}) {
        line.text =
            QStringLiteral("Show extended information about this setting. ").repeated(repeats);
        std::array<double, 5> layoutTimes;
        std::array<double, 5> placementTimes;
        qreal original = 0;
        qreal expanded = 0;
        for (int run = -1; run < 5; ++run) {
            QElapsedTimer timer;
            ScreenshotOcrTextLayout layout;
            QTransform transform;
            timer.start();
            if (!configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                  &original))
                std::abort();
            const auto layoutNs = timer.nsecsElapsed();
            timer.restart();
            const auto rects = TranslationFitter(space).fit({line}, font, Qt::black, {0});
            const auto placementNs = timer.nsecsElapsed();
            auto placed = line;
            placed.translationRect = rects.value(0);
            if (!configureScreenshotOcrTextLayout(layout, placed, {}, font, Qt::black, {},
                                                  &transform, &expanded) ||
                expanded <= original)
                std::abort();
            if (run >= 0) {
                layoutTimes[static_cast<std::size_t>(run)] = static_cast<double>(layoutNs) / 1e6;
                placementTimes[static_cast<std::size_t>(run)] =
                    static_cast<double>(placementNs) / 1e6;
            }
        }
        std::sort(layoutTimes.begin(), layoutTimes.end());
        std::sort(placementTimes.begin(), placementTimes.end());
        std::printf("paragraph,%lld_chars,layout_median_ms=%.3f,placement_median_ms=%.3f,original_"
                    "px=%.2f,expanded_px=%.2f\n",
                    static_cast<long long>(line.text.size()), layoutTimes[2], placementTimes[2],
                    original, expanded);
    }
}

void benchmarkPlacement(QSize size, int count, const QFont& font) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(Qt::white);
    ScreenshotOcrPresentation source;
    const int columns = count == 20 ? 5 : 20;
    const qreal dx = size.width() / qreal(columns);
    const qreal dy = size.height() / qreal(count / columns);
    for (int i = 0; i < count; ++i) {
        ScreenshotOcrLine line;
        const QRectF box((i % columns) * dx + 4, (i / columns) * dy + 4, dx * 0.6, 22);
        line.quad = {box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft()};
        line.fontSizeCapRatio = 0.75;
        line.smartMergeTranslation = true;
        source.lines.append(line);
    }
    source.prepareForRendering();
    source.translationSpace =
        snow_shot::presentation::analyzeTranslationSpace(image, image.rect(), source.lines);
    const auto translation = QStringLiteral("Show extended information about this setting");
    auto ready = source;
    for (int i = 0; i < count - 1; ++i)
        ready.setLineText(i, i % 2 == 0 ? translation : QStringLiteral("OK"),
                          ScreenshotOcrTextState::Translated);
    TranslationFitter settled(source.translationSpace);
    const auto initial = settled.fit(ready.lines, font, Qt::black, {count - 1});
    (void)ready.applyTranslationRects(initial);
    QImage preview(size, QImage::Format_RGB32);
    preview.fill(Qt::white);
    const auto paint = [&](const ScreenshotOcrLine& line) {
        ScreenshotOcrTextLayout layout;
        QTransform transform;
        if (!configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform))
            std::abort();
        QPainter painter(&preview);
        painter.setTransform(transform);
        layout.paint(&painter);
    };
    std::array<std::array<double, 20>, 5> samples;
    qsizetype moved = 0;
    for (int run = -1; run < 20; ++run) {
        QElapsedTimer timer;
        timer.start();
        auto overlay = source;
        const auto record = [&](std::size_t stage) {
            if (run >= 0)
                samples[stage][static_cast<std::size_t>(run)] =
                    static_cast<double>(timer.nsecsElapsed()) / 1e6;
            timer.restart();
        };
        record(0);
        TranslationFitter fitter(source.translationSpace);
        const QSet<int> pending{0};
        overlay.setLineText(0, translation, ScreenshotOcrTextState::StreamingTranslation);
        // While the scan is in flight, the first update can already paint in the OCR box.
        paint(overlay.lines.at(0));
        record(1);
        moved += overlay.applyTranslationRects(fitter.fit(overlay.lines, font, Qt::black, pending))
                     .size();
        paint(overlay.lines.at(0));
        record(2);
        overlay.setLineText(0, translation + u'.', ScreenshotOcrTextState::StreamingTranslation);
        moved += overlay.applyTranslationRects(fitter.fit(overlay.lines, font, Qt::black, pending))
                     .size();
        record(3);
        // Each sample starts with the same first 499 (or 19) translations settled.
        overlay = ready;
        // Alternate the final response to exercise a real cache miss in every sample.
        const auto finalText = run % 2 == 0 ? QStringLiteral("OK") : QStringLiteral("Cancel");
        timer.restart();
        overlay.setLineText(count - 1, finalText, ScreenshotOcrTextState::Translated);
        moved += overlay.applyTranslationRects(settled.fit(overlay.lines, font, Qt::black)).size();
        record(4);
    }
    std::printf("placement,%dx%d,%d", size.width(), size.height(), count);
    std::size_t index = 0;
    for (const char* name : {"cached", "first_paint", "fit_paint", "change", "settle"}) {
        auto& durations = samples[index++];
        std::sort(durations.begin(), durations.end());
        std::printf(",%s_median_ms=%.4f,%s_p95_ms=%.4f", name, (durations[9] + durations[10]) / 2,
                    name, durations[18]);
    }
    std::printf(",moved=%lld\n", static_cast<long long>(moved));
    std::fflush(stdout);
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    const QFont font = QGuiApplication::font();
    benchmarkLongTranslation(font);
    for (bool paragraph : {false, true}) {
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Recognized text with natural spacing and descenders Agyp");
        line.quad = {{0, 0}, {800, 0}, {800, 30}, {0, 30}};
        if (paragraph) {
            line.text = line.text.repeated(3);
            line.paragraph = true;
            line.quad = {{0, 0}, {800, 0}, {800, 120}, {0, 120}};
            for (int row = 0; row < 3; ++row) {
                const qreal y = row * 45;
                line.sourceLineQuads.push_back({{0, y}, {800, y}, {800, y + 30}, {0, y + 30}});
            }
        }
        std::array<double, 3> milliseconds;
        qreal checksum = 0;
        for (int run = -1; run < 3; ++run) {
            QElapsedTimer timer;
            timer.start();
            for (int index = 0; index < 500; ++index) {
                ScreenshotOcrTextLayout layout;
                QTransform transform;
                qreal size = 0;
                if (!configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {},
                                                      &transform, &size))
                    return 1;
                checksum += size;
            }
            if (run >= 0)
                milliseconds[static_cast<std::size_t>(run)] =
                    static_cast<double>(timer.nsecsElapsed()) / 1e6;
        }
        std::sort(milliseconds.begin(), milliseconds.end());
        std::printf("%s,500_layouts,median_ms=%.3f,min_ms=%.3f,max_ms=%.3f,checksum=%.3f\n",
                    paragraph ? "source_rows" : "single_line", milliseconds[1], milliseconds[0],
                    milliseconds[2], checksum);
    }
    for (const QSize size : {QSize(1920, 1080), QSize(3840, 2160)})
        for (const int count : {20, 500})
            benchmarkPlacement(size, count, font);
}
