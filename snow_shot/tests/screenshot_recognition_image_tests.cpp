#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "../../test-support/virtualmemory.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QPainter>
#include <QThread>
#include <future>
#include <iostream>
#include <stdexcept>
#include <limits>
#include <algorithm>
#include <cmath>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
ScreenshotRecognitionImageSnapshot fixture() {
    ScreenshotRecognitionImageSnapshot snapshot;
    snapshot.image = QImage(320, 180, QImage::Format_ARGB32_Premultiplied);
    snapshot.image.fill(QColor(230, 240, 250));
    snapshot.canvasRect = QRectF(640, 360, 320, 180);
    snapshot.font = QGuiApplication::font();
    snapshot.textColor = Qt::black;
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Translated result");
    line.quad = {{660, 380}, {920, 380}, {920, 420}, {660, 420}};
    snapshot.lines.push_back(line);
    return snapshot;
}

qreal fittedFontSize(const ScreenshotOcrLine& line, const QTransform& output = {}) {
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    qreal size = 0;
    require(configureScreenshotOcrTextLayout(layout, line, output, QGuiApplication::font(),
                                             Qt::black, {}, &transform, &size),
            "font-size fixture must produce a valid layout");
    require(std::abs(size - layout.fontPixelSize() * std::hypot(transform.m11(), transform.m12())) <
                0.0001,
            "reported font size must include the actual glyph and quad transforms");
    return size;
}

void translationsNeverExceedTheirSourceFontSize() {
    for (const bool vertical : {false, true}) {
        for (const qreal angle : {0.0, 27.0}) {
            auto original = fixture().lines[0];
            original.text = vertical ? QString(18, QChar(0x7530)) : QString(32, QLatin1Char('M'));
            if (vertical) {
                original.direction = ScreenshotOcrTextDirection::Vertical;
                original.quad = {{20, 20}, {60, 20}, {60, 140}, {20, 140}};
            }
            original.quad = QTransform().rotate(angle).map(original.quad);
            const qreal baseline = fittedFontSize(original);
            QVector<ScreenshotOcrLine> translated{original};
            prepareScreenshotOcrTranslationLayout(translated, {original}, {{0}},
                                                  QGuiApplication::font());
            require(translated[0].fontSizeCapRatio && !original.fontSizeCapRatio,
                    "only the translation owns a source font cap");
            for (const QString& text : {QStringLiteral("M"), QString(QChar(0x7530)), original.text,
                                        original.text.repeated(4)}) {
                translated[0].text = text;
                for (const qreal scale : {0.5, 1.0, 1.25, 2.0}) {
                    const auto output = QTransform::fromScale(scale, scale);
                    require(fittedFontSize(translated[0], output) <= baseline * scale + 0.0001,
                            "translation size must remain capped after zoom, rotation and shaping");
                }
            }
            translated[0].text = QStringLiteral("M");
            auto uncapped = translated[0];
            uncapped.fontSizeCapRatio.reset();
            require(fittedFontSize(uncapped) > baseline * 1.5,
                    "short-text regression must exercise enlargement in the uncapped fitter");
            require(std::abs(fittedFontSize(translated[0]) - baseline) < 0.0001,
                    "a short translation can retain the source baseline without filling its box");
            // A vertical box can accommodate several columns before the source size must drop.
            translated[0].text = original.text.repeated(16);
            require(fittedFontSize(translated[0]) < baseline,
                    "long translations may shrink below the cap");
        }
    }
}

void streamingTextKeepsItsFirstGlyphInPlace() {
    ScreenshotOcrLine line;
    line.quad = {{0, 0}, {180, 0}, {180, 24}, {0, 24}};
    line.fontSizeCapRatio = 16.0 / 24;
    ScreenshotOcrTextLayout layout;
    QTransform transform;
    const auto firstCharacter = [&] {
        require(configureScreenshotOcrTextLayout(layout, line, {}, QGuiApplication::font(),
                                                 Qt::black, {}, &transform),
                "configure the Original box translation");
        const auto fragments = layout.rangeFragments({0, 1});
        require(fragments.size() == 1, "one Latin character occupies one selection fragment");
        const auto& fragment = fragments.first();
        return (fragment.localToSource * transform).mapRect(fragment.rect);
    };
    line.text = QStringLiteral("Hi");
    const auto finalFirst = firstCharacter();
    line.translationStreaming = true;
    const auto first = firstCharacter();
    require(first == finalFirst, "identical Original text uses the same preview and final fit");
    line.text += QStringLiteral(" there");
    require(QLineF(first.topLeft(), firstCharacter().topLeft()).length() < 0.5,
            "adding letters keeps a fitting Original prefix anchored");
}

void streamingVerticalTextGrowsDownTheColumn() {
    ScreenshotOcrLine line;
    line.quad = {{0, 0}, {24, 0}, {24, 180}, {0, 180}};
    line.direction = ScreenshotOcrTextDirection::Vertical;
    line.fontSizeCapRatio = 0.6;
    ScreenshotOcrTextLayout layout;
    const auto bounds = [&] {
        QTransform transform;
        require(configureScreenshotOcrTextLayout(layout, line, {}, QGuiApplication::font(),
                                                 Qt::black, {}, &transform),
                "configure the vertical translation layout");
        return transform.mapRect(layout.boundingRect());
    };
    line.translationStreaming = true;
    line.text = QString(QChar(0x7530));
    const auto first = bounds();
    line.text += line.text;
    const auto second = bounds();
    require(std::abs(first.top()) < 0.01 && std::abs(second.top()) < 0.01 &&
                std::abs(second.height() - 2 * first.height()) < 0.01,
            "vertical streaming adds a natural cell below the first one");
    line.translationStreaming = false;
    require(bounds() == second, "the completed Original box keeps the same vertical geometry");
}

void streamingTypeMatchesTheRenderedOcr() {
    struct Sample {
        qreal fontSize;
        QPointF start;
        qreal advance;
    };
    ScreenshotOcrTextLayout layout;
    const auto measure = [&](const ScreenshotOcrLine& line, qreal zoom) {
        QTransform transform;
        qreal size = 0;
        require(configureScreenshotOcrTextLayout(layout, line, QTransform::fromScale(zoom, zoom),
                                                 QGuiApplication::font(), Qt::black, {}, &transform,
                                                 &size),
                "fit the typography sample");
        const auto origin = [&](int index) {
            const auto fragments = layout.rangeFragments({index, 1});
            require(fragments.size() == 1, "measure a single shaped character");
            const auto& cell = fragments.first();
            return (cell.localToSource * transform).mapRect(cell.rect).topLeft();
        };
        return Sample{size, origin(0), QLineF(origin(1), origin(2)).length()};
    };
    for (const bool vertical : {false, true}) {
        ScreenshotOcrLine original;
        original.text = QString(6, vertical ? QChar(0x7530) : QChar(u'H'));
        original.quad = vertical ? QPolygonF{{0, 0}, {24, 0}, {24, 300}, {0, 300}}
                                 : QPolygonF{{0, 0}, {300, 0}, {300, 24}, {0, 24}};
        original.direction = vertical ? ScreenshotOcrTextDirection::Vertical
                                      : ScreenshotOcrTextDirection::Horizontal;
        QVector<ScreenshotOcrLine> translated{original};
        prepareScreenshotOcrTranslationLayout(translated, {original}, {{0}},
                                              QGuiApplication::font());
        auto& line = translated[0];
        for (const qreal zoom : {1.0, 2.0}) {
            const auto source = measure(original, zoom);
            line.text = original.text.left(3);
            line.translationStreaming = false;
            const auto final = measure(line, zoom);
            line.translationStreaming = true;
            const auto prefix = measure(line, zoom);
            require(std::abs(prefix.fontSize - source.fontSize) < zoom &&
                        std::abs(prefix.advance - final.advance) < 0.01,
                    "Original translations use the source font cap and stable natural spacing");
            line.text += original.text.left(2);
            const auto more = measure(line, zoom);
            require(QLineF(more.start, prefix.start).length() < 0.5 &&
                        std::abs(more.advance - prefix.advance) < 0.5 &&
                        std::abs(more.fontSize - prefix.fontSize) < 0.01,
                    "another delta retains the source typography and starting edge");
            line.text = original.text.left(3);
            line.translationStreaming = false;
            const auto completed = measure(line, zoom);
            require(completed.start == final.start && completed.advance == final.advance &&
                        completed.fontSize == final.fontSize,
                    "completion restores the fitted layout of the same translation");
        }
    }
}

void cappedSnapshotsMatchDirectPaintingAtEveryResolution() {
    auto snapshot = fixture();
    snapshot.lines[0].text = QString(32, QLatin1Char('M'));
    const auto source = snapshot.lines;
    prepareScreenshotOcrTranslationLayout(snapshot.lines, source, {{0}}, snapshot.font);
    snapshot.lines[0].text = QStringLiteral("M");
    for (const qreal scale : {0.5, 1.25, 2.0}) {
        auto scaled = snapshot;
        scaled.image = snapshot.image.scaled(qRound(320 * scale), qRound(180 * scale));
        scaled.image.setDevicePixelRatio(1.75);
        QImage expected = scaled.image.copy();
        expected.setDevicePixelRatio(1);
        QPainter painter(&expected);
        ScreenshotOcrTextLayout layout;
        QTransform textTransform;
        const QTransform output(scale, 0, 0, scale, -640 * scale, -360 * scale);
        require(configureScreenshotOcrTextLayout(layout, scaled.lines[0], output, scaled.font,
                                                 scaled.textColor, {}, &textTransform),
                "capped export fixture must fit");
        painter.setTransform(textTransform);
        layout.paint(&painter);
        painter.end();
        const auto rendered = std::async(std::launch::async, [scaled] {
                                  return renderScreenshotRecognitionImage(scaled);
                              }).get();
        require(rendered == expected,
                "worker export must preserve the cap and match direct painting");
        auto uncapped = scaled;
        uncapped.lines[0].fontSizeCapRatio.reset();
        require(rendered != renderScreenshotRecognitionImage(uncapped),
                "export must not silently lose the font cap from its snapshot");
    }
}

void smartMergeExportSamplesTheSourceBeforeTheLiveFillArrives() {
    auto snapshot = fixture();
    const QColor ink(195, 35, 53);
    const QColor background(232, 220, 180);
    snapshot.image.fill(background);
    const QColor outside(18, 36, 55);
    snapshot.image.setPixelColor(19, 55, outside);
    snapshot.image.setPixelColor(85, 18, ink);
    const auto canvasQuad = [&](const QRectF& pixels) {
        const auto box = pixels.translated(snapshot.canvasRect.topLeft());
        return QPolygonF{box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft()};
    };
    auto& line = snapshot.lines[0];
    line.smartMergeTranslation = true;
    line.translationStreaming = true;
    line.text = QStringLiteral("MMMM\nMMMMMMMM");
    line.quad = canvasQuad(QRectF(20, 20, 260, 80));
    line.sourceLineQuads = {canvasQuad(QRectF(20, 20, 220, 18)),
                            canvasQuad(QRectF(20, 82, 260, 18))};
    {
        QPainter painter(&snapshot.image);
        for (const int y : {21, 83})
            for (int x = 24; x < 230; x += 11)
                painter.fillRect(x, y, 3, 15, ink);
    }
    auto prepared = snapshot;
    ScreenshotOcrPresentation presentation;
    presentation.lines = snapshot.lines;
    prepareScreenshotOcrTextColors(presentation, snapshot.image, snapshot.canvasRect);
    prepareScreenshotOcrFillColors(presentation, snapshot.image, snapshot.canvasRect, false);
    prepared.lines = presentation.lines;
    require(prepared.lines[0].sourceTextColor == ink &&
                prepared.lines[0].backgroundFillColor == background,
            "the reference overlay recovers both colors");
    QRect pixels;
    prepared.filteredImage = renderScreenshotOcrFilteredImage(snapshot.image, snapshot.canvasRect,
                                                              presentation, Qt::white, 1, &pixels);
    prepared.filteredCanvasRect =
        screenshotOcrFilteredImageCanvasRect(snapshot.canvasRect, snapshot.image.size(), pixels);
    const auto exported = renderScreenshotRecognitionImage(snapshot);
    require(exported == renderScreenshotRecognitionImage(prepared) &&
                exported.pixelColor(25, 23) == background &&
                exported.pixelColor(85, 18) == background && exported.pixelColor(19, 55) == outside,
            "early and prepared exports erase protruding source ink and preserve adjacent content");
    bool foundInk = false;
    for (int y = 20; y < 100 && !foundInk; ++y)
        for (int x = 20; x < 280 && !foundInk; ++x)
            foundInk = exported.pixelColor(x, y) == ink;
    require(foundInk, "the exported translation paints in the source ink color");

    snapshot.displayedBackgroundOnly = true;
    const auto currentView = renderScreenshotRecognitionImage(snapshot);
    require(!currentView.isNull() && currentView.pixelColor(85, 18) == ink &&
                currentView != exported,
            "an image export keeps the visible pixels before the filter arrives");
    prepared.displayedBackgroundOnly = true;
    require(renderScreenshotRecognitionImage(prepared) == exported,
            "image export includes a filter as soon as it is displayed");
    snapshot.lines.clear();
    require(renderScreenshotRecognitionImage(snapshot).cacheKey() == snapshot.image.cacheKey(),
            "an empty recognition view exports the shared base raster directly");
}

void nativeBlurLuminanceMatchesConvertedPixels() {
    const QPolygonF quad{{0, 0}, {4, 0}, {4, 4}, {0, 4}};
    for (const auto format :
         {QImage::Format_RGB32, QImage::Format_ARGB32, QImage::Format_ARGB32_Premultiplied}) {
        QImage image(4, 4, format);
        for (int i = 0; i < 256; ++i) {
            image.fill(QColor(i, 255 - i, (i * 37) % 256));
            if (image.hasAlphaChannel())
                image.setPixelColor(2, 1, QColor(0, 0, 0, 120));
            const auto native = ScreenshotOcrLuminanceRange::sample(image, image.rect(), quad);
            const auto converted = image.convertToFormat(QImage::Format_RGBA8888);
            require(native == ScreenshotOcrLuminanceRange::sample(converted, image.rect(), quad) &&
                        native.minimum == native.maximum,
                    "native luminance must match QColor and ignore translucent pixels");
        }
    }
}

void blurContrastUsesTheRenderedTintWithoutChangingSourceInk() {
    auto snapshot = fixture();
    snapshot.image = QImage(600, 240, QImage::Format_ARGB32_Premultiplied);
    snapshot.image.fill(QColor(48, 52, 65));
    {
        QPainter painter(&snapshot.image);
        painter.fillRect(300, 0, 300, 240, QColor(174, 148, 127));
        for (int x = 124; x < 476; x += 11)
            painter.fillRect(x, 103, 6, 18, Qt::white);
    }
    snapshot.canvasRect = QRectF(-100, 50, 300, 120);
    snapshot.lines[0].quad = {{-40, 100}, {140, 100}, {140, 112}, {-40, 112}};
    ScreenshotOcrPresentation worker;
    worker.lines = snapshot.lines;
    prepareScreenshotOcrTextColors(worker, snapshot.image, snapshot.canvasRect);
    prepareScreenshotOcrFillColors(worker, snapshot.image, snapshot.canvasRect, false);
    auto live = worker;
    for (const auto tint : {Qt::white, Qt::black}) {
        const auto renderedBackground =
            renderScreenshotOcrBackground(snapshot.image, snapshot.canvasRect, worker, tint);
        require(renderedBackground.applyContrast(worker),
                "a successful render must supply contrast");
        snapshot.filteredImage = renderedBackground.image;
        snapshot.filteredCanvasRect = renderedBackground.canvasRect;
        const auto cropOrigin =
            ((snapshot.filteredCanvasRect.topLeft() - snapshot.canvasRect.topLeft()) * 2).toPoint();
        require(!snapshot.filteredImage.isNull() && cropOrigin != QPoint() &&
                    snapshot.filteredImage.pixelColor(QPoint(200, 112) - cropOrigin) !=
                        snapshot.filteredImage.pixelColor(QPoint(400, 112) - cropOrigin),
                "the cropped background must retain the blur on both sides of the split");
        require(!ScreenshotOcrBackground{}.applyContrast(worker) &&
                    worker.lines.at(0).blurredBackground == renderedBackground.luminance.at(0),
                "failed renders must not clear a previously measured contrast");
        require(live.applyPreparedColors(worker) && !live.applyPreparedColors(worker),
                "only a change to the rendered tint must invalidate the live text");
        snapshot.lines = live.lines;
        require(snapshot.lines.at(0).sourceTextColor == Qt::white &&
                    !snapshot.lines.at(0).backgroundFillColor.isValid(),
                "blur contrast must not overwrite the original ink or enable solid fill");
        auto reference = snapshot;
        reference.lines[0].blurredBackground = {};
        reference.lines[0].sourceTextColor = tint == Qt::white ? Qt::black : Qt::white;
        const auto rendered = renderScreenshotRecognitionImage(snapshot);
        require(!rendered.isNull() && rendered == renderScreenshotRecognitionImage(reference),
                "light blur needs black text and dark blur must restore readable white ink");
        reference.lines[0].sourceTextColor = tint;
        require(rendered != renderScreenshotRecognitionImage(reference),
                "the comparison must include visible text");
    }
}

void overflowingSingleLineTranslationWrapsInExport() {
    auto snapshot = fixture();
    const QRect footprint(20, 20, 112, 48);
    const QRectF bounds = QRectF(footprint).translated(snapshot.canvasRect.topLeft());
    auto& line = snapshot.lines[0];
    line.quad = {bounds.topLeft(), bounds.topRight(), bounds.bottomRight(), bounds.bottomLeft()};
    const auto source = snapshot.lines;
    prepareScreenshotOcrTranslationLayout(snapshot.lines, source, {{0}}, snapshot.font);
    snapshot.lines[0].text = QStringLiteral("MMMMMM ").repeated(6).trimmed();

    const QImage rendered = renderScreenshotRecognitionImage(snapshot);
    require(rendered.size() == snapshot.image.size(),
            "overflowing translation exports at full size");
    int inkBands = 0;
    bool previousRowHasInk = false;
    for (int y = 0; y < rendered.height(); ++y) {
        bool rowHasInk = false;
        for (int x = 0; x < rendered.width(); ++x) {
            const QRgb pixel = rendered.pixel(x, y);
            if (pixel != snapshot.image.pixel(x, y)) {
                require(footprint.contains(x, y),
                        "wrapped translation stays inside the source box");
                rowHasInk = rowHasInk || qRed(pixel) < 100;
            }
        }
        if (rowHasInk && !previousRowHasInk)
            ++inkBands;
        previousRowHasInk = rowHasInk;
    }
    require(inkBands >= 2, "overflowing translation must paint on multiple rows in the export");
}

void rendersNativeCoordinatesAndPreservesSource() {
    auto snapshot = fixture();
    snapshot.image.setDevicePixelRatio(2.0);
    const QImage source = snapshot.image;
    const QImage rendered = renderScreenshotRecognitionImage(snapshot);
    require(rendered.size() == source.size() && rendered.devicePixelRatio() == 1.0,
            "export retains physical image resolution regardless of display DPR");
    require(snapshot.image == source, "worker render must not mutate source image");
    require(rendered.pixelColor(0, 0) == source.pixelColor(0, 0),
            "non-text image pixels are preserved");
    int textPixels = 0;
    for (int y = 0; y < rendered.height(); ++y) {
        for (int x = 0; x < rendered.width(); ++x) {
            if (rendered.pixelColor(x, y) != source.pixelColor(x, y)) {
                require(QRect(20, 20, 260, 40).contains(x, y), "text stays in its output quad");
                ++textPixels;
            }
        }
    }
    require(textPixels > 100, "recognized text is rasterized");
    snapshot.lines.clear();
    require(renderScreenshotRecognitionImage(snapshot).pixelColor(70, 30) ==
                source.pixelColor(70, 30),
            "pending and empty recognition preserve the currently displayed source");
}
void displayedBackgroundAndEffectsAreAppliedOnce() {
    auto snapshot = fixture();
    snapshot.lines.clear();
    snapshot.filteredImage = QImage(40, 20, QImage::Format_ARGB32_Premultiplied);
    snapshot.filteredImage.fill(Qt::green);
    snapshot.filteredCanvasRect = QRectF(680, 380, 40, 20);
    QImage image = renderScreenshotRecognitionImage(snapshot);
    require(image.pixelColor(45, 25) == QColor(Qt::green) &&
                image.pixelColor(39, 25) == snapshot.image.pixelColor(39, 25),
            "displayed filtered patch uses canvas coordinates without covering other image pixels");
    snapshot.resultStyle = {16, 8, Qt::black};
    image = renderScreenshotRecognitionImage(snapshot);
    require(image.size() == QSize(336, 196) && image.pixelColor(53, 33) == QColor(Qt::green),
            "shadow padding is applied exactly once after recognition composition");
    require(image.pixelColor(8, 8).alpha() < 255, "rounded result corners preserve transparency");
}
void effectsScaleOnceForEverySelectionShape() {
    for (const auto type :
         {ScreenshotSelectionBorderType::Shadow, ScreenshotSelectionBorderType::Border}) {
        for (const qreal scale : {0.5, 1.25, 2.0}) {
            for (const bool shaped : {false, true}) {
                auto snapshot = fixture();
                snapshot.lines.clear();
                snapshot.image = snapshot.image.scaled(qRound(320 * scale), qRound(180 * scale));
                snapshot.resultStyle = {16, 48, Qt::black};
                snapshot.resultStyle.borderType = type;
                snapshot.resultStyle.borderWidth = 48;
                if (shaped)
                    snapshot.resultStyle.region =
                        QRegion(0, 0, 320, 180).subtracted(QRect(100, 40, 120, 100));
                const auto rendered = renderScreenshotRecognitionImage(snapshot);
                const int padding = qRound(48 * scale);
                require(
                    rendered.size() == snapshot.image.size() + QSize(2 * padding, 2 * padding),
                    "recognition effects scale from canvas units once for every selection shape");
                require(rendered == ScreenshotResultCompositor::compose(
                                        snapshot.image, ScreenshotResultCompositor::scaledStyle(
                                                            snapshot.resultStyle, scale)),
                        "recognition and ordinary exports must use the same output style");
            }
        }
    }
}

void compoundSelectionClipsRecognizedText() {
    auto snapshot = fixture();
    snapshot.resultStyle.region = QRegion(0, 0, 320, 180).subtracted(QRegion(80, 0, 80, 100));
    const auto frozen = snapshot;
    snapshot.resultStyle.region = QRegion(0, 0, 320, 180);
    const QImage rendered = renderScreenshotRecognitionImage(frozen);
    require(rendered.pixelColor(100, 30).alpha() == 0 &&
                rendered.pixelColor(20, 100).alpha() == 255,
            "recognition exports clip source and recognized text with frozen geometry");
    auto scaled = frozen;
    scaled.image = scaled.image.scaled(640, 360);
    const QImage large = renderScreenshotRecognitionImage(scaled);
    require(large.pixelColor(200, 60).alpha() == 0 && large.pixelColor(40, 200).alpha() == 255,
            "recognition shape follows image backing scale");
}

void compactionFollowsRecognitionRendering() {
    for (auto type :
         {ScreenshotSelectionBorderType::Shadow, ScreenshotSelectionBorderType::Border}) {
        for (int shadow : {0, 3, 6}) {
            for (qreal scale : {1.0, 1.5, 2.0}) {
                auto snapshot = fixture();
                snapshot.image = snapshot.image.scaled(qRound(320 * scale), qRound(180 * scale));
                snapshot.resultStyle = {
                    6, shadow, Qt::black,
                    ScreenshotRegionGeometry(
                        QRegion(0, 0, 100, 180).united(QRegion(220, 0, 100, 180)))};
                snapshot.resultStyle.borderType = type;
                snapshot.resultStyle.borderWidth = shadow;
                if (type == ScreenshotSelectionBorderType::Border)
                    snapshot.resultStyle.shadowWidth = 11;
                const auto reference = renderScreenshotRecognitionImage(snapshot);
                snapshot.layoutCompaction = {true, 4};
                const auto originalQuad = snapshot.lines.first().quad;
                const auto actual = renderScreenshotRecognitionImage(snapshot);
                const int padding = qRound(shadow * scale);
                const QSize footprint(qRound(100 * scale) + 2 * padding,
                                      qRound(180 * scale) + 2 * padding);
                const int spacing = qRound(4 * scale);
                QImage expected(2 * footprint.width() + spacing, footprint.height(),
                                QImage::Format_ARGB32_Premultiplied);
                expected.fill(Qt::transparent);
                QPainter painter(&expected);
                painter.drawImage(QPoint(), reference, QRect(QPoint(), footprint));
                painter.drawImage(QPoint(footprint.width() + spacing, 0), reference,
                                  QRect(QPoint(qRound(220 * scale), 0), footprint));
                painter.end();
                require(actual == expected && snapshot.lines.first().quad == originalQuad,
                        "recognition compaction preserves text, active effect pixels and spacing");
            }
        }
    }
}

void completedRenderingReleasesCompositorCaches() {
    auto snapshot = fixture();
    snapshot.resultStyle = {
        6, 3, Qt::black,
        ScreenshotRegionGeometry(QRegion(0, 0, 100, 180).united(QRegion(220, 0, 100, 180)))};
    snapshot.layoutCompaction = {true, 4};
    const auto verify = [snapshot] {
        const auto rendered = renderScreenshotRecognitionImage(snapshot);
        const auto caches = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
        require(!rendered.isNull() && caches.retainedBytes == 0 &&
                    caches.regionCacheRetainedBytes == 0 && caches.regionPathCacheElements == 0 &&
                    !screenshotLayoutCompactionCache.plan,
                "completed recognition rendering releases worker compositor caches");
        require(renderScreenshotRecognitionImage(snapshot, [] { return true; }).isNull(),
                "canceled recognition rendering publishes no image");
        require(!screenshotLayoutCompactionCache.plan,
                "canceled rendering leaves no worker layout cache");
    };
    std::async(std::launch::async, verify).get();
}

void plainRectangleSkipsBackgroundSampling() {
    auto snapshot = fixture();
    int cancellationChecks = 0;
    const auto cancelled = [&] {
        ++cancellationChecks;
        return false;
    };
    const auto plain = renderScreenshotRecognitionImage(snapshot, cancelled);
    const int plainChecks = cancellationChecks;

    snapshot.resultStyle.backgroundOpacityPercent = 75;
    snapshot.resultStyle.backgroundBlurPercent = 100;
    cancellationChecks = 0;
    const auto styled = renderScreenshotRecognitionImage(snapshot, cancelled);
    require(!plain.isNull() && styled == plain, "invisible background effects preserve the crop");
    require(cancellationChecks == plainChecks,
            "plain recognition rectangles must skip cancellable background sampling and blur");
}

void retainedBackgroundUsesOriginalCapture() {
    for (bool compact : {false, true}) {
        auto snapshot = fixture();
        snapshot.resultStyle = {
            12, 6, Qt::black,
            ScreenshotRegionGeometry(QRegion(0, 0, 100, 180) + QRect(220, 0, 100, 180))};
        snapshot.resultStyle.backgroundOpacityPercent = 50;
        snapshot.layoutCompaction = {compact, 8};
        QImage capture(360, 220, QImage::Format_ARGB32_Premultiplied);
        capture.fill(QColor(80, 140, 220));
        snapshot.backgroundSources = {{capture, snapshot.canvasRect.adjusted(-20, -20, 20, 20)}};
        snapshot.filteredImage = snapshot.image;
        snapshot.filteredImage.fill(Qt::green);
        snapshot.filteredCanvasRect = snapshot.canvasRect;
        const auto result = renderScreenshotRecognitionImage(snapshot);
        require(!result.isNull(), "recognition result with retained background renders");
        const int gapX = compact ? 116 : 166;
        const auto gap = result.pixelColor(gapX, 150);
        require(
            gap.blue() > gap.green() && gap.alpha() > 0 && gap.alpha() < 200,
            "recognition export gaps use capture pixels, not recognized text or filtered patches");
        require(result.pixelColor(50, 150) == QColor(Qt::green),
                "recognition result inside selected regions keeps full opacity");
        require(result.pixelColor(0, 0).alpha() > 0,
                "recognition exports retain captured pixels beyond the selection bounds");
    }
}

void layoutModesAndTransformsRenderOnWorkers() {
    for (bool vertical : {false, true}) {
        for (bool paragraph : {false, true}) {
            auto snapshot = fixture();
            snapshot.lines[0].direction = vertical ? ScreenshotOcrTextDirection::Vertical
                                                   : ScreenshotOcrTextDirection::Horizontal;
            snapshot.lines[0].paragraph = paragraph;
            snapshot.lines[0].text =
                QString::fromUtf8("繁體文字 Á العربية 👩‍💻");
            snapshot.lines[0].quad = {{675, 375}, {820, 390}, {805, 525}, {660, 510}};
            const QImage expected = renderScreenshotRecognitionImage(snapshot);
            auto result = std::async(std::launch::async, [snapshot]() {
                return renderScreenshotRecognitionImage(snapshot);
            });
            require(
                !expected.isNull() && result.get() == expected,
                "Unicode, vertical and paragraph layout are deterministic on independent workers");
            if (expected == snapshot.image)
                std::cerr << "empty layout vertical=" << vertical << " paragraph=" << paragraph
                          << '\n';
            require(expected != snapshot.image, "transformed Unicode text produces visible pixels");
        }
    }
}
void sourceRowsSurviveImageExportOnWorkers() {
    auto snapshot = fixture();
    snapshot.image = QImage(360, 160, QImage::Format_ARGB32_Premultiplied);
    snapshot.image.fill(Qt::white);
    snapshot.canvasRect = QRectF(-180, -80, 360, 160);
    auto& line = snapshot.lines[0];
    line.text = QString(31, QChar(0x7530));
    line.paragraph = true;
    line.quad = QPolygonF(QRectF(-150, -50, 300, 96));
    line.quad.removeLast();
    for (const QRectF& row :
         {QRectF(-150, -50, 300, 24), QRectF(-150, -14, 300, 24), QRectF(-150, 22, 180, 24)}) {
        QPolygonF quad(row);
        quad.removeLast();
        line.sourceLineQuads.push_back(quad);
    }
    const QImage expected = renderScreenshotRecognitionImage(snapshot);
    auto worker = std::async(std::launch::async,
                             [snapshot]() { return renderScreenshotRecognitionImage(snapshot); });
    require(worker.get() == expected, "source row export is deterministic on a worker thread");
    const auto inkBounds = [&](const QRect& region) {
        QRect bounds;
        for (int y = region.top(); y <= region.bottom(); ++y) {
            for (int x = region.left(); x <= region.right(); ++x) {
                if (expected.pixelColor(x, y).red() < 80)
                    bounds = bounds.united(QRect(x, y, 1, 1));
            }
        }
        return bounds;
    };
    for (const QRect& row :
         {QRect(30, 30, 300, 24), QRect(30, 66, 300, 24), QRect(30, 102, 180, 24)}) {
        const QRect ink = inkBounds(row);
        require(ink.width() >= row.width() * 0.9 && ink.height() >= row.height() * 0.65,
                "image export preserves the full source rows and shorter final row");
    }
    require(inkBounds(QRect(30, 56, 300, 8)).isEmpty() &&
                inkBounds(QRect(30, 92, 300, 8)).isEmpty() &&
                inkBounds(QRect(212, 102, 118, 24)).isEmpty(),
            "image export preserves source line gaps and the shorter final row boundary");
    line.sourceLineQuads.clear();
    const QImage fallback = renderScreenshotRecognitionImage(snapshot);
    line.sourceLineQuads = {line.quad, line.quad};
    require(renderScreenshotRecognitionImage(snapshot) == fallback,
            "image export falls back to paragraph layout for overlapping source rows");
}
void largeWorkerOutputRetainsManagedOwnership() {
    auto snapshot = fixture();
    snapshot.image = snowCanvasAllocateImage(QSize(1025, 513), QImage::Format_ARGB32_Premultiplied);
    require(!snapshot.image.isNull(), "large recognition fixture must allocate");
    snapshot.image.fill(Qt::white);
    snapshot.image.setDevicePixelRatio(2.0);
    const auto* original = snapshot.image.constBits();
    auto worker = std::async(std::launch::async,
                             [snapshot] { return renderScreenshotRecognitionImage(snapshot); });
    QImage rendered = worker.get();
    require(!rendered.isNull() && rendered.constBits() != original &&
                snapshot.image.constBits() == original && snapshot.image.devicePixelRatio() == 2.0,
            "recognition must detach into owned output without altering its capture lease");
    const auto* middle = rendered.constBits() + rendered.sizeInBytes() / 2;
    require(snow::test_support::virtualMemoryMapped(middle),
            "recognition output must own live mapped storage");
    rendered = {};
    require(!snow::test_support::virtualMemoryMapped(middle),
            "completed worker output must release its final pixel pages");
}

void cancellationAndInvalidInputNeverPublishPartialImages() {
    auto snapshot = fixture();
    int polls = 0;
    require(renderScreenshotRecognitionImage(snapshot, [&]() { return ++polls >= 2; }).isNull(),
            "mid-render cancellation discards partial output");
    snapshot.canvasRect = {};
    require(renderScreenshotRecognitionImage(snapshot).isNull(),
            "invalid geometry fails rendering");
    snapshot = fixture();
    snapshot.lines[0].quad[0].setX(std::numeric_limits<qreal>::quiet_NaN());
    require(renderScreenshotRecognitionImage(snapshot) == snapshot.image,
            "malformed text geometry cannot corrupt the exported image");
}
} // namespace
int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
#if defined(Q_OS_WIN)
    if (QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) < 0 ||
        QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc")) < 0)
        return 3;
    QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI")));
#endif

    try {
        overflowingSingleLineTranslationWrapsInExport();
        if (application.arguments().contains(QStringLiteral("--overflow-wrap-only")))
            return 0;
        translationsNeverExceedTheirSourceFontSize();
        streamingTextKeepsItsFirstGlyphInPlace();
        streamingVerticalTextGrowsDownTheColumn();
        streamingTypeMatchesTheRenderedOcr();
        cappedSnapshotsMatchDirectPaintingAtEveryResolution();
        smartMergeExportSamplesTheSourceBeforeTheLiveFillArrives();
        nativeBlurLuminanceMatchesConvertedPixels();
        blurContrastUsesTheRenderedTintWithoutChangingSourceInk();
        rendersNativeCoordinatesAndPreservesSource();
        displayedBackgroundAndEffectsAreAppliedOnce();
        effectsScaleOnceForEverySelectionShape();
        compoundSelectionClipsRecognizedText();
        compactionFollowsRecognitionRendering();
        completedRenderingReleasesCompositorCaches();
        plainRectangleSkipsBackgroundSampling();
        retainedBackgroundUsesOriginalCapture();
        layoutModesAndTransformsRenderOnWorkers();
        sourceRowsSurviveImageExportOnWorkers();
        cancellationAndInvalidInputNeverPublishPartialImages();
        largeWorkerOutputRetainsManagedOwnership();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
