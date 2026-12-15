#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"

#include <QCoreApplication>
#include <QPainter>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

namespace {
int failures = 0;
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        ++failures;
    }
}

QPolygonF quad(const QRectF& bounds) {
    return {bounds.topLeft(), bounds.topRight(), bounds.bottomRight(), bounds.bottomLeft()};
}

ScreenshotOcrPresentation presentation(const QRectF& bounds = QRectF(20, 20, 360, 24)) {
    ScreenshotOcrPresentation result;
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Colored source text");
    line.quad = quad(bounds);
    result.lines.push_back(line);
    return result;
}

QColor blend(QColor foreground, QColor background, int coverage) {
    const auto channel = [&](int f, int b) { return (f * coverage + b * (255 - coverage)) / 255; };
    return {channel(foreground.red(), background.red()),
            channel(foreground.green(), background.green()),
            channel(foreground.blue(), background.blue())};
}

void strokes(QPainter& painter, QColor foreground, QColor background, int start = 24, int end = 376,
             int thickness = 3) {
    for (int x = start; x < end; x += 11) {
        painter.fillRect(QRect(x - 1, 23, thickness + 2, 18), blend(foreground, background, 85));
        painter.fillRect(QRect(x, 23, thickness, 18), foreground);
    }
}

QImage fixture(QColor foreground, QColor background, int thickness = 3) {
    QImage image(400, 70, QImage::Format_ARGB32_Premultiplied);
    image.fill(background);
    QPainter painter(&image);
    strokes(painter, foreground, background, 24, 376, thickness);
    return image;
}

void expectColor(const QColor& actual, QColor expected, const char* message, int tolerance = 8) {
    const bool close = actual.isValid() && actual.alpha() == 255 &&
                       std::abs(actual.red() - expected.red()) <= tolerance &&
                       std::abs(actual.green() - expected.green()) <= tolerance &&
                       std::abs(actual.blue() - expected.blue()) <= tolerance;
    if (!close)
        std::fprintf(stderr, "actual=%s expected=%s\n", qPrintable(actual.name()),
                     qPrintable(expected.name()));
    require(close, message);
}

void solidColorsAndThinStrokes() {
    const std::array<QColor, 6> colors{QColor(26, 13, 171),   QColor(220, 35, 30),
                                       QColor(105, 105, 105), QColor(235, 235, 235),
                                       QColor(20, 190, 80),   QColor(180, 170, 160)};
    for (QColor background : {QColor(Qt::white), QColor(24, 28, 34), QColor(40, 122, 40)}) {
        for (QColor color : colors) {
            for (int thickness : {1, 3}) {
                auto result = presentation();
                const auto image = fixture(color, background, thickness);
                const auto key = image.cacheKey();
                prepareScreenshotOcrTextColors(result, image, image.rect());
                expectColor(result.lines[0].sourceTextColor, color,
                            "solid and thin text must retain ink color");
                require(image.cacheKey() == key,
                        "estimation must not detach or modify the source image");
            }
        }
    }
}

void dominantInkPrecedesContrast() {
    const QColor gray(115, 115, 115), red(220, 20, 20);
    auto image = fixture(gray, Qt::white);
    {
        QPainter painter(&image);
        painter.fillRect(QRect(20, 20, 88, 24), Qt::white);
        strokes(painter, red, Qt::white, 24, 106);
    }
    auto result = presentation();
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, gray,
                "a high-contrast minority must not replace dominant gray ink");
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        strokes(painter, red, Qt::white, 24, 280);
        strokes(painter, gray, Qt::white, 288, 376);
    }
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, red,
                "the dominant colored phrase must win without averaging colors");
}

void faintInkDoesNotExcludeTheBackground() {
    for (const auto& ink : {QColor(240, 240, 240), QColor(255, 255, 238)}) {
        QImage image(400, 70, QImage::Format_RGB32);
        image.fill(Qt::white);
        {
            QPainter painter(&image);
            for (int x = 24; x < 376; x += 11)
                painter.fillRect(x, 23, 3, 18, x < 130 ? QColor(Qt::blue) : ink);
        }
        auto result = presentation();
        prepareScreenshotOcrTextColors(result, image, image.rect());
        expectColor(result.lines.at(0).sourceTextColor, ink,
                    "faint text must retain its source ink beside a short blue span", 0);
        prepareScreenshotOcrFillColors(result, image, image.rect(), true);
        expectColor(result.lines.at(0).backgroundFillColor, Qt::white,
                    "excluding faint ink must not turn blue emphasis into the fill", 0);
    }
}

void denseCaptionInkDoesNotBecomeTheFill() {
    const QColor background(35, 22, 25);
    QImage image(400, 130, QImage::Format_RGB32);
    image.fill(background);
    auto result = presentation(QRectF(20, 20, 360, 84));
    auto& line = result.lines[0];
    line.smartMergeTranslation = true;
    {
        QPainter painter(&image);
        for (int y : {20, 50, 80}) {
            line.sourceLineQuads.push_back(quad(QRectF(20, y, 360, 24)));
            // Bold white strokes cover most of the block. Slight shade changes simulate JPEG.
            for (int x = 20; x < 380; x += 12) {
                const int shade = 251 + (x % 5);
                painter.fillRect(x, y + 1, 9, 22, QColor(shade, shade, shade));
            }
        }
    }
    // A fill cached before recognition supplied ink must be reconsidered with that evidence.
    prepareScreenshotOcrFillColors(result, image, image.rect(), false);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(line.sourceTextColor, Qt::white, "dense caption strokes must retain white ink");
    prepareScreenshotOcrFillColors(result, image, image.rect(), false);
    expectColor(line.backgroundFillColor, background,
                "dense caption ink must not become the merged translation background");

    image.fill(QColor(253, 253, 253));
    QPainter(&image).fillRect(20, 20, 10, 84, background);
    prepareScreenshotOcrFillColors(result, image, image.rect(), false);
    expectColor(line.backgroundFillColor, Qt::white,
                "a few outliers must not replace a uniform fill close to the ink");
}

void captionsOnSplitBackgroundsNeedConsistentStrokeEvidence() {
    for (const QColor ink : {QColor(Qt::white), QColor(Qt::black)}) {
        QImage image(400, 70, QImage::Format_RGB32);
        image.fill(QColor(48, 52, 65));
        QPainter(&image).fillRect(200, 0, 200, 70, QColor(174, 148, 127));
        auto result = presentation();
        prepareScreenshotOcrTextColors(result, image, image.rect());
        require(!result.lines[0].sourceTextColor.isValid(),
                "neither side of a split panel is text");
        auto patch = image;
        QPainter(&patch).fillRect(20, 20, 120, 24, ink);
        prepareScreenshotOcrTextColors(result, patch, patch.rect());
        require(!result.lines[0].sourceTextColor.isValid(),
                "a contrasting patch confined to one end is insufficient evidence for a caption");
        auto stripe = image;
        QPainter(&stripe).fillRect(20, 27, 360, 10, ink);
        prepareScreenshotOcrTextColors(result, stripe, stripe.rect());
        require(!result.lines[0].sourceTextColor.isValid(),
                "a continuous stripe spanning every band is not a sequence of strokes");
        {
            QPainter painter(&stripe);
            const auto other = ink == Qt::white ? Qt::black : Qt::white;
            for (int x = 24; x < 376; x += 45)
                painter.fillRect(x, 22, 3, 3, other);
        }
        prepareScreenshotOcrTextColors(result, stripe, stripe.rect());
        require(!result.lines.at(0).sourceTextColor.isValid(),
                "unrelated dots must not supply the stroke edges of a continuous stripe");
        auto sparse = image;
        {
            QPainter painter(&sparse);
            for (int x = 24; x < 376; x += 45)
                painter.fillRect(x, 23, 1, 18, ink);
        }
        prepareScreenshotOcrTextColors(result, sparse, sparse.rect());
        require(!result.lines[0].sourceTextColor.isValid(),
                "distributed strokes below the minimum coverage must not establish a core");
        {
            QPainter painter(&image);
            for (int x = 24; x < 376; x += 11)
                painter.fillRect(x, 23, 6, 18, ink);
        }
        prepareScreenshotOcrTextColors(result, image, image.rect());
        expectColor(result.lines[0].sourceTextColor, ink,
                    "repeated caption strokes distinct from both panels must retain their ink");
        const auto turn = QTransform().rotate(90);
        const auto rotated = image.transformed(turn);
        const auto rotation = QImage::trueMatrix(turn, image.width(), image.height());
        result.lines[0].quad = rotation.map(result.lines.at(0).quad);
        prepareScreenshotOcrTextColors(result, rotated, rotated.rect());
        expectColor(result.lines.at(0).sourceTextColor, ink,
                    "the stroke direction must follow a rotated caption");
    }
}

void bordersDoNotInvertTheTextAndFill() {
    for (const auto& [height, width] : {std::pair{12, 2}, std::pair{12, 3}, std::pair{16, 3},
                                        std::pair{24, 1}, std::pair{24, 2}, std::pair{24, 3}}) {
        for (const auto& rule : {QColor(Qt::black), QColor(128, 128, 128)}) {
            for (bool outlined : {false, true}) {
                QImage image(400, 70, QImage::Format_RGB32);
                image.fill(Qt::white);
                QPainter painter(&image);
                painter.fillRect(20, 20, 360, width, rule);
                painter.fillRect(20, 20 + height - width, 360, width, rule);
                if (outlined) {
                    painter.fillRect(20, 20, width, height, rule);
                    painter.fillRect(380 - width, 20, width, height, rule);
                }
                for (int x = 24; x < 376; x += 11)
                    painter.fillRect(x, 23, 4, height - 6, Qt::black);
                painter.end();
                auto result = presentation(QRectF(20, 20, 360, height));
                prepareScreenshotOcrTextColors(result, image, image.rect());
                prepareScreenshotOcrFillColors(result, image, image.rect(), true);
                expectColor(result.lines.at(0).sourceTextColor, Qt::black,
                            "table rules and outlines must not invert black text");
                expectColor(result.lines.at(0).backgroundFillColor, Qt::white,
                            "the interior of a bordered label must stay white");
            }
        }
    }
}

void tightCaptionPanelsKeepTheirOwnBackground(int height) {
    for (bool dark : {false, true}) {
        const QColor panel = dark ? Qt::black : Qt::white;
        const QColor ink = dark ? Qt::white : Qt::black;
        const int outer = dark ? 239 : 16;
        for (bool split : {false, true}) {
            QImage image(400, 70, QImage::Format_RGB32);
            image.fill(QColor(outer, outer, outer));
            {
                QPainter painter(&image);
                if (split)
                    painter.fillRect(200, 0, 200, 70, QColor(128, 128, 128));
                painter.fillRect(20, 20, 360, height, panel);
                for (int x = 24; x < 376; x += 11)
                    painter.fillRect(x, 23, 4, height - 6, ink);
            }
            auto result = presentation(QRectF(20, 20, 360, height));
            prepareScreenshotOcrTextColors(result, image, image.rect());
            prepareScreenshotOcrFillColors(result, image, image.rect(), true);
            expectColor(result.lines.at(0).sourceTextColor, ink,
                        "the backing panel must not be mistaken for the caption strokes");
            expectColor(result.lines.at(0).backgroundFillColor, panel,
                        "ink exclusion must preserve a panel that ends at the OCR box");
            {
                QPainter painter(&image);
                for (int x = 24; x < 376; x += 11)
                    painter.fillRect(x, 23, 9, height - 6, ink);
            }
            prepareScreenshotOcrTextColors(result, image, image.rect());
            prepareScreenshotOcrFillColors(result, image, image.rect(), true);
            expectColor(result.lines.at(0).sourceTextColor, ink,
                        "dense strokes must keep their ink on a tight caption panel");
            expectColor(result.lines.at(0).backgroundFillColor, panel,
                        "the end margins must preserve a panel behind dense strokes");
        }
    }
}

void samplingGeometryAndFormats() {
    const QColor color(20, 80, 200);
    const auto original = fixture(color, Qt::white);
    for (const auto format :
         {QImage::Format_RGB32, QImage::Format_RGB888, QImage::Format_BGR888,
          QImage::Format_RGBA8888, QImage::Format_RGBX8888, QImage::Format_RGBA8888_Premultiplied,
          QImage::Format_ARGB32, QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA64}) {
        auto image = original.convertToFormat(format);
        image.setDevicePixelRatio(2);
        auto result = presentation(QRectF(110, 210, 180, 12));
        prepareScreenshotOcrTextColors(result, image, QRectF(100, 200, 200, 35));
        expectColor(result.lines[0].sourceTextColor, color,
                    "pixel mapping must honor canvas origin/scale, not image DPR");
    }
    for (int angle : {15, 90, 180}) {
        QImage image(500, 500, QImage::Format_RGB32);
        image.fill(Qt::white);
        QTransform transform;
        transform.translate(250, 250);
        transform.rotate(angle);
        transform.translate(-200, -35);
        {
            QPainter painter(&image);
            painter.setTransform(transform);
            strokes(painter, color, Qt::white);
        }
        auto result = presentation();
        result.lines[0].quad = transform.map(result.lines[0].quad);
        prepareScreenshotOcrTextColors(result, image, image.rect());
        expectColor(result.lines[0].sourceTextColor, color,
                    "rotated and vertical text must sample the original quad");
    }
    auto result = presentation(QRectF(-40, 20, 420, 24));
    prepareScreenshotOcrTextColors(result, original, original.rect());
    expectColor(result.lines[0].sourceTextColor, color,
                "partially clipped text must remain bounded and measurable");

    // The source may be a view into a wider raster, with an unaligned row length in pixels.
    QImage backing(413, 70, QImage::Format_ARGB32_Premultiplied);
    backing.fill(Qt::transparent);
    QPainter(&backing).drawImage(5, 0, original);
    QImage view(backing.constBits() + 5 * sizeof(QRgb), 400, 70, backing.bytesPerLine(),
                backing.format());
    result = presentation();
    prepareScreenshotOcrTextColors(result, view, view.rect());
    prepareScreenshotOcrFillColors(result, view, view.rect(), true);
    expectColor(result.lines[0].sourceTextColor, color, "text reads must respect the row stride");
    expectColor(result.lines[0].backgroundFillColor, Qt::white,
                "background reads must respect the row stride");
}

void regroupedAndCopiedColorsMatchFreshSampling() {
    QImage image(400, 170, QImage::Format_RGB32);
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        strokes(painter, Qt::blue, Qt::white);
        painter.translate(0, 50);
        strokes(painter, Qt::red, Qt::white, 24, 260);
    }
    auto original = presentation();
    original.lines.push_back(presentation(QRectF(20, 70, 250, 24)).lines.first());
    original.lines.push_back(presentation(QRectF(20, 120, 360, 24)).lines.first());
    prepareScreenshotOcrTextColors(original, image, image.rect());
    const auto compare = [&](QVector<int> indices, QVector<QPolygonF> rows) {
        auto fresh = presentation(QRectF(20, 20, 360, 124));
        fresh.lines[0].sourceLineIndices = indices;
        fresh.lines[0].sourceLineQuads = rows;
        auto cached = fresh;
        cached.colorCache = original.colorCache;
        prepareScreenshotOcrTextColors(fresh, image, image.rect());
        prepareScreenshotOcrTextColors(cached, image, image.rect());
        const auto& expected = fresh.lines.at(0);
        const auto& actual = cached.lines.at(0);
        require(actual.sourceLineTextColors == expected.sourceLineTextColors &&
                    actual.sourceTextColor == expected.sourceTextColor,
                "regrouping must preserve row order, unknown ink, and the largest valid row");
        prepareScreenshotOcrFillColors(cached, image, image.rect(), true);
        ScreenshotOcrPresentation snapshot;
        snapshot.lines = cached.lines;
        snapshot.colorCache = cached.colorCache;
        prepareScreenshotOcrTextColors(snapshot, image, image.rect());
        prepareScreenshotOcrFillColors(snapshot, image, image.rect(), true);
        require(snapshot.lines.constData() == cached.lines.constData(),
                "worker snapshots must reuse prepared colors without detaching lines");
        snapshot.lines[0].sourceTextColor = Qt::magenta;
        snapshot.lines[0].sourceLineTextColors.fill(Qt::magenta);
        prepareScreenshotOcrTextColors(snapshot, image, image.rect());
        require(snapshot.lines.at(0).sourceLineTextColors == expected.sourceLineTextColors &&
                    snapshot.lines.at(0).sourceTextColor == expected.sourceTextColor,
                "reusing the cache must restore the original ink, including unknown rows");
    };
    const auto blue = original.lines.at(0).quad;
    const auto red = original.lines.at(1).quad;
    const auto blank = original.lines.at(2).quad;
    compare({1, 2, 0}, {red, blank, blue});
    compare({0, 1}, {blue, red});
    compare({0, 0, 2}, {blue, red, blank});
    compare({0, 1, 2}, {red, blue, blank});
    compare({0, 1, 2}, {blank, red, blank});
    compare({0, -1, 3}, {blue, red, blank});
}

void uncertainInputsAndInvalidation() {
    auto result = presentation();
    auto image = fixture(Qt::blue, Qt::white);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, Qt::blue, "initial estimate must succeed");
    result.lines[0].text = QStringLiteral("Edited text reuses source ink");
    prepareScreenshotOcrFillColors(result, image, image.rect(), false);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, Qt::blue,
                "editing and disabling fill must retain source color");
    result.lines[0].quad.translate(0, 35);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(),
            "geometry changes must invalidate the color cache");
    result = presentation();
    for (auto format : {QImage::Format_ARGB32, QImage::Format_ARGB32_Premultiplied}) {
        image = QImage(400, 70, format);
        image.fill(QColor(0, 0, 220, 128));
        prepareScreenshotOcrTextColors(result, image, image.rect());
        require(!result.lines[0].sourceTextColor.isValid(),
                "unknown alpha compositing must not invent opaque ink");
    }
    image.fill(Qt::white);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(),
            "blank regions must retain the renderer fallback");
    quint32 random = 91;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            random = random * 1664525U + 1013904223U;
            image.setPixel(x, y, 0xff000000U | (random & 0xffffffU));
        }
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(),
            "texture must not be confidently labeled as text ink");
    image = fixture(Qt::blue, Qt::white);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    prepareScreenshotOcrTextColors(result, {}, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(),
            "a missing source must clear stale estimates");
    result.lines[0].quad[0].setX(std::numeric_limits<qreal>::quiet_NaN());
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(), "nonfinite quads must be rejected");
    result = presentation(QRectF(-1e12, -1e12, 2e12, 2e12));
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(!result.lines[0].sourceTextColor.isValid(),
            "huge malformed geometry must not allocate image-sized buffers");
}

void sourceRowsAndCancellation() {
    QImage image(400, 130, QImage::Format_RGB32);
    image.fill(Qt::white);
    {
        QPainter painter(&image);
        strokes(painter, Qt::blue, Qt::white);
        painter.translate(0, 50);
        strokes(painter, Qt::red, Qt::white);
    }
    auto result = presentation(QRectF(20, 20, 360, 74));
    result.lines[0].paragraph = true;
    result.lines[0].sourceLineQuads = {quad(QRectF(20, 20, 360, 24)),
                                       quad(QRectF(20, 70, 360, 24))};
    std::atomic_bool cancelled{true};
    prepareScreenshotOcrTextColors(result, image, image.rect(), &cancelled);
    require(!result.lines[0].sourceTextColor.isValid(),
            "cancelled work must not publish estimates");
    cancelled = false;
    prepareScreenshotOcrTextColors(result, image, image.rect(), &cancelled);
    require(result.lines[0].sourceLineTextColors == QVector<QColor>{Qt::blue, Qt::red},
            "source rows must retain separate colors");
    std::swap(result.lines[0].sourceLineQuads[0], result.lines[0].sourceLineQuads[1]);
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(result.lines[0].sourceLineTextColors == QVector<QColor>{Qt::red, Qt::blue},
            "source-row order changes must invalidate cached color associations");
}

void manySourceRowsPreserveOrderAndEqualAreaTies() {
    constexpr int rows = 137;
    QImage image(400, rows * 40 + 20, QImage::Format_RGB32);
    image.fill(Qt::white);
    auto result = presentation(QRectF(20, 20, 360, rows * 40 - 16));
    QVector<QColor> expected;
    QPainter painter(&image);
    for (int i = 0; i < rows; ++i) {
        result.lines[0].sourceLineQuads.push_back(quad(QRectF(20, 20 + 40 * i, 360, 24)));
        const auto color = i % 5 == 1 ? QColor() : QColor(i % 2 ? Qt::red : Qt::blue);
        expected.push_back(color);
        if (color.isValid()) {
            for (int x = 24; x < 376; x += 11)
                painter.fillRect(x, 23 + 40 * i, 3, 18, color);
        }
    }
    painter.end();
    prepareScreenshotOcrTextColors(result, image, image.rect());
    require(result.lines.at(0).sourceLineTextColors == expected &&
                result.lines.at(0).sourceTextColor == Qt::blue,
            "batch boundaries must preserve unknown rows and the first largest valid color");
    auto snapshot = result;
    std::atomic_bool cancelled{true};
    image.fill(Qt::black);
    prepareScreenshotOcrTextColors(snapshot, image, image.rect(), &cancelled);
    require(snapshot.lines.constData() == result.lines.constData(),
            "cancelled batches must leave previously published colors untouched");
    cancelled = false;
    prepareScreenshotOcrTextColors(snapshot, image, image.rect(), &cancelled);
    require(!snapshot.lines.at(0).sourceTextColor.isValid() &&
                snapshot.lines.at(0).sourceLineTextColors == QVector<QColor>(rows) &&
                result.lines.at(0).sourceLineTextColors == expected,
            "retrying with a new image must replace all row estimates without changing the copy");
}

void backgroundNoiseAndSubpixelFringes() {
    const QColor ink(26, 13, 171);
    auto image = fixture(ink, Qt::white);
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y) == QColor(Qt::white)) {
                const int value = 249 + (x * 7 + y * 3) % 7;
                image.setPixel(x, y, qRgb(value, value, value));
            }
        }
    for (int x = 24; x < 376; x += 11)
        for (int y = 23; y < 41; ++y) {
            image.setPixelColor(x - 1, y, QColor(120, 165, 235));
            image.setPixelColor(x + 3, y, QColor(235, 160, 145));
        }
    auto result = presentation();
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, ink,
                "background noise and colored edge fringes must not replace solid stroke evidence");
    auto sharedResult = result;
    const auto* originalLines = result.lines.constData();
    prepareScreenshotOcrTextColors(sharedResult, image, image.rect());
    require(sharedResult.lines.constData() == originalLines,
            "cache hits on shared presentations must not detach line storage");
    image = fixture(QColor(190, 40, 30), Qt::white);
    prepareScreenshotOcrTextColors(sharedResult, image, image.rect());
    expectColor(sharedResult.lines[0].sourceTextColor, QColor(190, 40, 30),
                "a different image must invalidate shared estimates");
    expectColor(result.lines[0].sourceTextColor, ink,
                "recomputing one presentation must not mutate another presentation's colors");
    prepareScreenshotOcrTextColors(sharedResult, image, QRectF(0, 100, 400, 70));
    require(!sharedResult.lines[0].sourceTextColor.isValid(),
            "canvas mapping changes must invalidate cached estimates");
}

void smallGrayTextWithLcdFringes() {
    QImage image(400, 70, QImage::Format_RGB32);
    image.fill(Qt::white);
    const QColor ink(105, 105, 105);
    // More fringe pixels than solid ink, with different channel coverage on either side.
    const std::array<QColor, 5> coverage{QColor(255, 240, 215), QColor(150, 175, 220), ink,
                                         QColor(215, 170, 145), QColor(210, 240, 255)};
    for (int x = 24; x < 376; x += 11)
        for (int y = 23; y < 41; ++y)
            for (int offset = -2; offset <= 2; ++offset)
                image.setPixelColor(x + offset, y, coverage[static_cast<std::size_t>(offset + 2)]);
    auto result = presentation();
    prepareScreenshotOcrTextColors(result, image, image.rect());
    expectColor(result.lines[0].sourceTextColor, ink,
                "small gray glyphs must survive a majority of colored LCD fringe pixels");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    solidColorsAndThinStrokes();
    dominantInkPrecedesContrast();
    faintInkDoesNotExcludeTheBackground();
    denseCaptionInkDoesNotBecomeTheFill();
    captionsOnSplitBackgroundsNeedConsistentStrokeEvidence();
    bordersDoNotInvertTheTextAndFill();
    tightCaptionPanelsKeepTheirOwnBackground(16);
    tightCaptionPanelsKeepTheirOwnBackground(24);
    samplingGeometryAndFormats();
    regroupedAndCopiedColorsMatchFreshSampling();
    uncertainInputsAndInvalidation();
    sourceRowsAndCancellation();
    manySourceRowsPreserveOrderAndEqualAreaTies();
    backgroundNoiseAndSubpixelFringes();
    smallGrayTextWithLcdFringes();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
