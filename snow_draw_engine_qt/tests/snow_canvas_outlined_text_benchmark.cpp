#include "snow_canvas_outlined_text_fixture.h"

#include <QElapsedTimer>
#include <algorithm>
#include <iostream>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    outlined_text_fixture::installFonts();
    using namespace snow_canvas_text_render;
    std::cout << "scenario,renderer,p50_ms,p95_ms,settle_ms,peak_retained_bytes\n";
    for (const QString operation : {QStringLiteral("move"), QStringLiteral("scale_rotate"),
                                    QStringLiteral("width"), QStringLiteral("typing")}) {
        for (const bool retained : {false, true}) {
            outlined_text_fixture::Fixture f;
            f.lines.append(QStringLiteral("Another shaped line 中文"));
            f.lines.append(QStringLiteral("Type here"));
            f.updateText();
            f.item.stroke_width = 6;
            PaintCache cache;
            auto* active = retained ? &cache : nullptr;
            f.frame(active);
            std::vector<double> times;
            std::size_t peak = cache.statistics().retainedBytes;
            for (int i = 0; i < 60; ++i) {
                if (operation == "move")
                    f.position += QPointF(0.7, 0.25);
                if (operation == "scale_rotate") {
                    f.zoom = 0.9 + 0.006 * i;
                    f.angle = i * 0.31;
                }
                if (operation == "width")
                    f.item.stroke_width = 2 + (i % 21) * 0.5;
                if (operation == "typing") {
                    f.lines.last() = QStringLiteral("Type here 编辑 %1").arg(i);
                    f.updateText();
                }
                const auto quality = (operation == "move" || operation == "scale_rotate")
                                         ? PaintQuality::Transform
                                         : PaintQuality::Edit;
                QElapsedTimer timer;
                timer.start();
                f.frame(active, quality);
                times.push_back(timer.nsecsElapsed() * 1e-6);
                peak = qMax(peak, cache.statistics().retainedBytes);
            }
            QElapsedTimer timer;
            timer.start();
            do {
                cache.takeRefinementBounds();
                f.frame(active);
            } while (cache.hasPendingRefinement());
            const auto settle = timer.nsecsElapsed() * 1e-6;
            std::sort(times.begin(), times.end());
            std::cout << operation.toStdString() << ',' << (retained ? "retained" : "native") << ','
                      << times[30] << ',' << times[56] << ',' << settle << ',' << peak << '\n';
        }
    }
}
