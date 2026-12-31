#include "snow_shot/presentation/screenshotselectionbackground.h"

#include <QApplication>
#include <QElapsedTimer>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

QImage pattern(const QSize& size) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.setColorSpace(QColorSpace::SRgb);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            image.setPixelColor(x, y, QColor((x * 3) % 256, (y * 5) % 256, (x + y) % 256));
    return image;
}

void plainRectangleKeepsItsRasterWithoutBackground() {
    auto content = pattern({32, 24});
    content.setPixelColor(0, 0, Qt::transparent);
    content.setPixelColor(1, 1, QColor(40, 80, 120, 128));
    const auto background = pattern(content.size());
    const QList<CanvasExportSource> sources{{background, background.rect()}};
    ScreenshotResultStyle style;
    style.backgroundOpacityPercent = 75;
    style.backgroundBlurPercent = 100;
    style.borderWidth = 4; // This width is inactive in shadow mode.
    auto merged = style;
    merged.multipleRegions = true;
    for (const auto& rectangle : {style, merged}) {
        require(
            renderScreenshotSelectionBackground(sources, content.rect(), content.size(), rectangle)
                .isNull(),
            "a plain rectangle must skip background sampling and blur even after a merge");
        const auto result =
            ScreenshotResultCompositor::compose(content, rectangle, 1, 1, background);
        require(result.cacheKey() == content.cacheKey(),
                "a plain rectangle must reuse the foreground raster, including its alpha");
    }

    style.cornerRadius = 6;
    require(style.requiresComposition() && !style.shouldRenderBackground(),
            "rounded corners require masking alone");
    for (bool freehand : {false, true}) {
        if (freehand) {
            QPainterPath path;
            path.addEllipse(QRectF(content.rect()));
            style.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Freehand);
        }
        require(renderScreenshotSelectionBackground(sources, content.rect(), content.size(), style)
                    .isNull(),
                "single shapes must skip background sampling and blur");
        const auto masked = ScreenshotResultCompositor::compose(content, style, 1, 1, background);
        require(masked.pixelColor(0, 0).alpha() == 0 &&
                    masked.pixel(16, 12) == content.pixel(16, 12),
                "a supplied background must not fill the transparent corners of a single shape");
    }
    style.region.reset();
    style.cornerRadius = 0;
    style.shadowWidth = 4;
    require(style.shouldRenderBackground(), "shadow padding leaves room for the background");
    style.shadowWidth = 0;
    style.borderType = ScreenshotSelectionBorderType::Border;
    require(style.shouldRenderBackground(), "border padding leaves room for the background");
    style.borderWidth = 0;
    style.region = QRegion(QRect(0, 0, 8, 24)) + QRect(24, 0, 8, 24);
    require(style.shouldRenderBackground(), "a compound selection can expose background gaps");
    style.backgroundOpacityPercent = 0;
    require(!style.shouldRenderBackground(), "zero opacity disables the selection background");
}

void opacityPreservesForegroundAndShadow() {
    const auto capture = pattern({100, 90});
    const QRect selection(15, 18, 60, 50);
    QImage annotated = capture.copy(selection);
    annotated.fill(QColor(210, 100, 30));
    for (bool compound : {false, true}) {
        for (int shadow : {0, 6}) {
            ScreenshotResultStyle style{12, shadow, QColor(20, 30, 40, 160)};
            if (compound)
                style.region = QRegion(QRect(0, 0, 20, 50)) + QRect(40, 0, 20, 50);
            const auto foreground = ScreenshotResultCompositor::compose(annotated, style);
            for (int percent : {0, 1, 50, 100}) {
                style.backgroundOpacityPercent = percent;
                const auto background = renderScreenshotSelectionBackground(
                    {{capture, capture.rect()}}, selection, selection.size(), style);
                const auto actual =
                    ScreenshotResultCompositor::compose(annotated, style, 1, 1, background);
                require(actual.size() == foreground.size(),
                        "opacity must not change output bounds");
                if (percent == 0 || (!compound && shadow == 0)) {
                    require(background.isNull() && actual == foreground,
                            "a hidden background preserves the foreground without an allocation");
                    continue;
                }
                QImage expected = foreground.copy();
                QPainter painter(&expected);
                painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
                painter.setOpacity(percent / 100.0);
                painter.drawImage(
                    QPoint(), capture.copy(selection.adjusted(-shadow, -shadow, shadow, shadow)));
                painter.end();
                require(actual == expected, "corners, gaps and shadow padding must retain capture "
                                            "pixels beneath the foreground");
                require(actual.pixelColor(shadow + 10, shadow + 25) == QColor(210, 100, 30),
                        "background opacity must not fade selected annotations");
                const auto faded =
                    ScreenshotResultCompositor::compose(annotated, style, 1, .5, background);
                require(std::abs(faded.pixelColor(shadow + 10, shadow + 25).alpha() - 128) <= 1,
                        "whole-result opacity must be applied after background composition");
            }
        }
    }
}

void shiftedFootprintSamplesTheOriginalDesktop() {
    const auto capture = pattern({140, 110});
    const QRect selection(20, 30, 80, 60);
    ScreenshotResultStyle style;
    style.borderType = ScreenshotSelectionBorderType::Border;
    style.borderWidth = 4;
    style.borderOffset = QPoint(12, -7);
    style.backgroundOpacityPercent = 100;
    const auto background = renderScreenshotSelectionBackground({{capture, capture.rect()}},
                                                                selection, selection.size(), style);
    require(background == capture.copy(20, 19, 96, 71),
            "asymmetric padding preserves the selection's original background coordinates");
}

void compressionExtendsCropsIntoSpacing() {
    const auto capture = pattern({120, 100});
    const QRect selection(10, 10, 80, 60);
    const ScreenshotRegionGeometry region = QRegion(QRect(0, 0, 20, 20)) + QRect(60, 40, 20, 20);
    for (int spacing : {0, 1, 3, 4, 20, 40, 50, 100}) {
        for (int shadow : {0, 4}) {
            ScreenshotResultStyle style{5, shadow, Qt::black, region};
            style.backgroundOpacityPercent = 100;
            const auto plan = makeScreenshotLayoutCompactionPlan(region, selection.size(), 1,
                                                                 {true, spacing}, shadow);
            const auto background = renderScreenshotSelectionBackground(
                {{capture, capture.rect()}}, selection, selection.size(), style, &plan);
            require(background.size() == plan.outputSize + QSize(2 * shadow, 2 * shadow),
                    "background uses compressed result dimensions");
            for (const auto& row : plan.rows) {
                for (const auto& column : plan.columns) {
                    for (int y = row.begin; y < row.end; ++y)
                        for (int x = column.begin; x < column.end; ++x)
                            require(background.pixelColor(
                                        column.destination + x - column.begin + shadow,
                                        row.destination + y - row.begin + shadow) ==
                                        capture.pixelColor(selection.x() + x, selection.y() + y),
                                    "every occupied band intersection must retain original pixels, "
                                    "including empty pockets");
                }
            }
            // Each crop keeps its source scale and extends to the midpoint of
            // the spacing. An odd extra pixel belongs to the right/bottom crop.
            const int seam = 20 + 2 * shadow + spacing / 2;
            for (int y = 0; y < background.height(); ++y) {
                for (int x = 0; x < background.width(); ++x) {
                    const QPoint source(
                        selection.x() + x - shadow - (x < seam ? 0 : spacing + 2 * shadow - 40),
                        selection.y() + y - shadow - (y < seam ? 0 : spacing + 2 * shadow - 20));
                    const QRgb expected =
                        capture.rect().contains(source) ? capture.pixel(source) : qRgba(0, 0, 0, 0);
                    require(background.pixel(x, y) == expected,
                            "spacing must hard-clip outward source crops without stretching");
                }
            }
            require(background.pixelColor(0, 0) == capture.pixelColor(10 - shadow, 10 - shadow),
                    "outer padding must sample neighboring capture pixels");
        }
    }
}

void middleCropClipsOverlappingLayers() {
    QImage capture(100, 30, QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(200, 20, 30, 128));
    QImage overlay(30, 12, capture.format());
    overlay.fill(QColor(20, 200, 30, 128));
    QImage flattened = capture.copy();
    QPainter painter(&flattened);
    painter.drawImage(QPoint(35, 10), overlay);
    painter.end();
    const QRect selection(10, 10, 80, 12);
    const ScreenshotRegionGeometry region =
        QRegion(0, 0, 8, 12) + QRect(30, 0, 10, 12) + QRect(70, 0, 10, 12);
    const ScreenshotResultStyle style{0, 0, Qt::black, region, 1, 100};
    const QList<CanvasExportSource> sources{{capture, capture.rect()},
                                            {overlay, QRectF(35, 10, 30, 12)}};
    for (int spacing : {1, 7, 60}) {
        const auto plan =
            makeScreenshotLayoutCompactionPlan(region, selection.size(), 1, {true, spacing});
        const auto background =
            renderScreenshotSelectionBackground(sources, selection, selection.size(), style, &plan);
        for (int y = 0; y < background.height(); ++y) {
            for (int x = 0; x < background.width(); ++x) {
                const int offset = x < 8 + spacing / 2              ? 0
                                   : x < 18 + spacing + spacing / 2 ? spacing - 22
                                                                    : 2 * spacing - 52;
                const QPoint source(selection.x() + x - offset, selection.y() + y);
                const QRgb expected =
                    flattened.rect().contains(source) ? flattened.pixel(source) : qRgba(0, 0, 0, 0);
                require(background.pixel(x, y) == expected,
                        "adjacent crops must clip without blending twice or changing layer alpha");
            }
        }
    }
    int calls = 0;
    const auto plan = makeScreenshotLayoutCompactionPlan(region, selection.size(), 1, {true, 7});
    require(renderScreenshotSelectionBackground(sources, selection, selection.size(), style, &plan,
                                                [&] { return ++calls == 3; })
                .isNull(),
            "cancellation between crops must discard the partial background");
}

void sourceAlphaCoverageAndScale() {
    QImage red(40, 40, QImage::Format_ARGB32_Premultiplied);
    red.fill(QColor(200, 20, 30, 128));
    QImage cursor(4, 4, QImage::Format_ARGB32_Premultiplied);
    cursor.fill(Qt::green);
    ScreenshotResultStyle style{8, 3};
    style.backgroundOpacityPercent = 50;
    for (qreal scale : {.5, 1.0, 1.25, 1.5, 2.0}) {
        const QRect selection(-5, -5, 50, 50);
        const QSize pixels(qRound(50 * scale), qRound(50 * scale));
        auto scaled = style;
        scaled.shadowWidth = qRound(3 * scale);
        const auto background = renderScreenshotSelectionBackground(
            {{red, QRectF(0, 0, 40, 40)}, {cursor, QRectF(10, 10, 4, 4)}}, selection, pixels,
            scaled);
        require(background.pixelColor(0, 0).alpha() == 0,
                "unavailable capture pixels must remain transparent");
        const int offset = scaled.shadowWidth;
        require(
            background.pixelColor(offset + qRound(8 * scale), offset + qRound(8 * scale)).alpha() ==
                128,
            "background source alpha must survive projection");
        require(background.pixelColor(offset + qRound(17 * scale), offset + qRound(17 * scale)) ==
                    Qt::green,
                "overlapping capture layers must flatten before applying opacity");
    }
    require(renderScreenshotSelectionBackground({{red, red.rect()}}, red.rect(), red.size(), style,
                                                nullptr, [] { return true; })
                .isNull(),
            "cancelled background rendering must stop without publishing partial pixels");
}

void compressedDisplaySeamsAtFractionalScale() {
    const auto capture = pattern({120, 100});
    const QRect selection(10, 10, 80, 60);
    const ScreenshotRegionGeometry region = QRegion(0, 0, 20, 20) + QRect(60, 40, 20, 20);
    const QList<CanvasExportSource> displays{
        {capture.copy(0, 0, 50, 100), QRectF(0, 0, 50, 100)},
        {capture.copy(50, 0, 70, 100), QRectF(50, 0, 70, 100)}};
    for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
        const QSize pixels(qRound(80 * scale), qRound(60 * scale));
        for (int spacing : {0, 3, 50}) {
            ScreenshotResultStyle style{0, qRound(4 * scale), Qt::black, region, scale, 100};
            const auto plan = makeScreenshotLayoutCompactionPlan(
                region, pixels, scale, {true, spacing}, style.shadowWidth);
            const auto one = renderScreenshotSelectionBackground({{capture, capture.rect()}},
                                                                 selection, pixels, style, &plan);
            const auto two =
                renderScreenshotSelectionBackground(displays, selection, pixels, style, &plan);
            auto shifted = style;
            shifted.shadowOffset = {7, -3};
            const auto padded =
                renderScreenshotSelectionBackground(displays, selection, pixels, shifted, &plan);
            const auto content = renderScreenshotSelectionBackground(
                displays, selection, pixels, shifted, &plan, {},
                screenshot_selection_background::CaptureArea::Content);
            const auto layout =
                ScreenshotResultCompositor::layoutForContent(plan.outputSize, shifted);
            require(!content.isNull() && content == padded.copy(layout.contentRect),
                    "content-only annotation captures keep the padded display sampling phase");
            const auto full = renderScreenshotSelectionBackground({{capture, capture.rect()}},
                                                                  selection, pixels, style);
            const int padding = style.shadowWidth;
            const int seamX = padding + plan.columns[0].end + qRound(spacing * scale) / 2;
            const int seamY = padding + plan.rows[0].end + qRound(spacing * scale) / 2;
            require(one.size() == two.size(),
                    "display decomposition must not change output bounds");
            for (int y = 0; y < one.height(); ++y) {
                for (int x = 0; x < one.width(); ++x) {
                    const auto a = one.pixelColor(x, y), b = two.pixelColor(x, y);
                    const auto expected = full.pixelColor(
                        x - (x < seamX ? 0 : plan.columns[1].destination - plan.columns[1].begin),
                        y - (y < seamY ? 0 : plan.rows[1].destination - plan.rows[1].begin));
                    require(a.alpha() == expected.alpha() &&
                                std::abs(a.red() - expected.red()) <= 3 &&
                                std::abs(a.green() - expected.green()) <= 3 &&
                                std::abs(a.blue() - expected.blue()) <= 3,
                            "fractional crops must retain the uncompacted source scale in spacing");
                    require(
                        a.alpha() == b.alpha() && std::abs(a.red() - b.red()) <= 3 &&
                            std::abs(a.green() - b.green()) <= 3 &&
                            std::abs(a.blue() - b.blue()) <= 3,
                        "compressed display and band boundaries must stay aligned without seams");
                }
            }
        }
    }
}

void curvesHolesAndSparseComposition() {
    QPainterPath path;
    path.setFillRule(Qt::OddEvenFill);
    path.addEllipse(QRectF(0, 0, 200, 200));
    path.addEllipse(QRectF(50, 50, 100, 100));
    path.addEllipse(QRectF(1100, 0, 100, 100));
    ScreenshotResultStyle style{
        0, 8, QColor(0, 0, 0, 100),
        ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve)};
    style.backgroundOpacityPercent = 50;
    QImage content(1200, 200, QImage::Format_ARGB32_Premultiplied);
    content.fill(Qt::red);
    QImage capture(1240, 240, QImage::Format_ARGB32_Premultiplied);
    capture.fill(Qt::blue);
    const auto background = renderScreenshotSelectionBackground(
        {{capture, QRectF(-20, -20, 1240, 240)}}, content.rect(), content.size(), style);
    const auto result = ScreenshotResultCompositor::compose(content, style, 1, 1, background);
    for (const QPoint point : {QPoint(108, 108), QPoint(808, 108)}) {
        const auto color = result.pixelColor(point);
        require(color.blue() == 255 && std::abs(color.alpha() - 128) <= 1,
                "curve holes and sparse gaps must show translucent capture pixels");
    }
}

void selectedTransparencyIsNotFilledByTheBackground() {
    QImage content(80, 60, QImage::Format_ARGB32_Premultiplied);
    content.fill(QColor(100, 160, 220, 128));
    for (bool compound : {false, true}) {
        ScreenshotResultStyle style{12, 4, QColor(30, 30, 30, 140)};
        if (compound)
            style.region = QRegion(0, 0, 25, 60) + QRect(55, 0, 25, 60);
        const auto foreground = ScreenshotResultCompositor::compose(content, style);
        for (int percent : {1, 50, 100}) {
            style.backgroundOpacityPercent = percent;
            QImage background(foreground.size(), QImage::Format_ARGB32_Premultiplied);
            background.fill(QColor(100, 160, 220, 128));
            const auto result =
                ScreenshotResultCompositor::compose(content, style, 1, 1, background);
            require(result.pixel(16, 34) == content.pixel(12, 30),
                    "retained background must not increase selected source alpha");
            require(result.pixelColor(0, 0).alpha() >= foreground.pixelColor(0, 0).alpha(),
                    "translucent capture pixels must remain visible outside the selection");
        }
    }
}

void runtimeBackgroundLimits() {
    ScreenshotResultStyle style;
    style.backgroundOpacityPercent = 101;
    style.backgroundBlurPercent = 101;
    const auto normalized = ScreenshotResultCompositor::normalizedStyle(style);
    require(normalized.backgroundOpacityPercent == 100 && normalized.backgroundBlurPercent == 100,
            "runtime background opacity and blur clamp at 100 percent");
}

void tiledBlurMatchesFullCapture() {
    const auto capture = pattern({1200, 950});
    const QRect selectedPixels(331, 323, 541, 291);
    const QRect outputPixels = selectedPixels.adjusted(-11, -11, 11, 11);
    for (const qreal scale : {1.0, 1.25, 2.0}) {
        const QRectF captureRect(0, 0, capture.width() / scale, capture.height() / scale);
        const QRectF selection(selectedPixels.x() / scale, selectedPixels.y() / scale,
                               selectedPixels.width() / scale, selectedPixels.height() / scale);
        const QList<CanvasExportSource> sources{{capture, captureRect}};
        ScreenshotResultStyle style{15, 11};
        style.backgroundBlurPercent = 100;
        require(
            renderScreenshotSelectionBackground(sources, selection, selectedPixels.size(), style)
                .isNull(),
            "configured blur is invisible at zero opacity");
        style.backgroundOpacityPercent = 67;
        style.backgroundBlurPercent = 0;
        const auto sharp =
            renderScreenshotSelectionBackground(sources, selection, selectedPixels.size(), style);
        require(sharp == capture.copy(outputPixels), "zero blur uses sharp capture pixels");
        for (int percent : {25, 50, 100}) {
            style.backgroundBlurPercent = percent;
            const auto blurred = renderScreenshotSelectionBackground(sources, selection,
                                                                     selectedPixels.size(), style);
            QImage expected(outputPixels.size(), QImage::Format_ARGB32_Premultiplied);
            expected.setColorSpace(capture.colorSpace());
            const auto parameters = snowCanvasGaussianBlurParameters(percent / 100.0, scale);
            require(applySnowCanvasGaussianBlurCrop(capture, expected, outputPixels, parameters) &&
                        blurred == expected && blurred != sharp,
                    "tiled export blur must match a single canvas blur crop across tile joins");
        }
    }
}

void compactedBlurUsesRemappedCapture() {
    const auto capture = pattern({1500, 650});
    const QRect selection(160, 145, 1140, 335);
    const ScreenshotRegionGeometry region =
        QRegion(QRect(0, 0, 258, 335)) + QRect(890, 0, 250, 335);
    ScreenshotResultStyle style{7, 8, Qt::black, region};
    style.backgroundBlurPercent = 63;
    style.backgroundOpacityPercent = 79;
    constexpr int spacing = 31;
    const int inset = style.shadowWidth;
    const auto plan =
        makeScreenshotLayoutCompactionPlan(region, selection.size(), 1, {true, spacing}, inset);
    require(plan.changed && plan.columns.size() == 2, "capture uses two compacted columns");
    const auto blurred = renderScreenshotSelectionBackground({{capture, capture.rect()}}, selection,
                                                             selection.size(), style, &plan);
    const int shift = plan.columns[1].begin - plan.columns[1].destination;
    const int seam = inset + plan.columns[0].end + spacing / 2;
    auto parameters = snowCanvasGaussianBlurParameters(style.backgroundBlurPercent / 100.0, 1);
    const int support = snowCanvasRegionFilterSupportPixels(parameters);
    const QSize expectedSize = plan.outputSize + QSize(2 * inset, 2 * inset);
    QImage remapped(expectedSize + QSize(2 * support, 2 * support),
                    QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < remapped.height(); ++y) {
        for (int x = 0; x < remapped.width(); ++x) {
            const int localX = x - support;
            const QPoint sample(selection.x() - inset + localX + (localX >= seam ? shift : 0),
                                selection.y() - inset + y - support);
            remapped.setPixel(x, y, capture.rect().contains(sample) ? capture.pixel(sample) : 0);
        }
    }
    parameters.gridOriginInImage = QPoint(inset + support, inset + support) - selection.topLeft();
    QImage expected(expectedSize, QImage::Format_ARGB32_Premultiplied);
    expected.setColorSpace(capture.colorSpace());
    require(applySnowCanvasGaussianBlurCrop(
                remapped, expected, QRect(QPoint(support, support), expectedSize), parameters) &&
                blurred == expected,
            "compacted blur uses the remapped backdrop and samples through spacing seams");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        plainRectangleKeepsItsRasterWithoutBackground();
        opacityPreservesForegroundAndShadow();
        shiftedFootprintSamplesTheOriginalDesktop();
        compressionExtendsCropsIntoSpacing();
        middleCropClipsOverlappingLayers();
        sourceAlphaCoverageAndScale();
        compressedDisplaySeamsAtFractionalScale();
        curvesHolesAndSparseComposition();
        selectedTransparencyIsNotFilledByTheBackground();
        tiledBlurMatchesFullCapture();
        compactedBlurUsesRemappedCapture();
        runtimeBackgroundLimits();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
