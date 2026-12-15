#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"

#include <QCoreApplication>
#include <QPainter>

#include <cstdlib>
#include <algorithm>
#include <cstdio>
#include <limits>

namespace {
int failures = 0;
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        ++failures;
    }
}

ScreenshotOcrLine box(qreal x, qreal y, qreal width, qreal height) {
    ScreenshotOcrLine line;
    line.quad = {{x, y}, {x + width, y}, {x + width, y + height}, {x, y + height}};
    return line;
}

void isolatedContaminationCannotDetermineTheBackground() {
    QImage source(100, 100, QImage::Format_RGB32);
    const QColor background(32, 48, 64);
    source.fill(background);
    // Sparse border/text contamination at the former eight sample positions must not outweigh
    // the surrounding flat panel. Changing a handful of pixels must not change the inferred panel.
    for (const QPoint point : {QPoint(18, 18), QPoint(40, 18), QPoint(62, 18), QPoint(62, 40),
                               QPoint(62, 62), QPoint(40, 62), QPoint(18, 62), QPoint(18, 40)}) {
        source.setPixelColor(point, Qt::red);
    }
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(20, 20, 40, 40)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == background,
            "isolated perimeter contamination must not select the foreground color");
}

void darkBubbleWithNearBlackCodeBackground() {
    QImage source(580, 120, QImage::Format_RGB32);
    const QColor codeBackground(2, 3, 3);
    source.fill(Qt::white);
    {
        QPainter painter(&source);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);
        painter.drawRoundedRect(QRect(17, 31, 546, 67), 33, 33);
        painter.fillRect(QRect(170, 47, 363, 38), codeBackground);
        for (int x = 42; x < 530; x += 24) {
            painter.fillRect(QRect(x, 54, 4, 22), Qt::white);
        }
    }
    ScreenshotOcrLine line;
    line.quad = {{34, 50}, {532, 54}, {532, 82}, {34, 78}};
    ScreenshotOcrPresentation presentation;
    presentation.lines = {line};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    const QColor fill = presentation.lines[0].backgroundFillColor;
    require(fill == codeBackground, "black and near-black panels must outweigh white text ink");
    QRect crop;
    const auto rendered = renderScreenshotOcrFilteredImage(source, source.rect(), presentation,
                                                           Qt::white, 1.0, &crop);
    require(rendered.pixelColor(QPoint(186, 65) - crop.topLeft()) == codeBackground,
            "background fill must replace white glyphs with the dark panel color");
}

void splitBackgroundChoosesDominantPaletteColor() {
    QImage source(160, 100, QImage::Format_RGB32);
    const QColor blue(20, 80, 210), dark(30, 40, 50);
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(20, 20, 120, 60)};
    for (const int majorityWidth : {84, 36}) {
        source.fill(Qt::white);
        QPainter painter(&source);
        painter.fillRect(20, 20, 120, 60, dark);
        painter.fillRect(20, 20, majorityWidth, 60, blue);
        painter.end();
        prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
        require(presentation.lines[0].backgroundFillColor == (majorityWidth > 60 ? blue : dark),
                "interior 70/30 dominance must win over unrelated surrounding white");
    }
    source.fill(blue);
    {
        QPainter painter(&source);
        painter.fillRect(80, 20, 60, 60, dark);
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == blue,
            "perimeter support must resolve an equal interior split between existing colors");
    source.fill(Qt::white);
    {
        QPainter painter(&source);
        painter.fillRect(20, 20, 60, 60, blue);
        painter.fillRect(80, 20, 60, 60, dark);
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    const QColor tied = presentation.lines[0].backgroundFillColor;
    require(tied == blue || tied == dark,
            "equal blocks must select a palette color, never a blend");
    std::reverse(presentation.lines[0].quad.begin(), presentation.lines[0].quad.end());
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == tied,
            "equal-color tie breaking must not depend on quad winding");

    source.fill(blue);
    QPainter(&source).fillRect(80, 0, 80, 100, dark);
    presentation.lines = {box(20, 20, 120, 60), box(0, 0, 80, 100)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines.at(0).backgroundFillColor == dark,
            "a neighboring box must exclude the left half of the perimeter");
    presentation.lines[1].quad.translate(80, 0);
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines.at(0).backgroundFillColor == blue,
            "moving a neighbor must invalidate perimeter evidence for unchanged boxes");
}

void parallelTiesAndSingleInkChangesRetainAllExclusions() {
    QImage source(160, 100, QImage::Format_RGB32);
    const QColor blue(20, 80, 210), dark(32, 32, 32);
    source.fill(blue);
    QPainter(&source).fillRect(80, 0, 80, 100, dark);
    ScreenshotOcrPresentation result;
    // Every block ties. Repeated blocks force the crowded-neighborhood fallback.
    for (int i = 0; i < 133; ++i)
        result.lines.push_back(box(20, 20, 120, 60));
    result.lines.push_back(box(80, 0, 80, 100));
    prepareScreenshotOcrFillColors(result, source, source.rect(), true);
    for (int i = 0; i < 133; ++i)
        require(result.lines.at(i).backgroundFillColor == blue,
                "all batches must exclude the right-hand perimeter, even beyond the local list");
    const auto original = result;
    result.lines[82].sourceTextColor = blue;
    prepareScreenshotOcrFillColors(result, source, source.rect(), true);
    require(result.lines.at(82).backgroundFillColor == dark &&
                original.lines.at(82).backgroundFillColor == blue,
            "a single changed ink must refresh its fill without modifying the original");
    result.lines[82].sourceTextColor = QColor();
    prepareScreenshotOcrFillColors(result, source, source.rect(), true);
    require(result.lines.at(82).backgroundFillColor == blue,
            "a new tie on an incremental update must still exclude unchanged neighbors");
}

void transparentInteriorUsesPerimeterEvidence() {
    QImage image(180, 90, QImage::Format_ARGB32_Premultiplied);
    const QColor panel(29, 57, 116);
    image.fill(panel);
    {
        QPainter painter(&image);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(20, 20, 140, 50, Qt::transparent);
    }
    ScreenshotOcrPresentation result;
    result.lines = {box(20, 20, 140, 50)};
    result.lines[0].sourceTextColor = panel;
    prepareScreenshotOcrFillColors(result, image, image.rect(), true);
    require(result.lines.at(0).backgroundFillColor == panel,
            "missing interior evidence must use the perimeter without excluding the ink");
}

void inkAndPolicyChangesRefreshOnlyDependentFills() {
    QImage image(360, 90, QImage::Format_RGB32);
    const QColor panel(29, 57, 116);
    image.fill(panel);
    QPainter(&image).fillRect(20, 20, 95, 50, Qt::white);
    ScreenshotOcrPresentation result;
    result.lines = {box(20, 20, 140, 50), box(200, 20, 140, 50)};
    result.lines[0].smartMergeTranslation = true;
    prepareScreenshotOcrFillColors(result, image, image.rect(), true);
    const auto shared = result;
    result.lines[0].sourceTextColor = Qt::white;
    prepareScreenshotOcrFillColors(result, image, image.rect(), true);
    require(result.lines.at(0).backgroundFillColor == panel &&
                result.lines.at(1).backgroundFillColor == panel &&
                shared.lines.at(0).backgroundFillColor == Qt::white,
            "new ink must refresh its own fill without mutating a shared presentation");
    prepareScreenshotOcrFillColors(result, image, image.rect(), false);
    require(result.lines.at(0).backgroundFillColor == panel &&
                !result.lines.at(1).backgroundFillColor.isValid(),
            "switching to blur must preserve the smart-merge fill");
    result.lines[1].sourceTextColor = Qt::red;
    auto snapshot = result;
    prepareScreenshotOcrFillColors(snapshot, image, image.rect(), false);
    require(snapshot.lines.constData() == result.lines.constData(),
            "ink changes on blurred lines cannot affect any solid fill");
    result.lines[0].sourceTextColor = QColor();
    prepareScreenshotOcrFillColors(result, image, image.rect(), true);
    require(result.lines.at(0).backgroundFillColor == Qt::white &&
                result.lines.at(1).backgroundFillColor == panel,
            "removing the ink exclusion and restoring solid fill must refresh both lines");
}

void backgroundFillNeverBlurs() {
    QImage source(160, 100, QImage::Format_RGB32);
    source.fill(Qt::white);
    {
        QPainter painter(&source);
        painter.fillRect(80, 0, 80, 100, Qt::black);
    }
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(20, 20, 120, 60)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    const QColor color = presentation.lines[0].backgroundFillColor;
    require(color.isValid() && color.alpha() == 255,
            "Background Fill must always select opaque color");
    const QRegion region = screenshotOcrFilterRegion(presentation, source.rect(), source.size());
    QRect crop;
    QImage rendered =
        renderScreenshotOcrFilteredImage(source, source.rect(), presentation, Qt::red, 1.0, &crop);
    bool solid = true;
    for (int y = 0; y < rendered.height(); ++y) {
        for (int x = 0; x < rendered.width(); ++x) {
            if (region.contains(QPoint(x, y) + crop.topLeft())) {
                solid = solid && rendered.pixelColor(x, y) == color;
            }
        }
    }
    require(solid, "split-background rendering must contain only the selected solid, without tint");
    // Render policy must survive missing color evidence rather than treating invalid QColor as
    // Blur.
    presentation.lines[0].backgroundFillColor = QColor();
    rendered =
        renderScreenshotOcrFilteredImage(source, source.rect(), presentation, Qt::red, 1.0, &crop);
    require(rendered.pixelColor(QPoint(40, 40) - crop.topLeft()) == QColor(Qt::red) &&
                rendered.pixelColor(QPoint(100, 40) - crop.topLeft()) == QColor(Qt::red),
            "missing prepared color in Background Fill must use opaque fallback, never blur");
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), false);
    rendered =
        renderScreenshotOcrFilteredImage(source, source.rect(), presentation, Qt::red, 1.0, &crop);
    require(rendered.pixelColor(QPoint(40, 40) - crop.topLeft()) !=
                rendered.pixelColor(QPoint(100, 40) - crop.topLeft()),
            "explicit Blur must retain its separate blur and tint behavior");
}

void mixedRegionsRetainTheBlurFallback() {
    QImage source(180, 80, QImage::Format_RGB32);
    source.fill(Qt::black);
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(10, 20, 40, 40), box(120, 20, 40, 40)};
    presentation.lines[0].backgroundFillColor = Qt::red;
    QRect crop;
    const QImage result = renderScreenshotOcrFilteredImage(source, source.rect(), presentation,
                                                           Qt::white, 1.0, &crop);
    require(!result.isNull(), "mixed background rendering must return an image");
    require(result.pixelColor(QPoint(30, 40) - crop.topLeft()) == QColor(Qt::red),
            "a confident region must keep its exact opaque fill");
    require(result.pixelColor(QPoint(140, 40) - crop.topLeft()).red() >= 127,
            "a solid region must not suppress the blur and tint on an uncertain region");
    require(source.pixelColor(30, 40) == QColor(Qt::black), "source must remain immutable");
}

void smartMergeFillsTheWholeParagraphWithTheSourceColor() {
    const QColor background(36, 70, 91);
    QImage source(160, 100, QImage::Format_RGB32);
    source.fill(background);
    {
        QPainter painter(&source);
        painter.fillRect(36, 29, 65, 3, Qt::red);
        painter.fillRect(30, 63, 85, 3, Qt::red);
        painter.fillRect(45, 23, 13, 2, Qt::red);
        painter.fillRect(85, 75, 8, 2, Qt::red);
        painter.fillRect(29, 50, 1, 1, Qt::blue);
    }
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(30, 25, 100, 50)};
    auto& line = presentation.lines[0];
    line.smartMergeTranslation = true;
    line.sourceLineQuads = {box(36, 25, 70, 14).quad, box(30, 60, 100, 15).quad};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), false);
    require(line.backgroundFillColor == background && !presentation.solidBackgroundFill,
            "Smart Merge samples its background even when the general OCR style is Blur");
    const auto region = screenshotOcrFilterRegion(presentation, source.rect(), source.size());
    QRect pixels;
    const auto fill = renderScreenshotOcrFilteredImage(source, source.rect(), presentation,
                                                       Qt::white, 1, &pixels);
    ScreenshotOcrPresentation original;
    original.lines = {box(36, 25, 70, 14), box(30, 60, 100, 15)};
    const auto sourceRegion = screenshotOcrFilterRegion(original, source.rect(), source.size());
    require(region == QRegion(QRect(30, 25, 100, 50)).united(sourceRegion) &&
                pixels == region.boundingRect() && !fill.isNull(),
            "the paragraph fill includes the exact erase margins of its original OCR rows");
    QImage result = source.copy();
    QPainter(&result).drawImage(pixels.topLeft(), fill);
    for (const auto point :
         {QPoint(55, 30), QPoint(55, 50), QPoint(55, 64), QPoint(45, 23), QPoint(85, 76)})
        require(result.pixelColor(point) == background,
                "the solid fill covers inter-row gaps and ink protruding beyond the paragraph");
    require(result.pixelColor(29, 50) == QColor(Qt::blue),
            "a neighboring pixel beside the inter-row gap stays intact");

    line.smartMergeTranslation = false;
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), false);
    require(!line.backgroundFillColor.isValid(), "Original restores the general OCR fill policy");
}

void smartMergeRetainsOcrEraseMarginsAcrossTransforms() {
    const QSize pixels(180, 120);
    const QRectF canvas(-80, 25, pixels.width() / 1.5, pixels.height() / 2.0);
    QTransform pixelsToCanvas;
    pixelsToCanvas.translate(canvas.x(), canvas.y()).scale(1 / 1.5, 0.5);
    for (const int angle : {0, 27, 90}) {
        QTransform rotate;
        rotate.translate(41, 6).rotate(angle);
        const auto toCanvas = rotate * pixelsToCanvas;
        ScreenshotOcrPresentation original;
        original.solidBackgroundFill = true;
        original.lines = {box(-12, 0, 66, 13), box(0, 32, 84, 14)};
        for (auto& row : original.lines)
            row.quad = toCanvas.map(row.quad);
        const auto ocr = screenshotOcrFilterRegion(original, canvas, pixels);

        ScreenshotOcrPresentation translated;
        auto paragraph = box(-12, 0, 96, 46);
        paragraph.quad = toCanvas.map(paragraph.quad);
        paragraph.sourceLineQuads = {original.lines[0].quad, original.lines[1].quad};
        paragraph.smartMergeTranslation = true;
        translated.lines = {paragraph};
        const auto merged = screenshotOcrFilterRegion(translated, canvas, pixels);
        require(!ocr.isEmpty() && ocr.subtracted(merged).isEmpty() &&
                    QRect(QPoint(), pixels).contains(merged.boundingRect()),
                "rotated and edge-clipped paragraphs cover every original source-pixel margin");

        original.lines.resize(1);
        translated.lines = original.lines;
        translated.lines[0].smartMergeTranslation = true;
        require(screenshotOcrFilterRegion(translated, canvas, pixels) ==
                    screenshotOcrFilterRegion(original, canvas, pixels),
                "a translation with no saved source rows uses the OCR margin on its own quad");
    }
}

void flatPanelsSurviveTextNoiseAndGeometry() {
    for (const QColor background :
         {QColor(24, 32, 48), QColor(240, 232, 224), QColor(15, 70, 220)}) {
        for (const auto format : {QImage::Format_RGB32, QImage::Format_ARGB32_Premultiplied,
                                  QImage::Format_RGBA8888, QImage::Format_RGB888}) {
            QImage source(240, 160, format);
            source.fill(background);
            ScreenshotOcrPresentation presentation;
            presentation.lines = {box(30, 40, 180, 12), box(30, 80, 12, 60)};
            {
                QPainter painter(&source);
                for (int x = 35; x < 205; x += 8) {
                    painter.fillRect(x, 40, 2, 12, Qt::black);
                }
            }
            prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
            require(presentation.lines[0].backgroundFillColor == background &&
                        presentation.lines[1].backgroundFillColor == background,
                    "thin horizontal/vertical boxes and opaque image formats must infer the panel");
            QTransform rotation;
            rotation.translate(120, 80).rotate(27).translate(-120, -80);
            presentation.lines = {box(50, 60, 140, 20)};
            presentation.lines[0].quad = rotation.map(presentation.lines[0].quad);
            source.fill(background);
            prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
            require(presentation.lines[0].backgroundFillColor == background,
                    "rotated regions must sample normal to their edges");
            std::reverse(presentation.lines[0].quad.begin(), presentation.lines[0].quad.end());
            prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
            require(presentation.lines[0].backgroundFillColor == background,
                    "reversing polygon winding must not reverse the sampling band");
        }
    }
    QImage noisy(240, 160, QImage::Format_RGB32);
    for (int y = 0; y < noisy.height(); ++y) {
        for (int x = 0; x < noisy.width(); ++x) {
            const int noise = ((x * 17 + y * 29 + x * y) % 7) - 3;
            noisy.setPixel(x, y, qRgb(128 + noise, 144 + noise, 160 + noise));
        }
    }
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(30, 30, 180, 100)};
    prepareScreenshotOcrFillColors(presentation, noisy, noisy.rect(), true);
    const QColor actual = presentation.lines[0].backgroundFillColor;
    require(actual.isValid() && std::abs(actual.red() - 128) <= 1 &&
                std::abs(actual.green() - 144) <= 1 && std::abs(actual.blue() - 160) <= 1,
            "small compression noise straddling histogram bins must converge to the panel color");
}

void complexBackgroundsStillChooseSolidColors() {
    QImage source(160, 100, QImage::Format_RGB32);
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(20, 20, 120, 60)};
    source.fill(Qt::white);
    {
        QPainter painter(&source);
        painter.fillRect(20, 20, 120, 60, QColor(20, 80, 210));
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == QColor(20, 80, 210),
            "a colored label must select its interior background instead of its white surround");
    source.fill(Qt::white);
    {
        QPainter painter(&source);
        painter.fillRect(50, 20, 60, 60, QColor(20, 80, 210));
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == QColor(Qt::white) ||
                presentation.lines[0].backgroundFillColor == QColor(20, 80, 210),
            "a nested split panel must choose one existing background color");
    source.fill(Qt::white);
    for (int y = 20; y < 80; ++y) {
        for (int x = 20; x < 140; ++x) {
            source.setPixel(x, y, (x + y) % 2 == 0 ? qRgb(30, 30, 30) : qRgb(230, 230, 230));
        }
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(
        presentation.lines[0].backgroundFillColor == QColor(30, 30, 30) ||
            presentation.lines[0].backgroundFillColor == QColor(230, 230, 230),
        "textured interior samples must supply a solid palette color despite flat white surround");
    for (int mode = 0; mode < 2; ++mode) {
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const int value =
                    mode == 0 ? x * 255 / source.width() : ((x + y) % 2 == 0 ? 30 : 230);
                source.setPixel(x, y, qRgb(value, value, value));
            }
        }
        prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
        require(presentation.lines[0].backgroundFillColor.isValid() &&
                    presentation.lines[0].backgroundFillColor.alpha() == 255,
                "gradients and textures still require opaque colors in Background Fill");
    }
    source = QImage(160, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(100, 140, 200, 128));
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor.rgb() == source.pixelColor(40, 40).rgb(),
            "partially transparent input must use unpremultiplied RGB with opaque output");
    source.fill(Qt::transparent);
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == QColor(Qt::white),
            "fully transparent input must use a deterministic opaque fallback");
    source.fill(QColor(40, 60, 80));
    presentation.lines = {box(20, 20, 0.2, 0.2)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(presentation.lines[0].backgroundFillColor == QColor(40, 60, 80),
            "tiny positive-area regions must retain an opaque source color");
    source.fill(Qt::white);
    presentation.lines = {box(200, 200, 10, 10), box(20, 20, 0, 20), box(20, 20, 0, 0),
                          box(20, 20, 30, 30), box(20, 20, 30, 30)};
    presentation.lines[3].quad[0].setX(std::numeric_limits<qreal>::quiet_NaN());
    presentation.lines[4].quad[0].setY(std::numeric_limits<qreal>::infinity());
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    for (const auto& line : presentation.lines) {
        require(
            !line.backgroundFillColor.isValid(),
            "disjoint, degenerate, tiny, and nonfinite geometry must not create false evidence");
    }
    require(screenshotOcrFilterRegion(presentation, source.rect(), source.size())
                    .intersected(source.rect()) ==
                screenshotOcrFilterRegion(presentation, source.rect(), source.size()),
            "invalid geometry must remain safe when constructing render regions");
    presentation.lines = {box(-10000000, -10000000, 20000000, 20000000)};
    presentation.lines[0].quad[0].setX(-9000000);
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(screenshotOcrFilterRegion(presentation, source.rect(), source.size()).boundingRect() ==
                source.rect(),
            "huge slanted geometry must be clipped before allocating raster regions");
}

void clippingScalingAndModeChanges() {
    QImage source(200, 120, QImage::Format_RGB32);
    const QColor background(48, 80, 112);
    source.fill(background);
    ScreenshotOcrPresentation presentation;
    for (const auto& line : {box(-4, -4, 208, 128), box(-10, 20, 100, 60), box(20, -10, 120, 80),
                             box(120, 60, 100, 80)}) {
        presentation.lines = {line};
        prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
        require(presentation.lines[0].backgroundFillColor == background,
                "clipped quads must use available perimeter or strong interior evidence");
    }
    presentation.lines = {box(20, 20, 120, 60)};
    for (QPointF& point : presentation.lines[0].quad) {
        point = QPointF(point.x() / 1.5 - 80, point.y() / 2.0 + 25);
    }
    const QRectF canvas(-80, 25, 200 / 1.5, 60);
    prepareScreenshotOcrFillColors(presentation, source, canvas, true);
    require(presentation.lines[0].backgroundFillColor == background,
            "translated canvas and fractional nonuniform scaling must preserve source color");
    prepareScreenshotOcrFillColors(presentation, source, canvas, false);
    require(!presentation.lines[0].backgroundFillColor.isValid(),
            "switching to blur must clear all cached solid colors");
    presentation.lines[0].backgroundFillColor = Qt::red;
    prepareScreenshotOcrFillColors(presentation, {}, canvas, true);
    require(!presentation.lines[0].backgroundFillColor.isValid(),
            "missing source clears stale fill");
    prepareScreenshotOcrFillColors(presentation, source, {}, true);
    require(!presentation.lines[0].backgroundFillColor.isValid(), "invalid canvas stays uncertain");
}

void neighborsAndOverlaps() {
    QImage source(240, 120, QImage::Format_RGB32);
    const QColor background(220, 230, 240);
    source.fill(background);
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(40, 35, 160, 16), box(40, 54, 160, 16), box(40, 73, 160, 16)};
    {
        QPainter painter(&source);
        for (int y : {35, 54, 73}) {
            for (int x = 42; x < 198; x += 6) {
                painter.fillRect(x, y, 2, 16, Qt::black);
            }
        }
    }
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    for (const auto& line : presentation.lines) {
        require(line.backgroundFillColor == background,
                "nearby OCR text must be excluded from perimeter evidence");
    }
    presentation.lines = {box(20, 20, 100, 60), box(70, 30, 100, 60)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), false);
    presentation.lines[0].backgroundFillColor = Qt::red;
    const QImage original = source.copy();
    QRect crop;
    const QImage mixed = renderScreenshotOcrFilteredImage(source, source.rect(), presentation,
                                                          Qt::white, 1.5, &crop);
    require(mixed.pixelColor(QPoint(90, 50) - crop.topLeft()) == QColor(Qt::red),
            "solid fill must win an overlap with a later uncertain region");
    ScreenshotOcrPresentation fallback;
    fallback.lines = {presentation.lines[1]};
    QRect fallbackCrop;
    const QImage reference = renderScreenshotOcrFilteredImage(source, source.rect(), fallback,
                                                              Qt::white, 1.5, &fallbackCrop);
    const QRegion region = screenshotOcrFilterRegion(presentation, source.rect(), source.size());
    ScreenshotOcrPresentation solid;
    solid.lines = {presentation.lines[0]};
    const QRegion solidRegion = screenshotOcrFilterRegion(solid, source.rect(), source.size());
    bool pixelsMatch = true;
    for (int y = 0; y < mixed.height(); ++y) {
        for (int x = 0; x < mixed.width(); ++x) {
            const QPoint point = QPoint(x, y) + crop.topLeft();
            const QColor expected = solidRegion.contains(point) ? QColor(Qt::red)
                                    : region.contains(point)
                                        ? reference.pixelColor(point - fallbackCrop.topLeft())
                                        : source.pixelColor(point);
            pixelsMatch = pixelsMatch && mixed.pixelColor(x, y) == expected;
        }
    }
    require(pixelsMatch, "mixed crop must match standalone blur and preserve every exterior pixel");
    require(source == original, "all background passes must leave the source byte-identical");
    presentation.lines[1].backgroundFillColor = Qt::blue;
    const QImage solids = renderScreenshotOcrFilteredImage(source, source.rect(), presentation,
                                                           Qt::white, 1.0, &crop);
    require(solids.pixelColor(QPoint(90, 50) - crop.topLeft()) == QColor(Qt::blue),
            "two solid fills must preserve presentation line order");
}

void periodicTextCannotAliasTheInteriorSampler() {
    QImage source(180, 60, QImage::Format_RGB32);
    source.fill(Qt::white);
    QPainter painter(&source);
    for (int x = 27; x < 148; x += 16) {
        painter.fillRect(x, 20, 3, 16, Qt::black);
    }
    painter.end();
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(20, 20, 128, 16)};
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(
        presentation.lines[0].backgroundFillColor == QColor(Qt::white),
        "periodic narrow glyphs must not alias every interior sample and become the background");
}

void disjointSolidRegionsCannotExpandIntoTheImage() {
    QImage source(160, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    ScreenshotOcrPresentation presentation;
    presentation.lines = {box(160.1, 20, 20, 40)};
    ScreenshotOcrLine rotated;
    rotated.quad = {{-10, 0}, {0, -10}, {4.8, -5.2}, {-5.2, 4.8}};
    presentation.lines.push_back(rotated);
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    require(screenshotOcrFilterRegion(presentation, source.rect(), source.size()).isEmpty(),
            "solid regions must intersect the image before expansion, including rotated bounds");
    require(renderScreenshotOcrFilteredImage(source, source.rect(), presentation, Qt::red) ==
                source,
            "a disjoint solid region must not paint an expanded fallback into the image");
}

void spatialExclusionIsOrderIndependent() {
    QImage source(400, 400, QImage::Format_RGB32);
    ScreenshotOcrPresentation presentation;
    QPainter painter(&source);
    for (int i = 0; i < 100; ++i) {
        const int column = i % 10;
        const int row = i / 10;
        const QColor background(30 + column * 20, 35 + row * 20, 80);
        painter.fillRect(column * 40, row * 40, 40, 40, background);
        auto line = box(column * 40 + 6, row * 40 + 14, 28, 12);
        line.quad[1].ry() += 5;
        line.quad[2].ry() += 5;
        line.text = QString::number(i);
        presentation.lines.push_back(line);
    }
    painter.end();
    for (int order = 0; order < 2; ++order) {
        prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
        for (const auto& line : presentation.lines) {
            const int id = line.text.toInt();
            require(line.backgroundFillColor ==
                        QColor(30 + (id % 10) * 20, 35 + (id / 10) * 20, 80),
                    "spatial pruning must preserve each panel color regardless of OCR line order");
        }
        std::reverse(presentation.lines.begin(), presentation.lines.end());
    }
    source.fill(QColor(40, 60, 80));
    presentation.lines.fill(presentation.lines.front(), 100);
    prepareScreenshotOcrFillColors(presentation, source, source.rect(), true);
    for (const auto& line : presentation.lines) {
        require(line.backgroundFillColor == QColor(40, 60, 80),
                "identical overlapping bounds must not break spatial-index partitioning");
    }
}
void eraseMarginsAreIndependentOfRecognitionAndCanvasScale() {
    ScreenshotOcrPresentation presentation;
    presentation.solidBackgroundFill = true;
    presentation.lines = {box(30, 50, 800, 20)};
    presentation.lines[0].backgroundFillColor = Qt::white;
    const auto originalQuad = presentation.lines[0].quad;
    QImage source(900, 140, QImage::Format_RGB32);
    source.fill(Qt::white);
    // The detector missed four rows of colored descenders and an antialiased fringe.
    for (int y = 68; y <= 73; ++y)
        for (int x = 32; x < 828; x += 17)
            source.setPixelColor(x, y, y == 73 ? QColor(255, 190, 190) : QColor(Qt::red));
    const auto region = screenshotOcrFilterRegion(presentation, source.rect(), source.size());
    require(region.contains(QPoint(400, 46)) && region.contains(QPoint(400, 73)) &&
                !region.contains(QPoint(400, 43)),
            "long text must receive a bounded perpendicular erase margin on both sides");
    QRect crop;
    const auto filtered =
        renderScreenshotOcrFilteredImage(source, source.rect(), presentation, Qt::white, 1, &crop);
    for (int y = 68; y <= 73; ++y)
        for (int x = 32; x < 828; x += 17)
            require(filtered.pixelColor(QPoint(x, y) - crop.topLeft()) == QColor(Qt::white),
                    "erase coverage must remove descenders and their colored antialiasing fringe");
    require(presentation.lines[0].quad == originalQuad,
            "erase margins must never modify recognition, selection or text-fit geometry");
    const QRectF canvas(-100, 25, 450, 140 / 1.5);
    for (auto& point : presentation.lines[0].quad)
        point = QPointF(point.x() / 2 - 100, point.y() / 1.5 + 25);
    require(screenshotOcrFilterRegion(presentation, canvas, source.size()) == region,
            "source-pixel margins must be invariant under nonuniform fractional canvas scaling");
    presentation.lines[0].quad = originalQuad;
    QTransform rotation;
    rotation.translate(100, 10).rotate(90);
    presentation.lines[0].quad = rotation.map(box(20, 30, 800, 20).quad);
    const auto vertical =
        screenshotOcrFilterRegion(presentation, QRectF(0, 0, 140, 900), QSize(140, 900));
    require(vertical.contains(QPoint(46, 400)) && vertical.contains(QPoint(73, 400)),
            "vertical text must receive the same perpendicular coverage as horizontal text");
    std::reverse(presentation.lines[0].quad.begin(), presentation.lines[0].quad.end());
    require(screenshotOcrFilterRegion(presentation, QRectF(0, 0, 140, 900), QSize(140, 900)) ==
                vertical,
            "erase expansion must not depend on quad winding");
    QTransform skew;
    skew.translate(140, 80).rotate(27);
    presentation.lines[0].quad = skew.map(box(-90, -10, 180, 20).quad);
    const auto slanted =
        screenshotOcrFilterRegion(presentation, QRectF(0, 0, 280, 160), QSize(280, 160));
    require(slanted.contains(skew.map(QPointF(0, -13)).toPoint()) &&
                slanted.contains(skew.map(QPointF(0, 13)).toPoint()) &&
                !slanted.contains(skew.map(QPointF(0, 18)).toPoint()),
            "slanted erase margins must follow edge normals without painting distant pixels");
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    eraseMarginsAreIndependentOfRecognitionAndCanvasScale();
    isolatedContaminationCannotDetermineTheBackground();
    darkBubbleWithNearBlackCodeBackground();
    splitBackgroundChoosesDominantPaletteColor();
    parallelTiesAndSingleInkChangesRetainAllExclusions();
    transparentInteriorUsesPerimeterEvidence();
    inkAndPolicyChangesRefreshOnlyDependentFills();
    backgroundFillNeverBlurs();
    mixedRegionsRetainTheBlurFallback();
    smartMergeFillsTheWholeParagraphWithTheSourceColor();
    smartMergeRetainsOcrEraseMarginsAcrossTransforms();
    flatPanelsSurviveTextNoiseAndGeometry();
    complexBackgroundsStillChooseSolidColors();
    clippingScalingAndModeChanges();
    neighborsAndOverlaps();
    spatialExclusionIsOrderIndependent();
    periodicTextCannotAliasTheInteriorSampler();
    disjointSolidRegionsCannotExpandIntoTheImage();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
