#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotocrtranslationspace.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "../src/presentation/ocr/screenshotocrluminance.h"
#include "../../test-support/virtualmemory.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QPainter>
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
    line.textState = ScreenshotOcrTextState::StreamingTranslation;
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
    line.textState = ScreenshotOcrTextState::StreamingTranslation;
    line.text = QString(QChar(0x7530));
    const auto first = bounds();
    line.text += line.text;
    const auto second = bounds();
    require(std::abs(first.top()) < 0.01 && std::abs(second.top()) < 0.01 &&
                std::abs(second.height() - 2 * first.height()) < 0.01,
            "vertical streaming adds a natural cell below the first one");
    line.textState = ScreenshotOcrTextState::Translated;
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
            line.textState = ScreenshotOcrTextState::Translated;
            const auto final = measure(line, zoom);
            line.textState = ScreenshotOcrTextState::StreamingTranslation;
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
            line.textState = ScreenshotOcrTextState::Translated;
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
    line.textState = ScreenshotOcrTextState::StreamingTranslation;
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

void mutedSourceInkSurvivesItsOwnBlur() {
    auto snapshot = fixture();
    const QColor gray(141, 142, 143);
    snapshot.image.fill(Qt::white);
    {
        QPainter painter(&snapshot.image);
        for (int x = 24; x < 276; x += 11)
            painter.fillRect(x, 26, 3, 28, gray);
    }
    ScreenshotOcrPresentation overlay;
    overlay.lines = snapshot.lines;
    prepareScreenshotOcrTextColors(overlay, snapshot.image, snapshot.canvasRect);
    const auto background =
        renderScreenshotOcrBackground(snapshot.image, snapshot.canvasRect, overlay, Qt::white);
    require(background.applyContrast(overlay), "measure the blurred gray strokes");
    const auto& line = overlay.lines.at(0);
    require(line.sourceTextColor == gray &&
                !line.blurredBackground.readable(snow_shot::presentation::relativeLuminance(gray)),
            "the blurred strokes must push the sampled gray below the strict contrast threshold");
    snapshot.filteredImage = background.image;
    snapshot.filteredCanvasRect = background.canvasRect;
    snapshot.lines = overlay.lines;
    const auto rendered = renderScreenshotRecognitionImage(snapshot);
    snapshot.lines[0].blurredBackground = {};
    require(!rendered.isNull() && rendered == renderScreenshotRecognitionImage(snapshot),
            "the measured blur must preserve the sampled gray in the exported overlay");
    snapshot.lines[0].sourceTextColor = Qt::black;
    require(rendered != renderScreenshotRecognitionImage(snapshot),
            "the export must actually paint the gray label");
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
    // A smart-merged row outside the viewport triggers background preparation for the full image.
    ScreenshotOcrLine merged;
    merged.smartMergeTranslation = true;
    merged.text = QStringLiteral("Merged");
    merged.quad = {{-30, 70}, {30, 70}, {30, 82}, {-30, 82}};
    snapshot.lines.push_back(merged);
    ScreenshotOcrPresentation worker;
    worker.lines = snapshot.lines;
    prepareScreenshotOcrTextColors(worker, snapshot.image, snapshot.canvasRect);
    prepareScreenshotOcrFillColors(worker, snapshot.image, snapshot.canvasRect, false);
    auto early = snapshot;
    early.colorCache = worker.colorCache;
    early.visibleCanvasRect = QRectF(-50, 90, 200, 40);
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
        if (tint == Qt::white)
            require(renderScreenshotRecognitionImage(early) == rendered.copy(100, 80, 400, 80),
                    "early export must match the prepared contrast and crop at native resolution");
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

void exportResolvesInkBeforePlacement() {
    for (const bool darkPage : {false, true}) {
        auto snapshot = fixture();
        snapshot.image = QImage(400, 36, QImage::Format_RGB32);
        snapshot.image.fill(darkPage ? Qt::black : Qt::white);
        snapshot.canvasRect = snapshot.image.rect();
        snapshot.translationBackground.emplace().solidFill = true;
        QPainter painter(&snapshot.image);
        const QRect box(16, 6, 64, 24);
        painter.fillRect(box, Qt::black);
        painter.setPen(Qt::white);
        auto font = snapshot.font;
        font.setPixelSize(20);
        painter.setFont(font);
        painter.drawText(box, Qt::AlignCenter, QStringLiteral("Hello"));
        painter.end();
        auto& source = snapshot.lines[0];
        source.text = QStringLiteral("Hello");
        source.quad = {{16, 6}, {80, 6}, {80, 30}, {16, 30}};
        ScreenshotOcrPresentation overlay;
        overlay.lines = snapshot.lines;
        prepareScreenshotOcrTranslationLayout(overlay.lines, snapshot.lines, {{0}}, snapshot.font,
                                              true);
        overlay.setLineText(0, QStringLiteral("Show all information"),
                            ScreenshotOcrTextState::Translated);
        overlay.translationSpace = snow_shot::presentation::analyzeTranslationSpace(
            snapshot.image, snapshot.canvasRect, overlay.lines);
        (void)overlay.applyTranslationRects(
            snow_shot::presentation::TranslationFitter(overlay.translationSpace)
                .fit(overlay.lines, snapshot.font, snapshot.textColor));
        snapshot.lines = overlay.lines;
        const auto early = renderScreenshotRecognitionImage(snapshot);
        const auto previewRect = snapshot.lines.first().translationRect;

        prepareScreenshotOcrTextColors(overlay, snapshot.image, snapshot.canvasRect);
        prepareScreenshotOcrFillColors(overlay, snapshot.image, snapshot.canvasRect, true);
        const auto background =
            renderScreenshotOcrBackground(snapshot.image, snapshot.canvasRect, overlay, {});
        require(background.applyContrast(overlay), "sample the rendered background");
        snapshot.filteredImage = background.image;
        snapshot.filteredCanvasRect = background.canvasRect;
        snapshot.displayedBackgroundOnly = true;
        (void)overlay.applyTranslationRects(
            snow_shot::presentation::TranslationFitter(overlay.translationSpace)
                .fit(overlay.lines, snapshot.font, snapshot.textColor));
        require(overlay.lines[0].translationRect.isEmpty() != darkPage,
                "only the dark page can accommodate extra white lettering");
        snapshot.lines = overlay.lines;
        const auto expected = renderScreenshotRecognitionImage(snapshot);
        require(!early.isNull() && early == expected,
                "copy before color sampling must match the final contrasting placement");
        snapshot.lines.first().translationRect = previewRect;
        require(renderScreenshotRecognitionImage(snapshot) != expected,
                "the fixture must expose a visible difference with stale placement");
        snapshot.translationSpace = overlay.translationSpace;
        snapshot.translationPlacement.emplace(snapshot.image, snapshot.canvasRect, snapshot.lines);
        require(renderScreenshotRecognitionImage(snapshot) == expected,
                "a detached copy with a ready background must still fit its latest text and ink");
    }
}

void mappedCopiesReserveSpaceForUnfinishedNeighbors() {
    snow_shot::presentation::TranslationLayoutInput source;
    source.image = QImage(182, 26, QImage::Format_RGB32);
    source.image.fill(Qt::white);
    source.canvas = source.image.rect();
    source.lines = {{QString(7, u'W'), 1, {{0, 1}, {60, 1}, {60, 25}, {0, 25}}},
                    {QStringLiteral("It"), 1, {{122, 1}, {182, 1}, {182, 25}, {122, 25}}}};
    for (auto& line : source.lines) {
        line.fontSizeCapRatio = 0.8;
        line.textState = ScreenshotOcrTextState::Translated;
    }
    source.pending = {1};
    auto pin = fixture();
    pin.image = QImage(26, 182, QImage::Format_RGB32);
    pin.image.fill(Qt::white);
    pin.filteredImage = pin.image;
    pin.filteredCanvasRect = pin.canvasRect = pin.image.rect();
    pin.lines = source.lines;
    const QTransform rotate(0, 1, -1, 0, 26, 0);
    for (auto& line : pin.lines)
        line.quad = rotate.map(line.quad);
    pin.translationSpace = source.resolveSpace({});
    snow_shot::presentation::TranslationFitter fitter(pin.translationSpace);
    const auto reserved = fitter.fit(source.lines, pin.font, pin.textColor, source.pending);
    const auto settled = fitter.fit(source.lines, pin.font, pin.textColor);
    require(reserved.at(0).width() < settled.at(0).width(),
            "the neighboring translation still has a share of the gap");
    auto expected = pin;
    for (int i = 0; i < expected.lines.size(); ++i)
        expected.lines[i].translationRect = reserved.at(i);
    pin.translationPlacement = source;
    const auto immediate = renderScreenshotRecognitionImage(pin);
    require(!immediate.isNull() && immediate == renderScreenshotRecognitionImage(expected),
            "a rotated copy maps the original placement with its neighbor reservation");
    pin.translationPlacement->pending.clear();
    require(renderScreenshotRecognitionImage(pin) != immediate,
            "the copy only borrows the rest of the gap after completion");
}

void expandedExportPreservesOriginalBackground() {
    for (bool merge : {false, true}) {
        auto snapshot = fixture();
        QPainter painter(&snapshot.image);
        painter.fillRect(230, 0, 1, 180, Qt::darkGray);
        painter.fillRect(28, 25, 30, 15, Qt::black);
        painter.end();
        auto& source = snapshot.lines[0];
        source.text = QStringLiteral("Test");
        source.quad = {{660, 380}, {704, 380}, {704, 404}, {660, 404}};
        ScreenshotOcrPresentation overlay;
        overlay.lines = snapshot.lines;
        prepareScreenshotOcrTranslationLayout(overlay.lines, snapshot.lines, {{0}}, snapshot.font,
                                              merge);
        overlay.setLineText(0, QStringLiteral("Show more information about this option"),
                            ScreenshotOcrTextState::Translated);
        const auto original = overlay;
        overlay.translationSpace = snow_shot::presentation::analyzeTranslationSpace(
            snapshot.image, snapshot.canvasRect, overlay.lines);
        (void)overlay.applyTranslationRects(
            snow_shot::presentation::TranslationFitter(overlay.translationSpace)
                .fit(overlay.lines, snapshot.font, snapshot.textColor));
        const auto& line = overlay.lines.first();
        require(fittedFontSize(line) > fittedFontSize(original.lines.first()) &&
                    line.displayQuad().boundingRect().right() < 870,
                "the export can use the open space up to the rule");
        require(screenshotOcrFilterRegion(overlay, snapshot.canvasRect, snapshot.image.size()) ==
                    screenshotOcrFilterRegion(original, snapshot.canvasRect, snapshot.image.size()),
                "translation placement must preserve the source filter region");
        for (bool solid : {true, false}) {
            auto before = original;
            auto after = overlay;
            const auto filter = [&](ScreenshotOcrPresentation& presentation) {
                prepareScreenshotOcrFillColors(presentation, snapshot.image, snapshot.canvasRect,
                                               solid);
                return renderScreenshotOcrFilteredImage(snapshot.image, snapshot.canvasRect,
                                                        presentation, Qt::white);
            };
            require(filter(before) == filter(after),
                    "expanded text must not enlarge the filled or blurred background");
        }
        snapshot.lines = overlay.lines;
        snapshot.displayedBackgroundOnly = true;
        const auto rendered = renderScreenshotRecognitionImage(snapshot);
        require(rendered.copy(72, 0, 155, 180) != snapshot.image.copy(72, 0, 155, 180) &&
                    rendered.copy(229, 0, 91, 180) == snapshot.image.copy(229, 0, 91, 180),
                "translated glyphs paint outside the OCR box without touching the divider");
        snapshot.visibleCanvasRect = QRectF(712, 360, 155, 180);
        require(renderScreenshotRecognitionImage(snapshot) == rendered.copy(72, 0, 155, 180),
                "a crop outside the source box contains the same expanded text");
    }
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
void displayedBackgroundUsesCanvasCoordinates() {
    auto snapshot = fixture();
    snapshot.lines.clear();
    snapshot.filteredImage = QImage(40, 20, QImage::Format_ARGB32_Premultiplied);
    snapshot.filteredImage.fill(Qt::green);
    snapshot.filteredCanvasRect = QRectF(680, 380, 40, 20);
    QImage image = renderScreenshotRecognitionImage(snapshot);
    require(image.pixelColor(45, 25) == QColor(Qt::green) &&
                image.pixelColor(39, 25) == snapshot.image.pixelColor(39, 25),
            "displayed filtered patch uses canvas coordinates without covering other image pixels");
}

void viewportCropAndOpacityPreserveSourceCoordinates() {
    for (const qreal scale : {0.5, 1.25, 2.0}) {
        auto snapshot = fixture();
        snapshot.image = snapshot.image.scaled(qRound(320 * scale), qRound(180 * scale));
        snapshot.filteredImage = QImage(40, 20, QImage::Format_ARGB32_Premultiplied);
        snapshot.filteredImage.fill(Qt::green);
        snapshot.filteredCanvasRect = QRectF(680, 440, 40, 20);
        const auto full = renderScreenshotRecognitionImage(snapshot);
        snapshot.visibleCanvasRect = QRectF(660, 380, 200, 120);
        const auto crop = full.copy(qRound(20 * scale), qRound(20 * scale), qRound(200 * scale),
                                    qRound(120 * scale));
        require(!crop.isNull() && renderScreenshotRecognitionImage(snapshot) == crop,
                "a pin crop keeps filtered pixels and text in source coordinates");
        snapshot.outputOpacity = 0.5;
        const auto translucent = renderScreenshotRecognitionImage(snapshot);
        const auto patch = translucent.pixelColor(qRound(32 * scale), qRound(68 * scale));
        require(translucent.size() == crop.size() && patch == QColor(0, 255, 0, 128) &&
                    translucent.pixelColor(0, 0).alpha() == 128,
                "apply pin opacity once to both the image and the recognition overlay");
        require(renderScreenshotRecognitionImage(snapshot, [] { return true; }).isNull(),
                "cancelled viewport rendering publishes no image");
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
        exportResolvesInkBeforePlacement();
        mappedCopiesReserveSpaceForUnfinishedNeighbors();
        expandedExportPreservesOriginalBackground();
        translationsNeverExceedTheirSourceFontSize();
        streamingTextKeepsItsFirstGlyphInPlace();
        streamingVerticalTextGrowsDownTheColumn();
        streamingTypeMatchesTheRenderedOcr();
        cappedSnapshotsMatchDirectPaintingAtEveryResolution();
        smartMergeExportSamplesTheSourceBeforeTheLiveFillArrives();
        nativeBlurLuminanceMatchesConvertedPixels();
        mutedSourceInkSurvivesItsOwnBlur();
        blurContrastUsesTheRenderedTintWithoutChangingSourceInk();
        rendersNativeCoordinatesAndPreservesSource();
        displayedBackgroundUsesCanvasCoordinates();
        viewportCropAndOpacityPreserveSourceCoordinates();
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
