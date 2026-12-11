#include "snow_canvas_display_item.h"
#include "snow_canvas_export.h"
#include "snow_canvas_filter_render.h"
#include "snow_canvas_filter_tile_cache.h"
#include "snow_canvas_pen_mask_atlas.h"
#include "snow_canvas_render_diagnostics.h"
#include "snow_canvas_render_geometry.h"
#include "snow_canvas_renderer.h"
#include "snow_draw_engine_qt/snow_canvas_custom_renderer.h"
#include "snow_draw_engine_qt/snow_canvas_region_filter.h"
#include "snow_draw_engine_qt/snow_canvas_runtime.h"
#include "snow_draw_engine_qt/snow_canvas_widget.h"
#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "../../test-support/virtualmemory.h"

#include <snow/memory/pixel_buffer.h>

#include <QApplication>
#include <QColor>
#include <QColorSpace>
#include <QFontDatabase>
#include <QImage>
#include <QKeyEvent>
#include <QPainter>
#include <QMouseEvent>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <future>
#include <limits>
#include <random>
#include <utility>
#include <tuple>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void filteredImagesReturnMappedStorageAfterDetaching() {
    using namespace snow_canvas_filter_render;
    using snow::test_support::virtualMemoryMapped;
    QImage source = snowCanvasAllocateImage(QSize(1024, 768), QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(40, 80, 120, 200));
    {
        QPainter painter(&source);
        painter.fillRect(QRect(400, 0, 200, source.height()), QColor(180, 30, 60, 230));
    }
    const QRgb original = source.pixel(450, 350);
    ExecutionOptions serial;
    serial.singleThreaded = true;
    for (std::uint32_t type : {0u, 1u, 2u, 3u, 4u, 6u}) {
        Parameters parameters;
        parameters.type = type;
        parameters.strength = 0.75;
        parameters.logicalBlockSize = 4;
        parameters.logicalSigma = 3;
        parameters.logicalSamplingRadius = 2;
        for (bool region : {false, true}) {
            if (region && type == 0)
                continue;
            QImage filtered = source;
            RenderWorkspace workspace(0);
            if (region) {
                require(applyRegion(source, filtered, QRegion(QRect(300, 200, 400, 300)),
                                    parameters, &workspace, serial),
                        "shared large region filters must succeed");
            } else {
                apply(filtered, parameters, &workspace, serial);
            }
            require(filtered.constBits() != source.constBits() &&
                        source.pixel(450, 350) == original,
                    "filter detachment must preserve immutable source pixels");
            const auto* middle = filtered.constBits() + filtered.sizeInBytes() / 2;
            require(virtualMemoryMapped(middle), "filtered large pixels must be mapped while live");
            workspace.finishFrame(true);
            require(virtualMemoryMapped(middle),
                    "workspace release must preserve final filter output");
            filtered = {};
            require(!virtualMemoryMapped(middle),
                    "detached filter output must unmap when its last owner releases it");
        }
    }

    // Exercise the renderer's borrowed scratch view, then publish the detached
    // emboss result beyond the workspace lifetime.
    {
        RenderWorkspace pooled(0);
        QImage& scene = pooled.sceneScratch(source.size());
        scene.fill(Qt::blue);
        const auto* sceneMiddle = scene.constBits() + scene.sizeInBytes() / 2;
        Parameters emboss;
        emboss.type = 4;
        emboss.strength = 0.75;
        apply(scene, emboss, &pooled, serial);
        const auto* outputMiddle = scene.constBits() + scene.sizeInBytes() / 2;
        require(outputMiddle != sceneMiddle,
                "spatial filtering must preserve immutable workspace source pixels");
        QImage published = scene;
        pooled.finishFrame(true);
        require(!virtualMemoryMapped(sceneMiddle) && virtualMemoryMapped(outputMiddle),
                "frame release must free original scratch and retain published filtered pixels");
        published = {};
        require(!virtualMemoryMapped(outputMiddle),
                "published detached scratch must unmap after its final owner releases it");
    }

    RenderWorkspace workspace(0);
    auto& samples = workspace.mosaicSampleScratch(1024u * 1024u);
    const auto* middle = samples.data() + samples.size() / 2;
    samples.front() = qRgb(1, 2, 3);
    require(workspace.retainedBytes() >= samples.capacity() * sizeof(QRgb),
            "mosaic scratch must account for its retained capacity");
    workspace.finishFrame(true);
    require(!virtualMemoryMapped(middle), "large mosaic samples must unmap on frame release");
}

void brightnessHasNeutralMidpointAndPreservesAlpha() {
    using namespace snow_canvas_filter_render;
    QImage source(QSize(257, 256), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            const int channel = qMin(x, y);
            source.setPixel(x, y, qRgba(channel, channel / 2, y - channel, y));
        }
    }
    Parameters parameters;
    parameters.type = 6;
    for (double strength : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        parameters.strength = strength;
        QImage result = source;
        RenderWorkspace workspace;
        apply(result, parameters, &workspace);
        if (strength == 0.5) {
            require(result.constBits() == source.constBits(),
                    "neutral brightness must not detach or modify shared source pixels");
            require(workspace.diagnostics().parallelJobs == 0,
                    "neutral brightness must not dispatch pixel work");
        }
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                const QRgb original = source.pixel(x, y);
                const auto expected = [strength, original](int channel) {
                    return strength <= 0.5 ? qRound(channel * strength * 2.0)
                                           : qRound(channel + (qAlpha(original) - channel) *
                                                                  (strength * 2.0 - 1.0));
                };
                require(result.pixel(x, y) == qRgba(expected(qRed(original)),
                                                    expected(qGreen(original)),
                                                    expected(qBlue(original)), qAlpha(original)),
                        "brightness must fade toward black or white and retain alpha");
            }
        }
        QImage rect = source;
        const QRect area(3, 7, 243, 221);
        require(applyRect(source, rect, area, 1.0, parameters), "brightness rectangle dispatch");
        QImage region = source;
        require(applyRegion(source, region, QRegion(area), parameters),
                "brightness region dispatch");
        require(region == rect, "brightness rectangle and region paths must agree");
        QImage inPlace = source.copy();
        require(applyRect(inPlace, inPlace, area, 1.0, parameters), "brightness in-place dispatch");
        require(inPlace == rect, "in-place and separate brightness sources must agree");
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                require(rect.pixel(x, y) ==
                            (area.contains(x, y) ? result.pixel(x, y) : source.pixel(x, y)),
                        "brightness must only modify the requested region");
            }
        }
    }
}

void publicRegionFilterApiRestrictsEffectsToTheRequestedRegion() {
    QImage source(QSize(24, 16), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            source.setPixelColor(x, y,
                                 QColor((x * 17 + y * 3) % 256, (x * 5 + y * 19) % 256,
                                        (x * 11 + y * 7) % 256, 255));
        }
    }

    const QRegion region(QRect(7, 4, 8, 6));
    QImage destination = source;
    SnowCanvasRegionFilterParameters parameters;
    parameters.type = SnowCanvasFilterType::GaussianBlur;
    parameters.logicalSigma = 3.0;
    require(applySnowCanvasRegionFilter(source, destination, region, parameters),
            "the public region-filter API should accept premultiplied images");
    require(destination.pixelColor(10, 6) != source.pixelColor(10, 6),
            "the public region-filter API should modify pixels inside the region");
    for (int y = 0; y < destination.height(); ++y) {
        for (int x = 0; x < destination.width(); ++x) {
            if (region.contains(QPoint(x, y))) {
                continue;
            }
            require(destination.pixel(x, y) == source.pixel(x, y),
                    "the public region-filter API must preserve pixels outside the region");
        }
    }

    QImage invalidFormat(source.size(), QImage::Format_RGBA8888);
    invalidFormat.fill(Qt::black);
    require(!applySnowCanvasRegionFilter(invalidFormat, destination, region, parameters),
            "the public region-filter API should reject unsupported source formats");
    QImage invalidSize(source.size() - QSize(1, 0), QImage::Format_ARGB32_Premultiplied);
    invalidSize.fill(Qt::black);
    require(!applySnowCanvasRegionFilter(source, invalidSize, region, parameters),
            "the public region-filter API should reject mismatched image sizes");
}

void publicSingleThreadedRegionFilterMatchesDefaultAndRetainsBoundedScratch() {
    QImage source(QSize(300, 256), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            source.setPixelColor(x, y,
                                 QColor((x * 17 + y * 3) % 256, (x * 5 + y * 19) % 256,
                                        (x * 11 + y * 7) % 256, 80 + (x + y) % 176));
        }
    }
    SnowCanvasRegionFilterParameters parameters;
    parameters.logicalSigma = 3.0;
    parameters.devicePixelRatio = 1.5;
    const QRegion region(source.rect());
    QImage normal = source;
    require(applySnowCanvasRegionFilter(source, normal, region, parameters),
            "the default public Gaussian execution policy should remain supported");
    QImage serial = source;
    SnowCanvasRegionFilterScratch scratch;
    require(applySnowCanvasRegionFilter(source, serial, region, parameters, &scratch, true),
            "the public Gaussian API should support isolated single-threaded execution");
    require(serial == normal,
            "single-threaded Gaussian execution should preserve default pixels and alpha");
    scratch.finishFrame();
    require(scratch.retainedBytes() > 0 && scratch.retainedBytes() <= 16U * 1024U * 1024U,
            "public scratch diagnostics should report its bounded retained workspace");
}

void fullGaussianDestinationDoesNotNeedSourceCopy() {
    for (const QSize size : {QSize(73, 51), QSize(1025, 513)}) {
        QImage source(size, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                source.setPixelColor(x, y,
                                     QColor((x * 17 + y) % 256, (x + y * 13) % 256,
                                            (x * 3 + y * 5) % 256, (x + y * 7) % 256));
            }
        }
        const QImage original = source.copy();
        for (const bool singleThreaded : {false, true}) {
            for (const double sigma : {0.0, 0.5, 3.0, 17.0}) {
                SnowCanvasRegionFilterParameters parameters;
                parameters.logicalSigma = sigma;
                parameters.devicePixelRatio = 1.5;
                QImage expected = source.copy();
                QImage actual = snowCanvasAllocateZeroedImage(size, source.format());
                require(applySnowCanvasRegionFilter(source, expected, QRegion(source.rect()),
                                                    parameters, nullptr, singleThreaded) &&
                            applySnowCanvasRegionFilter(source, actual, QRegion(source.rect()),
                                                        parameters, nullptr, singleThreaded),
                        "full Gaussian filtering must accept a zeroed destination");
                require(actual == expected,
                        "full Gaussian filtering must overwrite every pixel without a source copy");
                require(source == original, "full Gaussian filtering must preserve the source");
            }
        }
    }
}

void gaussianCropMatchesFullFilteringWithoutPaddedDestination() {
    for (const QSize size : {QSize(73, 51), QSize(513, 257)}) {
        for (const bool transparent : {false, true}) {
            QImage source(size, QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < size.height(); ++y) {
                for (int x = 0; x < size.width(); ++x) {
                    source.setPixelColor(x, y,
                                         QColor((x * 17 + y) % 256, (x + y * 13) % 256,
                                                (x * 3 + y * 5) % 256,
                                                transparent ? (x + y * 7) % 256 : 255));
                }
            }
            const QImage original = source.copy();
            const std::array<QRect, 4> crops = {
                source.rect(), QRect(0, 0, 17, 13),
                QRect(size.width() - 19, size.height() - 11, 19, 11),
                QRect(21, 17, size.width() - 37, size.height() - 29)};
            SnowCanvasRegionFilterScratch scratch;
            for (const double sigma : {0.0, 0.5, 3.0, 17.0, 100.0}) {
                for (const qreal dpr : {1.0, 1.5, 2.0}) {
                    for (const QPointF gridOrigin :
                         {QPointF(), QPointF(-13, 21), QPointF(7.5, -4.5)}) {
                        SnowCanvasRegionFilterParameters parameters;
                        parameters.logicalSigma = sigma;
                        parameters.devicePixelRatio = dpr;
                        parameters.gridOriginInImage = gridOrigin;
                        QImage expected = snowCanvasAllocateImage(size, source.format());
                        require(applySnowCanvasRegionFilter(source, expected,
                                                            QRegion(source.rect()), parameters,
                                                            nullptr, true),
                                "the full-frame Gaussian crop reference must succeed");
                        for (const QRect& crop : crops) {
                            for (const bool serial : {false, true}) {
                                QImage actual =
                                    snowCanvasAllocateImage(crop.size(), source.format());
                                actual.fill(Qt::magenta);
                                require(
                                    applySnowCanvasGaussianBlurCrop(source, actual, crop,
                                                                    parameters, &scratch, serial),
                                    "Gaussian crop output must accept a crop-sized destination");
                                require(
                                    actual == expected.copy(crop),
                                    "cropped Gaussian output must exactly match full filtering "
                                    "across sigma, alpha, dpr, grid phase and execution policy");
                                require(source == original,
                                        "cropped Gaussian output must preserve the source image");
                                scratch.finishFrame();
                                require(
                                    scratch.retainedBytes() <= 16U * 1024U * 1024U,
                                    "cropped Gaussian output must retain bounded reusable scratch");
                            }
                        }
                    }
                }
            }
        }
    }
}

void gaussianCropValidatesInputsAndSharedStorage() {
    QImage source(QSize(48, 32), QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(30, 80, 140, 150));
    const QImage original = source.copy();
    const QRect crop(7, 5, 20, 13);
    QImage destination(crop.size(), source.format());
    destination.fill(Qt::yellow);
    const QImage preserved = destination.copy();
    SnowCanvasRegionFilterParameters parameters;
    parameters.logicalSigma = 3;
    const auto rejected = [&](const SnowCanvasRegionFilterParameters& invalid) {
        require(!applySnowCanvasGaussianBlurCrop(source, destination, crop, invalid) &&
                    destination == preserved && source == original,
                "invalid Gaussian crop parameters must fail without changing either image");
    };
    for (const auto type : {SnowCanvasFilterType::Mosaic, SnowCanvasFilterType::Grayscale,
                            SnowCanvasFilterType::Inversion, SnowCanvasFilterType::Emboss,
                            SnowCanvasFilterType::SmartErase, SnowCanvasFilterType::Brightness,
                            SnowCanvasFilterType::RestoreBackground}) {
        auto invalid = parameters;
        invalid.type = type;
        rejected(invalid);
    }
    const double infinity = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const double value : {infinity, -infinity, nan}) {
        auto invalid = parameters;
        invalid.logicalSigma = value;
        rejected(invalid);
        invalid = parameters;
        invalid.strength = value;
        rejected(invalid);
        invalid = parameters;
        invalid.logicalSamplingRadius = value;
        rejected(invalid);
        invalid = parameters;
        invalid.devicePixelRatio = value;
        rejected(invalid);
        invalid = parameters;
        invalid.gridOriginInImage = QPointF(value, 0);
        rejected(invalid);
        invalid.gridOriginInImage = QPointF(0, value);
        rejected(invalid);
    }
    for (const qreal dpr : {0.0, -1.0}) {
        auto invalid = parameters;
        invalid.devicePixelRatio = dpr;
        rejected(invalid);
    }
    auto invalid = parameters;
    invalid.logicalSigma = std::numeric_limits<double>::max();
    rejected(invalid);
    invalid = parameters;
    invalid.gridOriginInImage = QPointF(std::numeric_limits<double>::max(), 0);
    rejected(invalid);
    QImage wrongFormat(source.size(), QImage::Format_RGBA8888);
    require(!applySnowCanvasGaussianBlurCrop(wrongFormat, destination, crop, parameters),
            "Gaussian crop output must reject unsupported source formats");
    QImage wrongDestination(crop.size(), QImage::Format_RGBA8888);
    require(!applySnowCanvasGaussianBlurCrop(source, wrongDestination, crop, parameters),
            "Gaussian crop output must reject unsupported destination formats");
    QImage wrongSize(crop.size() + QSize(1, 0), source.format());
    require(!applySnowCanvasGaussianBlurCrop(source, wrongSize, crop, parameters),
            "Gaussian crop output must reject mismatched destination dimensions");
    for (const QRect invalidCrop : {QRect(), QRect(-1, 0, 20, 13), QRect(30, 25, 20, 13)})
        require(!applySnowCanvasGaussianBlurCrop(source, destination, invalidCrop, parameters),
                "Gaussian crop output must reject empty and out-of-bounds source rectangles");
    QImage nullImage;
    require(
        !applySnowCanvasGaussianBlurCrop(nullImage, destination, crop, parameters) &&
            !applySnowCanvasGaussianBlurCrop(source, nullImage, crop, parameters) &&
            !applySnowCanvasGaussianBlurCrop(source, source, source.rect(), parameters),
        "Gaussian crop output must reject null images and identical source/destination objects");

    QImage shared = source;
    QImage expected(source.size(), source.format());
    require(applySnowCanvasRegionFilter(source, expected, QRegion(source.rect()), parameters) &&
                applySnowCanvasGaussianBlurCrop(source, shared, source.rect(), parameters),
            "Gaussian crop output must detach a shared full-sized destination");
    require(shared == expected && source == original && shared.constBits() != source.constBits(),
            "shared destination detachment must preserve immutable source storage");

    std::array<uchar, 64 * 48 * 4> externalPixels{};
    QImage externalSource(externalPixels.data(), 48, 32, 64 * 4, source.format());
    QImage externalDestination(externalPixels.data() + 4 * 5, 20, 13, 64 * 4, source.format());
    externalSource.fill(Qt::cyan);
    const auto externalOriginal = externalPixels;
    require(
        !applySnowCanvasGaussianBlurCrop(externalSource, externalDestination, crop, parameters) &&
            externalPixels == externalOriginal,
        "Gaussian crop output must reject separately wrapped overlapping external storage");

    using namespace snow_canvas_filter_render;
    Parameters internal;
    internal.type = 1;
    internal.logicalSigma = 3;
    RenderWorkspace failingWorkspace;
    failingWorkspace.setAllocationFailureForTests(true);
    require(!applyGaussianCrop(source, destination, crop, internal, &failingWorkspace) &&
                destination == preserved && source == original,
            "cropped Gaussian scratch allocation failure must preserve source and destination");
    failingWorkspace.setAllocationFailureForTests(false);
    require(applyGaussianCrop(source, destination, crop, internal, &failingWorkspace),
            "cropped Gaussian output must recover after scratch allocation failure");
    require(destination == expected.copy(crop),
            "allocation recovery must produce the full-frame reference crop");
}

void regionFilterSupportPixelsMatchesGaussianPlan() {
    SnowCanvasRegionFilterParameters parameters;
    parameters.type = SnowCanvasFilterType::GaussianBlur;
    int previousSupport = -1;
    for (const double logicalSigma : {1.0, 4.0, 8.0, 16.0, 32.0}) {
        for (const qreal devicePixelRatio : {1.0, 1.5, 2.0}) {
            parameters.logicalSigma = logicalSigma;
            parameters.devicePixelRatio = devicePixelRatio;
            const int support = snowCanvasRegionFilterSupportPixels(parameters);
            snow_canvas_filter_render::Parameters internal;
            internal.type = 1;
            internal.logicalSigma = logicalSigma;
            internal.devicePixelRatio = devicePixelRatio;
            require(support ==
                        snow_canvas_filter_render::gaussianBlurPlan(internal).physicalSupportRadius,
                    "the public support-radius helper must match the Gaussian plan");
            require(support >= previousSupport,
                    "the blur support radius must not shrink as sigma or dpr grows");
            previousSupport = support;
        }
    }
    parameters.logicalSigma = 8.0;
    parameters.devicePixelRatio = 1.0;
    require(snowCanvasRegionFilterSupportPixels(parameters) > 0,
            "a sigma-8 blur must report a positive support radius");
}

QImage noisyPatternImage(const QSize& size) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            image.setPixel(x, y,
                           qRgba((x * 37 + y * 11) % 256, (x * 7 + y * 53) % 256,
                                 (x * 97 + y * 29) % 256, 255));
        }
    }
    return image;
}

void croppedRegionFilterMatchesFullFrameRender() {
    const QImage source = noisyPatternImage(QSize(120, 90));
    SnowCanvasRegionFilterParameters parameters;
    parameters.type = SnowCanvasFilterType::GaussianBlur;
    parameters.logicalSigma = 8.0;
    parameters.devicePixelRatio = 1.0;
    const int support = snowCanvasRegionFilterSupportPixels(parameters);

    // Two disjoint regions that would form independent clusters in the OCR
    // pipeline; together they exercise per-region calls on a shared crop.
    const QRegion region = QRegion(QRect(14, 10, 26, 14)) + QRegion(QRect(70, 52, 22, 12));

    QImage fullDestination = source;
    require(applySnowCanvasRegionFilter(source, fullDestination, region, parameters),
            "the full-frame reference render should succeed");

    const QRect crop = region.boundingRect()
                           .adjusted(-support, -support, support, support)
                           .intersected(source.rect());
    QImage cropSource = source.copy(crop);
    QImage cropDestination = cropSource;
    SnowCanvasRegionFilterParameters cropped = parameters;
    // Anchoring the reduced sampling grid to the absolute origin keeps the
    // cropped render pixel-identical to the full-frame render.
    cropped.gridOriginInImage = QPointF(-crop.left(), -crop.top());
    SnowCanvasRegionFilterScratch scratch;
    for (const QRect& rect : region) {
        require(applySnowCanvasRegionFilter(cropSource, cropDestination,
                                            QRegion(rect.translated(-crop.topLeft())), cropped,
                                            &scratch),
                "each cropped cluster render should succeed");
    }
    // A second render through the same scratch must keep producing correct
    // pixels (scratch reuse must not corrupt state).
    QImage cropDestinationSecond = cropSource;
    for (const QRect& rect : region) {
        require(applySnowCanvasRegionFilter(cropSource, cropDestinationSecond,
                                            QRegion(rect.translated(-crop.topLeft())), cropped,
                                            &scratch),
                "a reused scratch should keep accepting renders");
    }

    for (int y = 0; y < crop.height(); ++y) {
        for (int x = 0; x < crop.width(); ++x) {
            const QPoint cropPosition(x, y);
            const QPoint imagePosition = cropPosition + crop.topLeft();
            require(cropDestination.pixel(cropPosition) == fullDestination.pixel(imagePosition),
                    "the cropped render must match the full-frame render pixel for pixel");
            require(cropDestinationSecond.pixel(cropPosition) ==
                        fullDestination.pixel(imagePosition),
                    "a reused scratch must reproduce the same pixels");
            if (!region.contains(imagePosition)) {
                require(cropDestination.pixel(cropPosition) == cropSource.pixel(cropPosition),
                        "the cropped render must preserve pixels outside the regions");
            }
        }
    }
}

void inversionPreservesPremultipliedAlpha() {
    QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
    image.setPixel(0, 0, qRgba(20, 40, 60, 100));
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 3;

    snow_canvas_filter_render::apply(image, parameters);

    const QRgb pixel = image.pixel(0, 0);
    require(qAlpha(pixel) == 100, "inversion must preserve alpha");
    require(qRed(pixel) == 80 && qGreen(pixel) == 60 && qBlue(pixel) == 40,
            "inversion must operate in premultiplied color space");
}

void grayscalePreservesPremultipliedAlpha() {
    QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
    image.setPixel(0, 0, qRgba(20, 40, 60, 100));
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 2;

    snow_canvas_filter_render::apply(image, parameters);

    const QRgb pixel = image.pixel(0, 0);
    require(qAlpha(pixel) == 100, "grayscale must preserve alpha");
    require(qRed(pixel) == qGreen(pixel) && qGreen(pixel) == qBlue(pixel),
            "grayscale must produce equal premultiplied color channels");
    require(qRed(pixel) <= qAlpha(pixel),
            "grayscale must preserve the premultiplied alpha invariant");
}

void colorEffectStrengthHasExactEndpointsAndInterpolation() {
    const QRgb original = qRgba(20, 40, 60, 100);
    const auto blend = [](int first, int second, int mix) {
        return (first * (255 - mix) + second * mix + 127) / 255;
    };
    for (std::uint32_t type : {2u, 3u}) {
        const int alpha = qAlpha(original);
        const int luminance =
            qMin(alpha,
                 (qRed(original) * 54 + qGreen(original) * 183 + qBlue(original) * 19 + 128) >> 8);
        const QRgb full = type == 2 ? qRgba(luminance, luminance, luminance, alpha)
                                    : qRgba(alpha - qRed(original), alpha - qGreen(original),
                                            alpha - qBlue(original), alpha);
        for (const auto& [strength, expectedMix] :
             {std::pair<double, int>{0.0, 0}, std::pair<double, int>{0.5, 128},
              std::pair<double, int>{1.0, 255}}) {
            QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.setPixel(0, 0, original);
            snow_canvas_filter_render::Parameters parameters;
            parameters.type = type;
            parameters.strength = strength;
            snow_canvas_filter_render::apply(image, parameters);
            const QRgb expected = expectedMix == 0 ? original
                                  : expectedMix == 255
                                      ? full
                                      : qRgba(blend(qRed(original), qRed(full), expectedMix),
                                              blend(qGreen(original), qGreen(full), expectedMix),
                                              blend(qBlue(original), qBlue(full), expectedMix),
                                              blend(qAlpha(original), qAlpha(full), expectedMix));
            require(image.pixel(0, 0) == expected,
                    "color-effect strength must use exact 8-bit interpolation");
        }
        for (const auto& [strength, expected] :
             {std::pair<double, QRgb>{std::numeric_limits<double>::quiet_NaN(), full},
              std::pair<double, QRgb>{std::numeric_limits<double>::infinity(), full},
              std::pair<double, QRgb>{-std::numeric_limits<double>::infinity(), original}}) {
            QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.setPixel(0, 0, original);
            snow_canvas_filter_render::Parameters parameters;
            parameters.type = type;
            parameters.strength = strength;
            snow_canvas_filter_render::apply(image, parameters);
            require(image.pixel(0, 0) == expected,
                    "non-finite color-effect strengths must normalize consistently");
        }
    }
}

void embossMatchesPixiFormulaAndPreservesPremultipliedAlpha() {
    QImage source(QSize(3, 3), QImage::Format_ARGB32_Premultiplied);
    source.fill(qRgb(102, 102, 102));
    source.setPixel(0, 0, qRgb(100, 100, 100));
    source.setPixel(1, 1, qRgba(20, 40, 60, 100));
    source.setPixel(2, 2, qRgb(105, 105, 105));

    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 4;
    parameters.logicalSamplingRadius = 1.0;
    for (double strength : {0.0, 0.2, 0.5, 0.63, 1.0}) {
        QImage output = source;
        parameters.strength = strength;
        snow_canvas_filter_render::apply(output, parameters);
        const double pixiStrength = strength * 10.0;
        const int expectedGray =
            qRound(qBound(0.0, 0.5 + pixiStrength * 15.0 / (3.0 * 255.0), 1.0) * 100.0);
        const QRgb center = output.pixel(1, 1);
        require(center == qRgba(expectedGray, expectedGray, expectedGray, 100),
                "emboss must use PixiJS diagonal sampling and map intensity to strength 0-10");
        for (int y = 0; y < output.height(); ++y) {
            for (int x = 0; x < output.width(); ++x) {
                const QRgb pixel = output.pixel(x, y);
                require(qRed(pixel) == qGreen(pixel) && qGreen(pixel) == qBlue(pixel),
                        "emboss output must be grayscale");
                require(qRed(pixel) <= qAlpha(pixel),
                        "emboss must preserve the premultiplied alpha invariant");
            }
        }
    }

    parameters.devicePixelRatio = 2.0;
    require(snow_canvas_filter_render::samplingRadiusPixels(parameters) == 2,
            "emboss sampling support must follow logical pixel and DPR scaling");
    parameters.logicalSamplingRadius = 0.0;
    require(snow_canvas_filter_render::samplingRadiusPixels(parameters) == 1,
            "emboss must retain a minimum one-pixel sampling support");

    QImage edgeClamped(QSize(2, 2), QImage::Format_ARGB32_Premultiplied);
    edgeClamped.fill(qRgb(10, 10, 10));
    edgeClamped.setPixel(1, 1, qRgb(13, 13, 13));
    parameters.devicePixelRatio = 1.0;
    parameters.logicalSamplingRadius = 1.0;
    parameters.strength = 0.5;
    snow_canvas_filter_render::apply(edgeClamped, parameters);
    require(edgeClamped.pixel(0, 0) == qRgb(143, 143, 143),
            "emboss must clamp diagonal samples to the image edge");

    for (bool ascending : {false, true}) {
        QImage clamped(QSize(3, 3), QImage::Format_ARGB32_Premultiplied);
        clamped.fill(qRgb(127, 127, 127));
        clamped.setPixel(0, 0, ascending ? qRgb(0, 0, 0) : qRgb(255, 255, 255));
        clamped.setPixel(2, 2, ascending ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
        parameters.strength = 1.0;
        snow_canvas_filter_render::apply(clamped, parameters);
        require(clamped.pixel(1, 1) == (ascending ? qRgb(255, 255, 255) : qRgb(0, 0, 0)),
                "emboss must clamp the computed grayscale channel at both endpoints");
    }
}

// Exercise every possible sample RGB-sum difference and center alpha against
// the original shader formula, including values near rounding boundaries.
void embossMatchesReferenceAcrossChannelDeltasAndAlpha() {
    constexpr int deltaCount = 1531;
    QImage source(deltaCount * 3, 256 * 3, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::transparent);
    const auto pixelWithSum = [](int sum) {
        const int red = std::min(sum, 255);
        const int green = std::min(sum - red, 255);
        return qRgb(red, green, sum - red - green);
    };
    for (int alpha = 0; alpha <= 255; ++alpha) {
        for (int delta = -765; delta <= 765; ++delta) {
            const int x = (delta + 765) * 3 + 1;
            const int y = alpha * 3 + 1;
            source.setPixel(x - 1, y - 1, pixelWithSum(std::max(0, -delta)));
            source.setPixel(x, y, qRgba(0, 0, 0, alpha));
            source.setPixel(x + 1, y + 1, pixelWithSum(std::max(0, delta)));
        }
    }
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 4;
    for (double strength : {0.0, 0.001, 0.05, 0.1, 0.37, 0.5, 1.0}) {
        parameters.strength = strength;
        QImage output = source;
        snow_canvas_filter_render::apply(output, parameters);
        for (int alpha = 0; alpha <= 255; ++alpha) {
            for (int delta = -765; delta <= 765; ++delta) {
                const double gray =
                    qBound(0.0, 0.5 + (strength * 10.0) * delta / (3.0 * 255.0), 1.0);
                const int channel = qRound(gray * alpha);
                require(output.pixel((delta + 765) * 3 + 1, alpha * 3 + 1) ==
                            qRgba(channel, channel, channel, alpha),
                        "emboss must match the reference for every channel delta and alpha");
            }
        }
    }
}

void embossRenderingPathsShareOneImmutableSource() {
    const QImage source = noisyPatternImage(QSize(40, 30));
    const QRect coverage(7, 5, 18, 14);
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 4;
    parameters.strength = 0.37;
    parameters.logicalSamplingRadius = 1.0;

    QImage mask(source.size(), QImage::Format_Alpha8);
    mask.fill(0);
    for (int y = coverage.top(); y <= coverage.bottom(); ++y) {
        std::fill(mask.scanLine(y) + coverage.left(), mask.scanLine(y) + coverage.right() + 1,
                  static_cast<uchar>(255));
    }
    std::vector<snow_canvas_filter_render::MaskSpan> spans;
    for (int y = coverage.top(); y <= coverage.bottom(); ++y) {
        spans.push_back({y, coverage.left(), coverage.right() + 1});
    }

    QImage rectangular = source;
    QImage regional = source;
    QImage masked = source;
    QImage sparse = source;
    QImage aliased = source;
    require(snow_canvas_filter_render::applyRect(source, rectangular, coverage, 1.0, parameters),
            "opaque rectangular emboss rendering must succeed");
    require(snow_canvas_filter_render::applyRegion(source, regional, QRegion(coverage), parameters),
            "opaque regional emboss rendering must succeed");
    require(snow_canvas_filter_render::applyMasked(source, masked, mask, coverage, parameters),
            "dense masked emboss rendering must succeed");
    require(snow_canvas_filter_render::applyMaskedSparse(source, sparse, mask, QPoint(), coverage,
                                                         spans, {coverage}, parameters),
            "sparse masked emboss rendering must succeed");
    require(snow_canvas_filter_render::applyRect(aliased, aliased, coverage, 1.0, parameters),
            "in-place rectangular emboss rendering must succeed");
    require(rectangular == regional && regional == masked && masked == sparse && sparse == aliased,
            "every emboss rendering path must sample the same immutable source pixels");

    QImage partialMask = mask.copy(coverage);
    partialMask.fill(117);
    QImage maskedPartial = source;
    QImage directPartial = source;
    require(snow_canvas_filter_render::applyMasked(source, maskedPartial, partialMask,
                                                   coverage.topLeft(), coverage, parameters) &&
                snow_canvas_filter_render::applyRect(source, directPartial, coverage, 117.0 / 255.0,
                                                     parameters),
            "partial-opacity emboss rendering must succeed");
    require(maskedPartial == directPartial,
            "emboss opacity and Alpha8 mask coverage must use identical blending");

    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            if (!coverage.contains(x, y)) {
                require(rectangular.pixel(x, y) == source.pixel(x, y),
                        "emboss must preserve pixels outside its destination coverage");
            }
        }
    }
}

void partialFilterRenderUsesABoundedSurface() {
    QImage image(QSize(1000, 1000), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    SnowSceneDisplayItem below{};
    below.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    below.width = 100.0;
    below.height = 100.0;
    below.fill = SnowColorRgba8{255, 0, 0, 255};
    below.fill_style = SNOW_FILL_STYLE_SOLID;
    below.opacity = 1.0;
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.opacity = 1.0;
    const SnowCanvasSceneItem items[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(filter),
    };
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;
    const QRegion exposed(QRect(490, 490, 20, 20));

    QPainter painter(&image);
    painter.setClipRegion(exposed);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter, &displayInfo, items, 2, exposed, nullptr, 0});
    painter.end();

    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(image.pixelColor(500, 500) == QColor(0, 255, 255),
            "the bounded compositor must preserve filter output");
    require(diagnostics.usedFilterPath, "an intersecting filter must use the filtered path");
    require(diagnostics.workingSurfacePixelCount == 20u * 20u,
            "the working surface must follow the exposed bounds for a local color filter");
    require(diagnostics.peakEffectPixelCount <= diagnostics.workingSurfacePixelCount,
            "an effect crop must not exceed its bounded working surface");
    require(diagnostics.maskPixelCount == 0 && diagnostics.opaqueRectDispatchCount == 1,
            "an aligned opaque color filter must bypass Alpha8 mask construction");

    filter.filter = snow_filter_render_spec_resolve(3, 0.5);
    const SnowCanvasSceneItem ignoredStrengthItems[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(filter),
    };
    image.fill(Qt::transparent);
    QPainter halfPainter(&image);
    halfPainter.setClipRegion(exposed);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &halfPainter, &displayInfo, ignoredStrengthItems, 2, exposed, nullptr, 0});
    halfPainter.end();
    const auto halfDiagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(image.pixelColor(500, 500) == QColor(0, 255, 255) &&
                halfDiagnostics.opaqueRectDispatchCount == 1 &&
                halfDiagnostics.constantOpacityRectDispatchCount == 0 &&
                halfDiagnostics.maskPixelCount == 0,
            "scene color-filter strength must be ignored on the mask-free path");

    filter.filter = snow_filter_render_spec_resolve(3, 0.0);
    const SnowCanvasSceneItem zeroStrengthItems[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(filter),
    };
    image.fill(Qt::transparent);
    QPainter zeroPainter(&image);
    zeroPainter.setClipRegion(exposed);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &zeroPainter, &displayInfo, zeroStrengthItems, 2, exposed, nullptr, 0});
    zeroPainter.end();
    const auto zeroDiagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(image.pixelColor(500, 500) == QColor(0, 255, 255) && zeroDiagnostics.usedFilterPath,
            "a zero-strength color filter must still render its full effect");

    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.rotation = 0.2;
    const SnowCanvasSceneItem rotatedItems[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(filter),
    };
    image.fill(Qt::transparent);
    QPainter rotatedPainter(&image);
    rotatedPainter.setClipRegion(exposed);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &rotatedPainter, &displayInfo, rotatedItems, 2, exposed, nullptr, 0});
    rotatedPainter.end();
    const auto rotatedDiagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(rotatedDiagnostics.maskPixelCount > 0 &&
                rotatedDiagnostics.opaqueRectDispatchCount == 0 &&
                rotatedDiagnostics.constantOpacityRectDispatchCount == 0,
            "a rotated color filter must retain antialiased Alpha8 coverage");
}

void uniformGaussianBlurPreservesColor() {
    QImage image(96, 64, QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(30, 90, 150, 210));
    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 1;
    parameters.logicalSigma = 8.0;

    snow_canvas_filter_render::apply(image, parameters);

    const QColor pixel = image.pixelColor(48, 32);
    require(std::abs(pixel.red() - 30) <= 1 && std::abs(pixel.green() - 90) <= 1 &&
                std::abs(pixel.blue() - 150) <= 1 && pixel.alpha() == 210,
            "clamped Gaussian edges must preserve a uniform premultiplied image within rounding");
}

QImage referenceGaussian(const QImage& source, double sigma) {
    const int radius = qCeil(3.0 * sigma + 1.0);
    std::vector<double> kernel(static_cast<std::size_t>(radius * 2 + 1));
    double weightSum = 0.0;
    std::size_t kernelIndex = 0;
    for (int offset = -radius; offset <= radius; ++offset) {
        const double weight = std::exp(-(offset * offset) / (2.0 * sigma * sigma));
        kernel[kernelIndex] = weight;
        weightSum += weight;
        ++kernelIndex;
    }
    for (double& weight : kernel) {
        weight /= weightSum;
    }
    std::vector<double> horizontal(static_cast<std::size_t>(source.width()) *
                                   static_cast<std::size_t>(source.height()) * 4u);
    for (int y = 0; y < source.height(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(source.constScanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            double values[4]{};
            kernelIndex = 0;
            for (int offset = -radius; offset <= radius; ++offset) {
                const QRgb pixel = line[qBound(0, x + offset, source.width() - 1)];
                const double weight = kernel[kernelIndex];
                values[0] += qRed(pixel) * weight;
                values[1] += qGreen(pixel) * weight;
                values[2] += qBlue(pixel) * weight;
                values[3] += qAlpha(pixel) * weight;
                ++kernelIndex;
            }
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(source.width()) +
                 static_cast<std::size_t>(x)) *
                4u;
            std::copy(values, values + 4, horizontal.begin() + static_cast<std::ptrdiff_t>(index));
        }
    }
    QImage result(source.size(), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        auto* output = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            double values[4]{};
            kernelIndex = 0;
            for (int offset = -radius; offset <= radius; ++offset) {
                const int sampleY = qBound(0, y + offset, source.height() - 1);
                const std::size_t index =
                    (static_cast<std::size_t>(sampleY) * static_cast<std::size_t>(source.width()) +
                     static_cast<std::size_t>(x)) *
                    4u;
                const double weight = kernel[kernelIndex];
                for (int channel = 0; channel < 4; ++channel) {
                    values[channel] +=
                        horizontal[index + static_cast<std::size_t>(channel)] * weight;
                }
                ++kernelIndex;
            }
            const int alpha = qBound(0, qRound(values[3]), 255);
            output[x] = qRgba(qMin(alpha, qBound(0, qRound(values[0]), 255)),
                              qMin(alpha, qBound(0, qRound(values[1]), 255)),
                              qMin(alpha, qBound(0, qRound(values[2]), 255)), alpha);
        }
    }
    return result;
}

double premultipliedSsim(const QImage& first, const QImage& second) {
    const std::size_t count =
        static_cast<std::size_t>(first.width()) * static_cast<std::size_t>(first.height()) * 4u;
    double firstMean = 0.0;
    double secondMean = 0.0;
    const auto channel = [](QRgb pixel, int index) {
        switch (index) {
        case 0:
            return qRed(pixel);
        case 1:
            return qGreen(pixel);
        case 2:
            return qBlue(pixel);
        default:
            return qAlpha(pixel);
        }
    };
    for (int y = 0; y < first.height(); ++y) {
        const auto* a = reinterpret_cast<const QRgb*>(first.constScanLine(y));
        const auto* b = reinterpret_cast<const QRgb*>(second.constScanLine(y));
        for (int x = 0; x < first.width(); ++x) {
            for (int c = 0; c < 4; ++c) {
                firstMean += channel(a[x], c);
                secondMean += channel(b[x], c);
            }
        }
    }
    firstMean /= static_cast<double>(count);
    secondMean /= static_cast<double>(count);
    double firstVariance = 0.0;
    double secondVariance = 0.0;
    double covariance = 0.0;
    for (int y = 0; y < first.height(); ++y) {
        const auto* a = reinterpret_cast<const QRgb*>(first.constScanLine(y));
        const auto* b = reinterpret_cast<const QRgb*>(second.constScanLine(y));
        for (int x = 0; x < first.width(); ++x) {
            for (int c = 0; c < 4; ++c) {
                const double da = channel(a[x], c) - firstMean;
                const double db = channel(b[x], c) - secondMean;
                firstVariance += da * da;
                secondVariance += db * db;
                covariance += da * db;
            }
        }
    }
    const double denominator = static_cast<double>(qMax<std::size_t>(1, count - 1));
    firstVariance /= denominator;
    secondVariance /= denominator;
    covariance /= denominator;
    constexpr double c1 = 6.5025;
    constexpr double c2 = 58.5225;
    return ((2.0 * firstMean * secondMean + c1) * (2.0 * covariance + c2)) /
           ((firstMean * firstMean + secondMean * secondMean + c1) *
            (firstVariance + secondVariance + c2));
}

void approximateGaussianMeetsReferenceQualityFloor() {
    struct Fixture {
        QImage image;
        double sigma;
    };
    std::vector<Fixture> fixtures;
    const auto make = [](int seed) {
        QImage image(96, 64, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                const int alpha = 64 + ((x * 7 + y * 13 + seed) % 192);
                line[x] = qRgba((x * 3 + seed) % (alpha + 1), (y * 5 + seed) % (alpha + 1),
                                (x + y * 2 + seed) % (alpha + 1), alpha);
            }
        }
        return image;
    };
    fixtures.push_back({make(3), 0.5});
    QImage text = make(11);
    {
        QPainter painter(&text);
        painter.setPen(Qt::white);
        painter.setFont(QFont("Arial", 9));
        painter.drawText(QRect(2, 2, 92, 60), Qt::AlignCenter, "Small text 1px");
    }
    fixtures.push_back({text, 1.0});
    QImage lines(96, 64, QImage::Format_ARGB32_Premultiplied);
    lines.fill(Qt::transparent);
    {
        QPainter painter(&lines);
        painter.setPen(QPen(Qt::white, 1));
        painter.drawLine(48, 0, 48, 63);
        painter.drawLine(0, 32, 95, 32);
    }
    fixtures.push_back({lines, 2.0});
    QImage checker(96, 64, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 96; ++x)
            checker.setPixel(x, y, ((x / 2 + y / 2) & 1) ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
    fixtures.push_back({checker, 4.0});
    QImage impulse(96, 64, QImage::Format_ARGB32_Premultiplied);
    impulse.fill(Qt::transparent);
    impulse.setPixel(48, 32, qRgba(255, 64, 32, 255));
    fixtures.push_back({impulse, 8.0});
    QImage edge(96, 64, QImage::Format_ARGB32_Premultiplied);
    edge.fill(Qt::black);
    {
        QPainter painter(&edge);
        painter.fillRect(48, 0, 48, 64, QColor(20, 220, 80));
    }
    fixtures.push_back({edge, 18.5});
    fixtures.push_back({make(29), 64.0});
    fixtures.push_back({make(41), 128.0});

    double corpusSsim = 0.0;
    for (const Fixture& fixture : fixtures) {
        const QImage reference = referenceGaussian(fixture.image, fixture.sigma);
        QImage approximate = fixture.image;
        snow_canvas_filter_render::Parameters parameters;
        parameters.type = 1;
        parameters.logicalSigma = fixture.sigma;
        snow_canvas_filter_render::apply(approximate, parameters, nullptr,
                                         snow_canvas_filter_render::ExecutionOptions{true, true});
        const double ssim = premultipliedSsim(reference, approximate);
        require(ssim >= 0.85, "each Gaussian reference fixture must reach SSIM 0.85");
        corpusSsim += ssim;
        for (int y = 0; y < approximate.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(approximate.constScanLine(y));
            for (int x = 0; x < approximate.width(); ++x) {
                require(qRed(line[x]) <= qAlpha(line[x]) && qGreen(line[x]) <= qAlpha(line[x]) &&
                            qBlue(line[x]) <= qAlpha(line[x]),
                        "Gaussian reference fixtures must remain premultiplied");
            }
        }
    }
    require(corpusSsim / static_cast<double>(fixtures.size()) >= 0.90,
            "the Gaussian reference corpus must reach mean SSIM 0.90");
}

void mosaicIntensityDoesNotAffectTransparency() {
    QImage source(4, 1, QImage::Format_ARGB32_Premultiplied);
    source.setPixel(0, 0, qRgba(0, 0, 0, 255));
    source.setPixel(1, 0, qRgba(64, 64, 64, 255));
    source.setPixel(2, 0, qRgba(128, 128, 128, 255));
    source.setPixel(3, 0, qRgba(255, 255, 255, 255));

    snow_canvas_filter_render::Parameters parameters;
    parameters.type = 0;
    parameters.logicalBlockSize = 4.0;

    QImage lowIntensity = source;
    parameters.strength = 0.0;
    snow_canvas_filter_render::apply(lowIntensity, parameters);

    QImage highIntensity = source;
    parameters.strength = 1.0;
    snow_canvas_filter_render::apply(highIntensity, parameters);

    require(lowIntensity == highIntensity,
            "mosaic intensity must not alter source-to-mosaic transparency");
    for (int x = 0; x < lowIntensity.width(); ++x) {
        require(lowIntensity.pixel(x, 0) == source.pixel(2, 0),
                "mosaic must replace every cell with its fully opaque sampled color");
    }
}

void mosaicRenderingIsIndependentOfFilterBounds() {
    const QSize imageSize(128, 128);
    QImage background(imageSize, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < background.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(background.scanLine(y));
        for (int x = 0; x < background.width(); ++x) {
            line[x] = qRgba(x * 2, y * 2, (x + y) / 2, 255);
        }
    }

    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 32.0;
    filter.height = 32.0;
    filter.filter = snow_filter_render_spec_resolve(0, 0.5);
    filter.opacity = 1.0;
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = imageSize.width();
    displayInfo.surface_height = imageSize.height();
    displayInfo.camera_zoom = 1.0;

    QImage smallFilter(imageSize, QImage::Format_ARGB32_Premultiplied);
    smallFilter.fill(Qt::transparent);
    QPainter smallPainter(&smallFilter);
    const SnowCanvasSceneItem smallItem(filter);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &smallPainter,
        &displayInfo,
        &smallItem,
        1,
        QRegion(smallFilter.rect()),
        nullptr,
        0,
        &background,
    });
    smallPainter.end();

    filter.width = 96.0;
    filter.height = 96.0;
    QImage largeFilter(imageSize, QImage::Format_ARGB32_Premultiplied);
    largeFilter.fill(Qt::transparent);
    QPainter largePainter(&largeFilter);
    const SnowCanvasSceneItem largeItem(filter);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &largePainter,
        &displayInfo,
        &largeItem,
        1,
        QRegion(largeFilter.rect()),
        nullptr,
        0,
        &background,
    });
    largePainter.end();

    for (int y = 52; y < 76; ++y) {
        for (int x = 52; x < 76; ++x) {
            require(smallFilter.pixel(x, y) == largeFilter.pixel(x, y),
                    "mosaic pixels inside equal filter coverage must not depend on filter bounds");
        }
    }
}

void adaptiveGaussianReductionAndOpaqueMaskStayValid() {
    const QSize size(513, 257);
    QImage source(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(source.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            const int alpha = 96 + ((x * 7 + y * 11) & 0x9f);
            line[x] = qRgba((x * 5 + y * 3) % (alpha + 1), (x * 2 + y * 9) % (alpha + 1),
                            (x * 13 + y) % (alpha + 1), alpha);
        }
    }

    struct ReductionCase {
        double sigma;
        qreal devicePixelRatio;
        int expectedFactor;
    };
    for (const ReductionCase reduction : {
             ReductionCase{0.5, 1.0, 1},
             ReductionCase{1.99, 1.0, 1},
             ReductionCase{2.0, 1.0, 2},
             ReductionCase{3.99, 1.0, 2},
             ReductionCase{4.0, 1.0, 4},
             ReductionCase{4.1, 1.0, 4},
             ReductionCase{7.99, 1.0, 4},
             ReductionCase{8.0, 1.0, 8},
             ReductionCase{15.99, 1.0, 8},
             ReductionCase{16.0, 1.0, 16},
             ReductionCase{18.5, 1.0, 16},
             ReductionCase{18.5, 2.0, 32},
             ReductionCase{32.0, 1.0, 32},
             ReductionCase{128.0, 1.0, 64},
         }) {
        QImage scalar = source;
        QImage pooled = source;
        snow_canvas_filter_render::Parameters parameters;
        parameters.type = 1;
        parameters.logicalSigma = reduction.sigma;
        parameters.logicalSamplingRadius = reduction.sigma * 3.0 + 1.0;
        parameters.devicePixelRatio = reduction.devicePixelRatio;
        snow_canvas_filter_render::RenderWorkspace scalarWorkspace(0);
        snow_canvas_filter_render::RenderWorkspace pooledWorkspace(0);
        snow_canvas_filter_render::apply(scalar, parameters, &scalarWorkspace,
                                         snow_canvas_filter_render::ExecutionOptions{true, true});
        snow_canvas_filter_render::apply(pooled, parameters, &pooledWorkspace,
                                         snow_canvas_filter_render::ExecutionOptions{false, false});
        require(scalar == pooled,
                "adaptive Gaussian reduction must be deterministic across execution modes");
        require(pooledWorkspace.diagnostics().adaptiveBlurFactor == reduction.expectedFactor,
                "Gaussian reduction must select the expected aggressive power-of-two factor");
        for (int y = 0; y < pooled.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(pooled.constScanLine(y));
            for (int x = 0; x < pooled.width(); ++x) {
                require(qRed(line[x]) <= qAlpha(line[x]) && qGreen(line[x]) <= qAlpha(line[x]) &&
                            qBlue(line[x]) <= qAlpha(line[x]),
                        "aggressively reduced Gaussian output must remain premultiplied");
            }
        }
    }

    snow_canvas_filter_render::Parameters lowSigma;
    lowSigma.type = 1;
    lowSigma.logicalSigma = 0.5;
    lowSigma.logicalSamplingRadius = 2.5;
    QImage expected = source;
    snow_canvas_filter_render::apply(expected, lowSigma);
    QImage actual(size, QImage::Format_ARGB32_Premultiplied);
    actual.fill(Qt::transparent);
    QImage opaqueMask(size, QImage::Format_Alpha8);
    opaqueMask.fill(255);
    require(
        snow_canvas_filter_render::applyMasked(source, actual, opaqueMask, source.rect(), lowSigma),
        "factor-one opaque Gaussian mask must render successfully");
    require(actual == expected,
            "factor-one opaque Gaussian mask must match direct Gaussian output");
}

QRgb referenceBlend(QRgb current, QRgb target, int mix) {
    const auto blend = [mix](int first, int second) {
        return (first * (255 - mix) + second * mix + 127) / 255;
    };
    const int alpha = blend(qAlpha(current), qAlpha(target));
    return qRgba(qMin(alpha, blend(qRed(current), qRed(target))),
                 qMin(alpha, blend(qGreen(current), qGreen(target))),
                 qMin(alpha, blend(qBlue(current), qBlue(target))), alpha);
}

void maskedMosaicMatchesReferenceAcrossCoverageAndOrigins() {
    const QSize size(37, 23);
    QImage source(size, QImage::Format_ARGB32_Premultiplied);
    QImage destination(size, QImage::Format_ARGB32_Premultiplied);
    QImage mask(size, QImage::Format_Alpha8);
    std::mt19937 generator(0x7612u);
    for (int y = 0; y < size.height(); ++y) {
        auto* sourceLine = reinterpret_cast<QRgb*>(source.scanLine(y));
        auto* destinationLine = reinterpret_cast<QRgb*>(destination.scanLine(y));
        auto* maskLine = mask.scanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            const int sourceAlpha = static_cast<int>(generator() & 0xffu);
            const int destinationAlpha = static_cast<int>(generator() & 0xffu);
            sourceLine[x] =
                qRgba(static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      sourceAlpha);
            destinationLine[x] = qRgba(
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                destinationAlpha);
            const int pattern = (x + y * 3) % 7;
            maskLine[x] =
                static_cast<uchar>(pattern == 0 ? 0 : (pattern <= 3 ? 255 : pattern * 31));
        }
    }
    const QRect affected(2, 1, size.width() - 5, size.height() - 3);
    for (int physicalBlock : {1, 2, 7, 12}) {
        for (qreal dpr : {1.0, 1.25, 2.0}) {
            for (const QPointF origin :
                 {QPointF(0.0, 0.0), QPointF(-3.0, 5.0), QPointF(2.4, -4.6)}) {
                snow_canvas_filter_render::Parameters parameters;
                parameters.type = 0;
                parameters.logicalBlockSize = physicalBlock / dpr;
                parameters.devicePixelRatio = dpr;
                parameters.gridOriginInImage = origin;
                QImage expected = destination;
                const int block =
                    qMax(1, qRound(parameters.logicalBlockSize * parameters.devicePixelRatio));
                const int originX = qRound(origin.x());
                const int originY = qRound(origin.y());
                const int firstX =
                    originX +
                    static_cast<int>(std::floor(-originX / static_cast<double>(block))) * block;
                const int firstY =
                    originY +
                    static_cast<int>(std::floor(-originY / static_cast<double>(block))) * block;
                for (int y = affected.top(); y <= affected.bottom(); ++y) {
                    auto* expectedLine = reinterpret_cast<QRgb*>(expected.scanLine(y));
                    const auto* maskLine = mask.constScanLine(y);
                    const int row = (y - firstY) / block;
                    const int sampleY =
                        qBound(0, firstY + row * block + block / 2, size.height() - 1);
                    for (int x = affected.left(); x <= affected.right(); ++x) {
                        const int column = (x - firstX) / block;
                        const int sampleX =
                            qBound(0, firstX + column * block + block / 2, size.width() - 1);
                        expectedLine[x] = referenceBlend(
                            expectedLine[x], source.pixel(sampleX, sampleY), maskLine[x]);
                    }
                }
                QImage actual = destination;
                require(snow_canvas_filter_render::applyMasked(source, actual, mask, affected,
                                                               parameters),
                        "masked mosaic must accept valid premultiplied buffers");
                require(actual == expected,
                        "optimized masked mosaic must match the scalar reference");
            }
        }
    }
}

void nearlyAlignedMosaicMatchesPixelAlignedCoverage() {
    const QSize size(192, 128);
    const QImage background = noisyPatternImage(size);
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = size.width();
    displayInfo.surface_height = size.height();
    displayInfo.camera_zoom = 1.0;

    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(0, 1.0);
    filter.opacity = 1.0;
    const auto render = [&](double offset) {
        filter.center_x = -36.0 + offset;
        filter.center_y = offset;
        const SnowCanvasSceneItem item(filter);
        QImage output(size, QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        QPainter painter(&output);
        snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
            &painter,
            &displayInfo,
            &item,
            1,
            QRegion(output.rect()),
            nullptr,
            0,
            &background,
        });
        painter.end();
        return output;
    };
    const QImage aligned = render(0.0);
    require(aligned != background, "the aligned mosaic fixture must change the background");
    require(render(-1e-7) == aligned && render(1e-7) == aligned,
            "near-aligned mosaic bounds must preserve Alpha8 edge coverage");
}

void mosaicPlanningCropsDirtyOutputAndBatchesEquivalentBlocks() {
    const QSize size(192, 128);
    QImage background(size, QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(40, 90, 160));
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = size.width();
    displayInfo.surface_height = size.height();
    displayInfo.camera_zoom = 1.0;

    SnowSceneDisplayItem largeFilter{};
    largeFilter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    largeFilter.width = 160.0;
    largeFilter.height = 120.0;
    largeFilter.filter = snow_filter_render_spec_resolve(0, 1.0);
    largeFilter.opacity = 0.85;
    const SnowCanvasSceneItem largeItem(largeFilter);
    const QRegion dirty(QRect(64, 40, 64, 64));
    QImage dirtyOutput(size, QImage::Format_ARGB32_Premultiplied);
    dirtyOutput.fill(Qt::transparent);
    QPainter dirtyPainter(&dirtyOutput);
    dirtyPainter.setClipRegion(dirty);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &dirtyPainter,
        &displayInfo,
        &largeItem,
        1,
        dirty,
        nullptr,
        0,
        &background,
    });
    dirtyPainter.end();
    const auto dirtyDiagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(dirtyDiagnostics.maskPixelCount == 0 &&
                dirtyDiagnostics.constantOpacityRectDispatchCount == 1,
            "an aligned dirty mosaic pass must avoid allocating a coverage mask");
    require(dirtyDiagnostics.peakEffectPixelCount == 64u * 64u,
            "mosaic effect diagnostics must report the actual destination size");
    require(dirtyDiagnostics.workingSurfacePixelCount <= 88u * 88u,
            "the mosaic source halo must use the half-block dependency radius");

    SnowSceneDisplayItem first = largeFilter;
    first.width = 96.0;
    first.height = 96.0;
    first.filter = snow_filter_render_spec_resolve(0, 0.50);
    SnowSceneDisplayItem second = first;
    second.center_x = 4.0;
    second.filter = snow_filter_render_spec_resolve(0, 0.52);
    const SnowCanvasSceneItem groupedItems[] = {
        SnowCanvasSceneItem(first),
        SnowCanvasSceneItem(second),
    };
    QImage groupedOutput(size, QImage::Format_ARGB32_Premultiplied);
    groupedOutput.fill(Qt::transparent);
    QPainter groupedPainter(&groupedOutput);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &groupedPainter,
        &displayInfo,
        groupedItems,
        2,
        QRegion(groupedOutput.rect()),
        nullptr,
        0,
        &background,
    });
    groupedPainter.end();
    const auto groupedDiagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(groupedDiagnostics.originalFilterCount == 2 &&
                groupedDiagnostics.effectDispatchCount == 1 &&
                groupedDiagnostics.batchedFilterCount == 1,
            "mosaics with equal physical blocks must share one effect dispatch");
}

void intensityFilterBatchingRequiresEqualNormalizedStrength(std::uint32_t type) {
    const QSize size(160, 120);
    QImage background(size, QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(40, 90, 160));
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = size.width();
    displayInfo.surface_height = size.height();
    displayInfo.camera_zoom = 1.0;

    const auto render = [&](double secondStrength) {
        SnowSceneDisplayItem first{};
        first.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        first.width = 96.0;
        first.height = 96.0;
        first.filter = snow_filter_render_spec_resolve(type, 0.5);
        first.opacity = 1.0;
        SnowSceneDisplayItem second = first;
        second.center_x = 4.0;
        second.filter = snow_filter_render_spec_resolve(type, secondStrength);
        const SnowCanvasSceneItem items[] = {
            SnowCanvasSceneItem(first),
            SnowCanvasSceneItem(second),
        };
        QImage output(size, QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        QPainter painter(&output);
        snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
            &painter,
            &displayInfo,
            items,
            2,
            QRegion(output.rect()),
            nullptr,
            0,
            &background,
        });
        painter.end();
        if (type == 6) {
            require(output.pixelColor(size.width() / 2, size.height() / 2) ==
                        QColor(qRound(40 + (255 - 40) * (secondStrength * 2 - 1)),
                               qRound(90 + (255 - 90) * (secondStrength * 2 - 1)),
                               qRound(160 + (255 - 160) * (secondStrength * 2 - 1))),
                    "scene brightness must use the requested intensity on the direct region path");
        }
        return snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    };

    const auto equalStrength = render(0.5);
    require(
        equalStrength.originalFilterCount == 2 && equalStrength.effectDispatchCount == 1 &&
            equalStrength.batchedFilterCount == 1,
        "overlapping intensity-based regions with equal strengths must share one effect dispatch");
    const auto differentStrength = render(0.6);
    require(differentStrength.originalFilterCount == 2 &&
                differentStrength.effectDispatchCount == 2 &&
                differentStrength.batchedFilterCount == 0,
            "overlapping intensity-based regions with different strengths must use separate "
            "dispatches");
}

void filteredBackgroundIsCompositedOnce() {
    QImage image(QSize(80, 80), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QImage background(image.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(200, 20, 40, 128));
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.opacity = 1.0;
    const SnowCanvasSceneItem item(filter);
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        &item,
        1,
        QRegion(image.rect()),
        nullptr,
        0,
        &background,
    });
    painter.end();

    require(image.pixelColor(40, 40).alpha() == 128,
            "a semitransparent filtered background must be composited exactly once");
}

void cachedFiltersPreserveTransparentBackdrops() {
    class Backdrop final : public SnowCanvasCustomRenderer {
      public:
        QImage image;
        void renderBeforeCanvas(QPainter& painter,
                                const SnowCanvasRenderContext& context) override {
            painter.drawImage(context.viewportRect, image);
        }
    } backdrop;
    backdrop.image = QImage(40, 40, QImage::Format_ARGB32_Premultiplied);
    backdrop.image.fill(QColor(40, 120, 200, 96));
    {
        QPainter painter(&backdrop.image);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(0, 0, 12, 40), Qt::transparent);
    }
    SceneDisplayInfo info{};
    info.surface_width = 80;
    info.surface_height = 80;
    info.camera_zoom = 1.0;
    info.clear_color = {255, 255, 255, 255};
    const QRect viewport(0, 0, 80, 80);
    SnowSceneDisplayItem annotation{};
    annotation.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    annotation.width = 40;
    annotation.height = 80;
    annotation.fill = {40, 120, 200, 96};
    annotation.fill_style = SNOW_FILL_STYLE_SOLID;
    annotation.opacity = 1.0;
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 32;
    filter.height = 32;
    filter.opacity = 1.0;
    filter.element_id = {1, 1};
    for (const qreal dpr : {1.0, 1.25, 2.0}) {
        const SnowCanvasRenderContext context{viewport, QRegion(viewport), QTransform(), dpr};
        for (int sourceKind = 0; sourceKind < 3; ++sourceKind) {
            for (const std::uint32_t type : {0u, 1u, 2u, 3u, 4u, 6u}) {
                filter.filter = snow_filter_render_spec_resolve(type, 0.7);
                const SnowCanvasSceneItem items[]{SnowCanvasSceneItem(annotation),
                                                  SnowCanvasSceneItem(filter)};
                int namespaceToken = 0;
                snow_canvas_filter_render::RenderWorkspace workspace;
                const auto render = [&](int mode) {
                    QImage output(QSize(qCeil(80 * dpr), qCeil(80 * dpr)),
                                  QImage::Format_ARGB32_Premultiplied);
                    output.setDevicePixelRatio(dpr);
                    output.fill(Qt::transparent);
                    QPainter painter(&output);
                    snow_canvas_renderer::SceneRenderRequest request;
                    request.painter = &painter;
                    request.displayInfo = &info;
                    request.sceneItems = sourceKind == 2 ? items : items + 1;
                    request.sceneItemCount = sourceKind == 2 ? 2 : 1;
                    request.exposedRegion = QRegion(viewport);
                    request.backgroundImage = sourceKind == 0 ? &backdrop.image : nullptr;
                    request.backgroundRenderer = sourceKind == 1 ? &backdrop : nullptr;
                    request.backgroundContext = &context;
                    request.workspace = &workspace;
                    request.cacheNamespace = &namespaceToken;
                    request.clearBackgroundEnabled = false;
                    request.enableFilterTileCache = mode != 0;
                    if (mode == 2)
                        snow_canvas_renderer::renderSceneItemsTiled(request);
                    else
                        snow_canvas_renderer::renderSceneItems(request);
                    painter.end();
                    return output;
                };
                const QImage direct = render(0);
                require(direct.pixelColor(0, 0).alpha() == 0 &&
                            direct.pixelColor(qRound(40 * dpr), qRound(40 * dpr)).alpha() > 0 &&
                            direct.pixelColor(qRound(40 * dpr), qRound(40 * dpr)).alpha() < 255,
                        "filter backdrop fixture must retain transparent and translucent pixels");
                for (const int mode : {1, 2}) {
                    snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
                    require(render(mode) == direct && render(mode) == direct,
                            "cold and retained filters must honor disabled background clearing "
                            "for scaled images, custom backdrops and translucent annotations");
                }
                snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
            }
        }
    }
}

void emptySceneStillRendersBackgroundOnce() {
    QImage image(QSize(24, 18), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QImage background(image.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(30, 110, 210, 128));
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;

    QPainter painter(&image);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        nullptr,
        0,
        QRegion(image.rect()),
        nullptr,
        0,
        &background,
    });
    painter.end();

    const QColor pixel = image.pixelColor(12, 9);
    require(pixel.alpha() == 128 && std::abs(pixel.red() - 30) <= 1 &&
                std::abs(pixel.green() - 110) <= 1 && std::abs(pixel.blue() - 210) <= 1,
            "an empty scene must composite its supplied background exactly once");
}

void penFilterUsesRawRoundStrokeMaskForEveryEffect() {
    const QSize imageSize(96, 96);
    QImage background(imageSize, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < background.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(background.scanLine(y));
        for (int x = 0; x < background.width(); ++x) {
            const int checker = ((x / 3 + y / 3) & 1) != 0 ? 96 : 0;
            line[x] = qRgb((x * 5 + checker + 17) & 255, (y * 7 + checker + 31) & 255,
                           (x * 3 + y * 2 + checker + 47) & 255);
        }
    }

    const SnowArrowPoint points[] = {
        {-20.0, 0.0},
        {0.0, 0.0},
        {0.0, 20.0},
    };
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = imageSize.width();
    displayInfo.surface_height = imageSize.height();
    displayInfo.camera_zoom = 1.0;

    const auto render = [&](std::uint32_t type, double strokeWidth) {
        SnowSceneDisplayItem filter{};
        filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        filter.is_free_draw = 1;
        filter.arrow_points = points;
        filter.arrow_point_count = static_cast<std::uint32_t>(std::size(points));
        filter.stroke_width = strokeWidth;
        filter.filter = snow_filter_render_spec_resolve(type, 0.75);
        filter.opacity = 1.0;
        const SnowCanvasSceneItem item(filter);

        QImage output(imageSize, QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        QPainter painter(&output);
        snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
            &painter,
            &displayInfo,
            &item,
            1,
            QRegion(output.rect()),
            nullptr,
            0,
            &background,
        });
        painter.end();
        return output;
    };

    for (const std::uint32_t type : {0u, 1u, 2u, 3u, 4u, 6u}) {
        const QImage output = render(type, 12.0);
        require(output.pixel(38, 48) != background.pixel(38, 48),
                "every filter effect must be applied through a pen stroke");
        require(output.pixel(8, 8) == background.pixel(8, 8),
                "pen filtering must leave pixels outside the stroke unchanged");
    }

    const QImage narrow = render(3, 4.0);
    const QImage wide = render(3, 12.0);
    require(narrow.pixel(38, 52) == background.pixel(38, 52) &&
                wide.pixel(38, 52) != background.pixel(38, 52),
            "pen filter width must expand the mask around the raw centerline");
    require(wide.pixel(24, 48) != background.pixel(24, 48),
            "pen filter endpoints must use round caps");
    require(wide.pixel(52, 44) != background.pixel(52, 44),
            "pen filter corners must use round joins");

    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(
        diagnostics.maskPixelCount > 0 && diagnostics.opaqueRectDispatchCount == 0,
        "pen filters must use the general path-mask branch rather than the rectangle fast path");
}

void penSpatialFiltersUseSingleImmutableSource() {
    const QSize imageSize(320, 320);
    const QImage background = noisyPatternImage(imageSize);
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = imageSize.width();
    displayInfo.surface_height = imageSize.height();
    displayInfo.camera_zoom = 1.0;

    const auto render = [&](std::uint32_t type, bool freeDraw, bool tiled) {
        const SnowArrowPoint points[] = {
            {-320.0, 0.0},
            {320.0, 0.0},
        };
        SnowSceneDisplayItem filter{};
        filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        filter.center_x = 0.0;
        filter.center_y = 0.0;
        filter.width = 640.0;
        filter.height = 640.0;
        filter.is_free_draw = freeDraw ? 1 : 0;
        filter.arrow_points = freeDraw ? points : nullptr;
        filter.arrow_point_count = freeDraw ? static_cast<std::uint32_t>(std::size(points)) : 0;
        filter.stroke_width = 640.0;
        filter.filter = snow_filter_render_spec_resolve(type, 0.75);
        filter.opacity = 1.0;
        const SnowCanvasSceneItem item(filter);

        QImage output(imageSize, QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        QPainter painter(&output);
        int cacheNamespace = 0;
        snow_canvas_renderer::SceneRenderRequest request;
        request.painter = &painter;
        request.displayInfo = &displayInfo;
        request.sceneItems = &item;
        request.sceneItemCount = 1;
        request.exposedRegion = QRegion(output.rect());
        request.backgroundImage = &background;
        request.cacheNamespace = tiled ? &cacheNamespace : nullptr;
        if (tiled) {
            snow_canvas_filter_tile_cache::clear();
            snow_canvas_renderer::renderSceneItemsTiled(request);
            snow_canvas_filter_tile_cache::clear();
        } else {
            snow_canvas_renderer::renderSceneItems(request);
        }
        painter.end();
        return output;
    };

    for (const std::uint32_t type : {0u, 4u}) {
        const QImage rectangle = render(type, false, false);
        const QImage pen = render(type, true, false);
        const QImage tiledPen = render(type, true, true);
        require(pen == rectangle, type == 0
                                      ? "tiled Pen Mosaic dispatches must sample one immutable "
                                        "pre-effect image"
                                      : "tiled Pen Emboss dispatches must sample one immutable "
                                        "pre-effect image");
        require(tiledPen == rectangle,
                "canvas-tiled spatial Pen Filters must match the full-surface result");
    }
}

void penFilterGeometryCacheRebuildsOnlyTheFinalChunk() {
    std::vector<SnowArrowPoint> points;
    for (int index = 0; index <= 130; ++index) {
        points.push_back(SnowArrowPoint{
            static_cast<double>(index),
            static_cast<double>((index % 9) * 3),
        });
    }
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.element_id = SnowElementId{91, 4};
    filter.is_free_draw = 1;
    filter.arrow_points = points.data();
    filter.arrow_point_count = static_cast<std::uint32_t>(points.size());
    filter.stroke_width = 18.0;
    filter.opacity = 1.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    SnowCanvasSceneItem item(filter);

    std::size_t builds = 0;
    std::size_t reuses = 0;
    item.takePenFilterGeometryDiagnostics(&builds, &reuses);
    require(builds == 5 && reuses == 0,
            "130 Pen Filter segments must build five 32-segment geometry chunks");

    for (int index = 131; index <= 138; ++index) {
        points.push_back(SnowArrowPoint{
            static_cast<double>(index),
            static_cast<double>((index % 9) * 3),
        });
    }
    require(item.applyPenFilterGeometryPatch(0, 1, 131, points.data() + 131, 8, false),
            "the incremental Pen Filter geometry patch must apply");
    builds = 0;
    reuses = 0;
    item.takePenFilterGeometryDiagnostics(&builds, &reuses);
    require(builds == 1 && reuses == 5,
            "an append must preserve every existing geometry chunk and build only the new tail");
    require(!item.applyPenFilterGeometryPatch(0, 2, 139, nullptr, 0, false),
            "a stale expected geometry revision must be rejected");

    std::vector<std::uint32_t> queried;
    std::size_t candidates = 0;
    item.queryPenSegmentChunks(QRectF(120.0, -20.0, 30.0, 60.0), &queried, &candidates);
    require(!queried.empty() && candidates >= queried.size(),
            "the canvas-space chunk index must find the appended tail");
    builds = 0;
    reuses = 0;
    item.takePenFilterGeometryDiagnostics(&builds, &reuses);
    require(builds == 0, "camera translation and zoom must not rerun the canvas-space stroker");

    SnowCanvasSceneItem copy(item);
    copy.queryPenSegmentChunks(QRectF(120.0, -20.0, 30.0, 60.0), &queried);
    require(!queried.empty(), "copying an item must preserve owned points and indexed geometry");
}

void retainedPenFilterMaskSkipsRasterAndScanOnReuse() {
    QImage background(QSize(160, 120), QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(30, 90, 150));
    QImage output(background.size(), QImage::Format_ARGB32_Premultiplied);
    const SnowArrowPoint points[] = {{-60.0, 0.0}, {0.0, 24.0}, {60.0, 0.0}};
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.element_id = SnowElementId{501, 7};
    filter.is_free_draw = 1;
    filter.arrow_points = points;
    filter.arrow_point_count = static_cast<std::uint32_t>(std::size(points));
    filter.stroke_width = 20.0;
    filter.opacity = 1.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    const SnowCanvasSceneItem item(filter);
    SceneDisplayInfo info{};
    info.surface_width = output.width();
    info.surface_height = output.height();
    info.camera_zoom = 1.0;
    snow_canvas_filter_render::RenderWorkspace workspace;
    snow_canvas_pen_mask::PenMaskAtlas penMaskAtlas;
    int cacheNamespace = 0;

    const auto render = [&]() {
        output.fill(Qt::transparent);
        QPainter painter(&output);
        snow_canvas_renderer::SceneRenderRequest request;
        request.painter = &painter;
        request.displayInfo = &info;
        request.sceneItems = &item;
        request.sceneItemCount = 1;
        request.exposedRegion = QRegion(output.rect());
        request.backgroundImage = &background;
        request.workspace = &workspace;
        request.cacheNamespace = &cacheNamespace;
        request.penMaskAtlas = &penMaskAtlas;
        snow_canvas_renderer::renderSceneItems(request);
        painter.end();
        return snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    };

    const auto cold = render();
    const auto warm = render();
    require(cold.penAtlasMisses > 0 && cold.penAtlasHits == 0,
            "the first Pen Filter render must populate the tiled mask atlas");
    require(warm.penAtlasHits > 0 && warm.penRasterizedTileCount == 0 &&
                warm.maskScanNanoseconds == 0,
            "an unchanged Pen Filter mask must bypass tile rasterization and sparse scanning");
    require(penMaskAtlas.retainedBytes() <= penMaskAtlas.byteBudget(),
            "the retained Pen Filter atlas must remain within its 16 MiB budget");
}

void penMaskRasterizersAndTailInvalidationStayDeterministic() {
    bool simdExecuted = false;
    const std::vector<std::vector<SnowArrowPoint>> paths{
        {{-70.0, 0.0}, {70.0, 0.0}},
        {{0.0, -70.0}, {0.0, 70.0}},
        {{-70.0, -70.0}, {0.0, 0.0}, {70.0, 70.0}},
        {{-70.0, 0.0}, {0.0, 50.0}, {12.0, -50.0}, {70.0, 0.0}},
        {{-70.0, 0.0}, {70.0, 0.0}, {-70.0, 20.0}, {70.0, 20.0}},
        {{0.0, 0.0}, {0.0, 0.0}},
    };
    SceneDisplayInfo info{};
    info.surface_width = 160.0;
    info.surface_height = 160.0;
    info.camera_zoom = 1.0;
    std::uint32_t id = 1;
    for (qreal dpr : {1.0, 1.25, 2.0}) {
        for (double width : {0.5, 18.0, 80.0}) {
            for (const auto& points : paths) {
                SnowSceneDisplayItem raw{};
                raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
                raw.element_id = SnowElementId{id++, 1};
                raw.is_free_draw = 1;
                raw.arrow_points = points.data();
                raw.arrow_point_count = static_cast<std::uint32_t>(points.size());
                raw.stroke_width = width;
                raw.opacity = 0.63;
                SnowCanvasSceneItem item(raw);
                snow_canvas_pen_mask::PenMaskAtlas scalarAtlas(0);
                snow_canvas_pen_mask::PenMaskAtlas simdAtlas(0);
                scalarAtlas.beginFrame(&scalarAtlas, info, dpr);
                simdAtlas.beginFrame(&simdAtlas, info, dpr);
                snow_canvas_filter_render::ExecutionOptions scalarOptions;
                scalarOptions.forceScalar = true;
                const int centerTile = static_cast<int>(std::floor(80.0 * dpr / 64.0));
                const auto scalar =
                    scalarAtlas.tile(item, centerTile, centerTile, info, dpr, scalarOptions);
                const auto simd = simdAtlas.tile(item, centerTile, centerTile, info, dpr);
                simdExecuted = simdExecuted || simdAtlas.takeDiagnostics().simdRasterExecutions > 0;
                require(scalar && simd && scalar->alpha == simd->alpha,
                        "scalar and selected SIMD Pen Filter tiles must have identical quantized "
                        "alpha");
                require(scalar->coveredPixelCount == simd->coveredPixelCount,
                        "scalar and selected SIMD Pen Filter tile metadata must match");
            }
        }
    }

    require(snow_canvas_filter_render::selectedSimdBackend() ==
                    snow_canvas_filter_render::SimdBackend::Scalar ||
                simdExecuted,
            "available SIMD pen rasterization must execute vector batches");

    const SnowArrowPoint longStroke[] = {{-100.0, 0.0}, {100.0, 0.0}};
    SnowSceneDisplayItem raw{};
    raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    raw.element_id = SnowElementId{900, 4};
    raw.is_free_draw = 1;
    raw.arrow_points = longStroke;
    raw.arrow_point_count = 2;
    raw.stroke_width = 18.0;
    raw.opacity = 1.0;
    SnowCanvasSceneItem item(raw);
    info.surface_width = 256.0;
    info.surface_height = 128.0;
    snow_canvas_pen_mask::PenMaskAtlas atlas;
    atlas.beginFrame(&atlas, info, 1.0);
    require(atlas.tile(item, 0, 1, info, 1.0) && atlas.tile(item, 3, 1, info, 1.0),
            "the atlas must rasterize both ends of a long stroke");
    (void)atlas.takeDiagnostics();
    AppliedPenFilterGeometryDelta delta;
    delta.elementId = raw.element_id;
    delta.oldChangedCanvasBounds = QRectF(40.0, -20.0, 70.0, 40.0);
    delta.newChangedCanvasBounds = delta.oldChangedCanvasBounds;
    atlas.invalidate(delta);
    require(atlas.tile(item, 0, 1, info, 1.0) && atlas.tile(item, 3, 1, info, 1.0),
            "the atlas must rerasterize an invalidated endpoint tile");
    const auto diagnostics = atlas.takeDiagnostics();
    require(diagnostics.hits >= 1 && diagnostics.misses >= 1,
            "changed-tail invalidation must preserve unaffected tile hits");
    atlas.removeElement(raw.element_id);
    require(atlas.entryCount() == 0 && atlas.retainedBytes() == 0,
            "deleting a Pen Filter must release all retained tiles");

    require(atlas.tile(item, 0, 1, info, 1.0) != nullptr,
            "the atlas must repopulate after element deletion");
    atlas.clear();
    require(atlas.entryCount() == 0 && atlas.retainedBytes() == 0,
            "clearing a Pen Filter atlas must release all retained tiles");
    info.camera_center_x = 0.375;
    info.camera_center_y = -0.625;
    info.camera_zoom = 1.4;
    atlas.beginFrame(&atlas, info, 1.25);
    require(atlas.entryCount() == 0,
            "fractional camera, zoom, or DPR changes must clear the atlas namespace");

    snow_canvas_pen_mask::PenMaskAtlas boundedAtlas(5000);
    info.camera_center_x = 0.0;
    info.camera_center_y = 0.0;
    info.camera_zoom = 1.0;
    boundedAtlas.beginFrame(&boundedAtlas, info, 1.0);
    for (int tileX = 0; tileX < 4; ++tileX) {
        (void)boundedAtlas.tile(item, tileX, 1, info, 1.0);
    }
    require(boundedAtlas.retainedBytes() <= boundedAtlas.byteBudget(),
            "Pen Filter tile LRU accounting must remain within its configured budget");
}

void sparseAndForcedDensePenFiltersMatch() {
    const QSize size(512, 512);
    QImage background(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < size.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(background.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            line[x] = qRgb((x * 11 + y * 3) & 255, (x * 5 + 19) & 255, (y * 7 + x * 2) & 255);
        }
    }
    const SnowArrowPoint points[] = {
        {-210.0, -210.0},
        {210.0, -210.0},
        {210.0, 210.0},
    };
    SceneDisplayInfo info{};
    info.surface_width = size.width();
    info.surface_height = size.height();
    info.camera_zoom = 1.0;

    for (std::uint32_t type : {0u, 1u, 2u, 3u, 4u, 6u}) {
        SnowSceneDisplayItem filter{};
        filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        filter.element_id = SnowElementId{100 + type, 1};
        filter.is_free_draw = 1;
        filter.arrow_points = points;
        filter.arrow_point_count = static_cast<std::uint32_t>(std::size(points));
        filter.stroke_width = 20.0;
        filter.opacity = 0.73;
        filter.filter = snow_filter_render_spec_resolve(type, 0.7);
        const SnowCanvasSceneItem item(filter);

        const auto render = [&](bool forceDense) {
            QImage output(size, QImage::Format_ARGB32_Premultiplied);
            output.fill(Qt::transparent);
            snow_canvas_filter_render::RenderWorkspace workspace;
            QPainter painter(&output);
            snow_canvas_renderer::SceneRenderRequest request;
            request.painter = &painter;
            request.displayInfo = &info;
            request.sceneItems = &item;
            request.sceneItemCount = 1;
            request.exposedRegion = QRegion(output.rect());
            request.backgroundImage = &background;
            request.workspace = &workspace;
            request.execution.forceDenseMask = forceDense;
            snow_canvas_renderer::renderSceneItems(request);
            painter.end();
            return std::pair{
                output,
                snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread(),
            };
        };

        const auto [sparse, sparseDiagnostics] = render(false);
        const auto [dense, denseDiagnostics] = render(true);
        require(sparse == dense,
                "adaptive sparse and forced-dense Pen Filter output must be pixel-identical");
        require(sparseDiagnostics.sparseDispatchCount == 1 &&
                    sparseDiagnostics.maskCoveredPixelCount <
                        sparseDiagnostics.maskBoundingPixelCount / 2,
                "a large low-coverage Pen Filter mask must select sparse dispatch");
        require(denseDiagnostics.denseDispatchCount == 1 &&
                    denseDiagnostics.sparseDispatchCount == 0,
                "the test-only dense override must bypass adaptive sparse dispatch");
    }
}

class FilteredBackdropRenderer final : public SnowCanvasCustomRenderer {
  public:
    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override {
        ++calls;
        painter.fillRect(context.viewportRect, QColor(255, 0, 0));
        painter.setOpacity(0.0);
    }

    int calls = 0;
};

void customBackdropIsRenderedOnceBelowFilters() {
    QImage image(QSize(80, 80), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 40.0;
    filter.height = 40.0;
    filter.filter = snow_filter_render_spec_resolve(3, 1.0);
    filter.opacity = 1.0;
    const SnowCanvasSceneItem item(filter);
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = image.width();
    displayInfo.surface_height = image.height();
    displayInfo.camera_zoom = 1.0;
    FilteredBackdropRenderer renderer;
    const SnowCanvasRenderContext context{
        image.rect(),
        QRegion(image.rect()),
        QTransform(),
        1.0,
    };

    QPainter painter(&image);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        &item,
        1,
        QRegion(image.rect()),
        nullptr,
        0,
        nullptr,
        &renderer,
        &context,
    });
    painter.end();

    require(renderer.calls == 1,
            "the before-canvas renderer must run exactly once for a filtered frame");
    require(image.pixelColor(40, 40) == QColor(0, 255, 255),
            "custom before-canvas output must participate in backdrop filtering");
}

void exportWithoutRuntimeStillRendersSources() {
    QImage source(QSize(16, 16), QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(40, 120, 200, 128));
    const QImage output = snow_canvas_export::renderToImage(
        nullptr, QRectF(0.0, 0.0, 16.0, 16.0), QSize(16, 16),
        {CanvasExportSource{source, QRectF(0.0, 0.0, 16.0, 16.0)}});

    const QColor pixel = output.pixelColor(8, 8);
    require(pixel.alpha() == 128 && std::abs(pixel.red() - 40) <= 1 &&
                std::abs(pixel.green() - 120) <= 1 && std::abs(pixel.blue() - 200) <= 1,
            "export sources must remain visible when no runtime scene is available");
}

void sourceOnlyExportMatchesDocumentSamplingOnWorkers() {
    QImage source(QSize(9, 7), QImage::Format_ARGB32_Premultiplied);
    source.setColorSpace(QColorSpace::SRgb);
    for (int y = 0; y < source.height(); ++y)
        for (int x = 0; x < source.width(); ++x)
            source.setPixelColor(x, y, (x + y) % 2 == 0 ? Qt::white : Qt::black);
    QImage overlay(QSize(3, 4), QImage::Format_ARGB32_Premultiplied);
    overlay.fill(QColor(240, 60, 30, 128));
    overlay.setPixelColor(1, 2, QColor(20, 160, 240, 192));
    const QList<CanvasExportSource> sources{
        {source, QRectF(-3.25, 2.5, 9, 7), QRectF(-2.25, 3.25, 6.5, 5)},
        {overlay, QRectF(3.125, 4.75, 1.5, 2), QRectF(3.375, 5, 1, 1.25)}};
    const QRectF frame(-1.75, 3.5, 7.25, 4.25);
    SnowCanvasRuntime runtime;
    for (const QSize size : {QSize(9, 6), QSize(29, 17), QSize(5, 3)}) {
        const auto expected = runtime.renderToImage(frame, size, sources);
        snow_canvas_export::resetDiagnosticsForCurrentThread();
        const auto actual = SnowCanvasRuntime::renderImageSourcesToImage(frame, size, sources);
        const auto diagnostics = snow_canvas_export::diagnosticsForCurrentThread();
        require(!actual.isNull() && actual == expected,
                "source-only export must retain document export sampling at fractional scales");
        require(actual.devicePixelRatio() == 1 && !actual.colorSpace().isValid(),
                "source-only exports must leave source color metadata to their caller");
        require(actual.pixelColor(size.width() - 1, size.height() / 2).alpha() == 0,
                "source coverage must clip projected pixels outside the retained layer");
        require(diagnostics.directSourceFastPathCount == 0 &&
                    diagnostics.fullCompositorPathCount == 0 &&
                    diagnostics.unsynchronizedFallbackCount == 0,
                "stateless source rendering must not count as a runtime export or fallback");
        auto worker = std::async(std::launch::async, [&] {
            return SnowCanvasRuntime::renderImageSourcesToImage(frame, size, sources);
        });
        require(worker.get() == expected,
                "source-only export must produce the same pixels without a worker runtime");
    }
    require(SnowCanvasRuntime::renderImageSourcesToImage({}, QSize(9, 6), sources).isNull() &&
                SnowCanvasRuntime::renderImageSourcesToImage(frame, {}, sources).isNull(),
            "source-only export must reject an empty projection");
}

void plainExportUsesDirectSourceFastPath() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    require(!runtime.hasDocumentContent(), "creation defaults must not count as document content");
    QImage source(QSize(23, 17), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(source.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            row[x] = qRgba((x * 11) & 0xff, (y * 17) & 0xff, ((x + y) * 7) & 0xff, 255);
        }
    }

    snow_canvas_export::resetDiagnosticsForCurrentThread();
    const QImage output =
        runtime.renderToImage(QRectF(0.0, 0.0, 23.0, 17.0), source.size(),
                              {CanvasExportSource{source, QRectF(0.0, 0.0, 23.0, 17.0)}});
    const auto directDiagnostics = snow_canvas_export::diagnosticsForCurrentThread();
    require(output == source, "plain export fast path changed source pixels");
    require(directDiagnostics.directSourceFastPathCount == 1 &&
                directDiagnostics.fullCompositorPathCount == 0 &&
                directDiagnostics.unsynchronizedFallbackCount == 0,
            "plain authoritative scene did not use the direct-source export path");

    SnowCanvasWatermarkConfig watermark = canvas.canvasWatermarkConfig();
    watermark.text = QStringLiteral("export-path-test");
    watermark.color = QColor(0, 0, 0, 255);
    watermark.opacity = 0.5;
    watermark.fontSize = 8;
    watermark.gap = 2;
    watermark.angle = 0;
    require(canvas.setCanvasWatermarkConfig(watermark),
            "failed to configure watermark for export path test");
    require(runtime.hasDocumentContent(), "watermark content must prevent the empty-document path");
    snow_canvas_export::resetDiagnosticsForCurrentThread();
    const QImage watermarked =
        runtime.renderToImage(QRectF(0.0, 0.0, 23.0, 17.0), source.size(),
                              {CanvasExportSource{source, QRectF(0.0, 0.0, 23.0, 17.0)}});
    const auto compositorDiagnostics = snow_canvas_export::diagnosticsForCurrentThread();
    require(!watermarked.isNull(), "effectful export produced a null image");
    require(compositorDiagnostics.directSourceFastPathCount == 1 &&
                compositorDiagnostics.fullCompositorPathCount == 0 &&
                compositorDiagnostics.unsynchronizedFallbackCount == 0,
            "watermark-only export did not retain the direct-source path");
    require(watermarked != output, "direct-source export omitted its watermark");
    require(runtime.clearDocumentPreservingViewports() && !runtime.hasDocumentContent(),
            "cleared watermark styles and retained history must not count as document content");
}

void nativeFilteredExportPreservesTranslucentBackdrop() {
    SnowCanvasRuntime runtime;
    require(
        !runtime
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[8,4,30,20],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
             .isEmpty(),
        "the native export fixture includes a blur");
    QImage source(48, 32, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::transparent);
    {
        QPainter painter(&source);
        painter.fillRect(QRect(12, 8, 12, 16), QColor(40, 135, 220, 128));
    }
    const QRectF frame(source.rect());
    const QList<CanvasExportSource> sources{{source, frame}};
    const auto backdrop =
        SnowCanvasRuntime::renderImageSourcesToImage(frame, source.size(), sources);
    const auto expected = runtime.renderToImage(frame, source.size(), sources, backdrop);
    const auto actual = runtime.renderToImage(frame, source.size(), sources);
    require(!actual.isNull() && actual != source && actual == expected,
            "a native filtered export with a shared backdrop preserves projection and alpha");
}

void scaledFilteredExportMatchesPreparedBackdrop() {
    SnowCanvasRuntime runtime;
    require(
        !runtime
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[8,4,30,20],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
             .isEmpty(),
        "the scaled export fixture includes a blur");
    const auto check = [&](const QRectF& frame, const QList<CanvasExportSource>& sources,
                           const QSize& outputSize) {
        const auto prepared =
            SnowCanvasRuntime::renderImageSourcesToImage(frame, outputSize, sources);
        const auto expected = runtime.renderToImage(frame, outputSize, sources, prepared);
        const auto actual = runtime.renderToImage(frame, outputSize, sources);
        require(!actual.isNull() && actual == expected && actual.devicePixelRatio() == 1,
                "scaled filter replay must preserve the prepared backdrop's sample phase");
    };

    const QRectF frame(0.25, -0.5, 60, 40);
    QImage source(QSize(60, 40), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y)
        for (int x = 0; x < source.width(); ++x)
            source.setPixelColor(x, y, QColor(x * 4, y * 6, (x * y) % 256, (x + y * 9) % 256));
    QImage overlay = source.copy(0, 0, 32, 24);
    overlay.setDevicePixelRatio(2.0);
    for (const QSize size : {QSize(75, 50), QSize(90, 60), QSize(120, 80)}) {
        check(frame, {{source, frame}}, size);
        check(
            frame,
            {{source, frame}, {overlay, QRectF(15.75, 5.5, 30, 20), QRectF(21.5, 6.75, 21.25, 15)}},
            size);
    }

    // These scale factors round the projected extent to opposite sides of an integer.
    const QRectF smallFrame(0.25, -0.5, 25, 25);
    const QImage smallSource = source.copy(0, 0, 7, 10);
    for (const int side : {28, 29})
        check(smallFrame, {{smallSource, smallFrame}}, QSize(side, side));
}

void mappedScaledFilteredExportPreservesTransparentGaps() {
    SnowCanvasRuntime runtime;
    require(
        !runtime
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[0,0,320,256],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
             .isEmpty(),
        "the mapped export fixture must filter the full frame");

    QImage source(320, 256, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(40, 135, 220, 128));
    const QRectF frame(source.rect());
    const QList<CanvasExportSource> sources{{source, frame, QRectF(0, 0, 160, 256)}};
    const QSize outputSize(640, 512);
    const auto prepared = SnowCanvasRuntime::renderImageSourcesToImage(frame, outputSize, sources);
    require(!prepared.isNull(), "the mapped export fixture must prepare a backdrop");
    const auto expected = runtime.renderToImage(frame, outputSize, sources, prepared);
    const auto actual = runtime.renderToImage(frame, outputSize, sources);
    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(diagnostics.peakWorkingPixelCount * sizeof(QRgb) >=
                snow::memory::kMappedPixelBufferMinimum,
            "scaled source replay must exercise a mapped compositor scratch raster");
    require(!actual.isNull() && actual != prepared && actual == expected,
            "scaled source replay on mapped scratch must match the prepared filtered backdrop");
    require(actual.pixel(480, 256) == 0,
            "mapped scratch must preserve transparency outside the replayed source coverage");
}

void annotatedExportUsesDirectSourceFastPath() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(200, 120);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(100, 60, 1), "configure annotation export viewport");
    require(runtime.setQuickSelectionDisabledTools({SnowCanvasTool::Shape}),
            "disable annotation fixture quick selection");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate annotation fixture tool");
    for (const auto& [type, position, button, buttons] :
         {std::tuple{QEvent::MouseButtonPress, QPointF(60, 30), Qt::LeftButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseMove, QPointF(140, 90), Qt::NoButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseButtonRelease, QPointF(140, 90), Qt::LeftButton,
                     Qt::MouseButtons(Qt::NoButton)}}) {
        QMouseEvent event(type, position, position, position, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &event);
    }
    QImage source(200, 120, QImage::Format_ARGB32_Premultiplied);
    require(runtime.hasDocumentContent(), "an annotation must count as document content");
    source.fill(QColor(40, 120, 200, 128));
    const QList<CanvasExportSource> sources{{source, QRectF(0, 0, 200, 120)}};
    snow_canvas_export::resetDiagnosticsForCurrentThread();
    const QImage wide = runtime.renderToImage(QRectF(0, 0, 200, 120), source.size(), sources);
    const QImage crop = runtime.renderToImage(QRectF(40, 20, 120, 80), QSize(120, 80), sources);
    const auto diagnostics = snow_canvas_export::diagnosticsForCurrentThread();
    require(wide != source, "direct annotation export omitted the shape");
    require(crop == wide.copy(40, 20, 120, 80),
            "direct annotation crop changed source or shape pixels");
    require(diagnostics.directSourceFastPathCount == 2 && diagnostics.fullCompositorPathCount == 0,
            "ordinary annotation export allocated a compositor background");
}

void scalarAvx2AndThreadingProduceIdenticalPixels() {
#if defined(Q_PROCESSOR_ARM_64)
    require(snow_canvas_filter_render::selectedSimdBackend() ==
                snow_canvas_filter_render::SimdBackend::Neon,
            "ARM64 must select NEON filter kernels");
#endif
    std::mt19937 generator(0x5a17u);
    for (const QSize size : {QSize(1, 1), QSize(17, 9), QSize(257, 193), QSize(641, 411)}) {
        QImage source(size, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < source.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(source.scanLine(y));
            for (int x = 0; x < source.width(); ++x) {
                const int alpha = static_cast<int>(generator() & 255u);
                line[x] = qRgba(
                    static_cast<int>(generator() % static_cast<unsigned int>(alpha + 1)),
                    static_cast<int>(generator() % static_cast<unsigned int>(alpha + 1)),
                    static_cast<int>(generator() % static_cast<unsigned int>(alpha + 1)), alpha);
            }
        }
        for (std::uint32_t type : {0u, 1u, 2u, 3u, 4u, 6u}) {
            QImage scalar = source;
            QImage optimized = source;
            snow_canvas_filter_render::Parameters parameters;
            parameters.type = type;
            parameters.logicalBlockSize = 7.0;
            parameters.logicalSigma = 18.5;
            parameters.logicalSamplingRadius = type == 0 ? 7.0 : type == 4 ? 1.0 : 56.5;
            snow_canvas_filter_render::apply(
                scalar, parameters, nullptr,
                snow_canvas_filter_render::ExecutionOptions{true, true});
            snow_canvas_filter_render::RenderWorkspace selectedWorkspace(0);
            snow_canvas_filter_render::apply(
                optimized, parameters, &selectedWorkspace,
                snow_canvas_filter_render::ExecutionOptions{false, false});
            if (size.width() >= 8 && (type == 2 || type == 3 || type == 6) &&
                snow_canvas_filter_render::selectedSimdBackend() !=
                    snow_canvas_filter_render::SimdBackend::Scalar) {
                require(selectedWorkspace.diagnostics().backend ==
                            snow_canvas_filter_render::selectedSimdBackend(),
                        "selected color SIMD kernels must execute rather than fall back");
            }
            if (scalar != optimized) {
                std::cerr << "backend mismatch type=" << type << " size=" << size.width() << 'x'
                          << size.height() << '\n';
                for (int y = 0; y < size.height(); ++y) {
                    for (int x = 0; x < size.width(); ++x) {
                        if (scalar.pixel(x, y) != optimized.pixel(x, y)) {
                            std::cerr << "first mismatch at " << x << ',' << y
                                      << " scalar=" << scalar.pixel(x, y)
                                      << " optimized=" << optimized.pixel(x, y) << '\n';
                            y = size.height();
                            break;
                        }
                    }
                }
                require(false,
                        "scalar/SIMD and single/pool execution must produce identical pixels");
            }
            for (int y = 0; y < optimized.height(); ++y) {
                const auto* line = reinterpret_cast<const QRgb*>(optimized.constScanLine(y));
                for (int x = 0; x < optimized.width(); ++x) {
                    require(qRed(line[x]) <= qAlpha(line[x]) &&
                                qGreen(line[x]) <= qAlpha(line[x]) &&
                                qBlue(line[x]) <= qAlpha(line[x]),
                            "every filter backend must preserve premultiplied alpha");
                }
            }
        }
        snow_canvas_filter_render::Parameters fineBlur;
        fineBlur.type = 1;
        fineBlur.logicalSigma = 1.4;
        QImage scalar = source;
        QImage optimized = source;
        snow_canvas_filter_render::apply(scalar, fineBlur, nullptr,
                                         snow_canvas_filter_render::ExecutionOptions{true, true});
        snow_canvas_filter_render::apply(optimized, fineBlur);
        require(scalar == optimized,
                "full-resolution Gaussian must match the scalar box passes at raster edges");
    }
}

void maskedKernelsMatchAcrossBackendsAndRespectBlurMemoryBound() {
    const QSize size(641, 411);
    QImage source(size, QImage::Format_ARGB32_Premultiplied);
    QImage destination(size, QImage::Format_ARGB32_Premultiplied);
    QImage mask(size, QImage::Format_Alpha8);
    std::mt19937 generator(0x51a7u);
    for (int y = 0; y < size.height(); ++y) {
        auto* sourceLine = reinterpret_cast<QRgb*>(source.scanLine(y));
        auto* destinationLine = reinterpret_cast<QRgb*>(destination.scanLine(y));
        auto* maskLine = mask.scanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            const int sourceAlpha = static_cast<int>(generator() & 0xffu);
            const int destinationAlpha = static_cast<int>(generator() & 0xffu);
            sourceLine[x] =
                qRgba(static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      static_cast<int>(generator() % static_cast<unsigned int>(sourceAlpha + 1)),
                      sourceAlpha);
            destinationLine[x] = qRgba(
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                static_cast<int>(generator() % static_cast<unsigned int>(destinationAlpha + 1)),
                destinationAlpha);
            maskLine[x] = static_cast<uchar>(generator() & 0xffu);
        }
    }
    const QRect affected(3, 2, size.width() - 8, size.height() - 7);
    const QImage croppedMask = mask.copy(affected);
    for (std::uint32_t type : {0u, 2u, 3u, 4u, 6u}) {
        for (double strength : {0.0, 0.2, 0.5, 0.63, 1.0}) {
            snow_canvas_filter_render::Parameters parameters;
            parameters.type = type;
            parameters.strength = strength;
            parameters.logicalBlockSize = 7.0;
            parameters.gridOriginInImage = QPointF(3.0, -2.0);
            QImage scalar = destination;
            QImage optimized = destination;
            require(snow_canvas_filter_render::applyMasked(
                        source, scalar, mask, affected, parameters, nullptr,
                        snow_canvas_filter_render::ExecutionOptions{true, true}),
                    "the scalar masked effect kernel must accept detached premultiplied buffers");
            require(snow_canvas_filter_render::applyMasked(
                        source, optimized, croppedMask, affected.topLeft(), affected, parameters,
                        nullptr, snow_canvas_filter_render::ExecutionOptions{false, false}),
                    "the selected masked effect kernel must accept cropped mask origins");
            require(scalar == optimized,
                    "masked scalar and selected effect kernels must produce identical pixels");
        }
    }

    snow_canvas_filter_render::Parameters blur;
    blur.type = 1;
    blur.logicalSigma = 18.5;
    blur.logicalSamplingRadius = 56.5;
    const QRect blurMask(170, 110, 300, 190);
    QImage opaqueMask(size, QImage::Format_Alpha8);
    opaqueMask.fill(0);
    for (int y = blurMask.top(); y <= blurMask.bottom(); ++y) {
        std::fill(opaqueMask.scanLine(y) + blurMask.left(),
                  opaqueMask.scanLine(y) + blurMask.right() + 1, static_cast<uchar>(255));
    }
    QImage scalarBlur = destination;
    QImage pooledBlur = destination;
    snow_canvas_filter_render::RenderWorkspace scalarWorkspace(0);
    snow_canvas_filter_render::RenderWorkspace pooledWorkspace(0);
    require(snow_canvas_filter_render::applyMasked(
                source, scalarBlur, opaqueMask, blurMask, blur, &scalarWorkspace,
                snow_canvas_filter_render::ExecutionOptions{true, true}),
            "masked Gaussian rendering must use direct region downsampling");
    require(snow_canvas_filter_render::applyMasked(
                source, pooledBlur, opaqueMask, blurMask, blur, &pooledWorkspace,
                snow_canvas_filter_render::ExecutionOptions{false, false}),
            "pooled masked Gaussian rendering must use direct region downsampling");
    require(scalarBlur == pooledBlur,
            "masked single-thread and pooled Gaussian rendering must be deterministic");
    require(pooledBlur.pixel(0, 0) == destination.pixel(0, 0),
            "masked Gaussian rendering must not write outside the alpha mask");
    const int support = snow_canvas_filter_render::samplingRadiusPixels(blur);
    const QRect sampled =
        blurMask.adjusted(-support, -support, support, support).intersected(source.rect());
    const int factor = pooledWorkspace.diagnostics().adaptiveBlurFactor;
    const QSize reduced((sampled.width() + factor - 1) / factor,
                        (sampled.height() + factor - 1) / factor);
    const std::size_t twoReducedBuffers = static_cast<std::size_t>(reduced.width()) *
                                          static_cast<std::size_t>(reduced.height()) *
                                          sizeof(QRgb) * 2u;
    require(pooledWorkspace.diagnostics().allocatedBytes <= twoReducedBuffers,
            "masked Gaussian transient ARGB memory must not exceed two reduced buffers");
    for (int y = blurMask.top(); y <= blurMask.bottom(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(pooledBlur.constScanLine(y));
        for (int x = blurMask.left(); x <= blurMask.right(); ++x) {
            require(qRed(line[x]) <= qAlpha(line[x]) && qGreen(line[x]) <= qAlpha(line[x]) &&
                        qBlue(line[x]) <= qAlpha(line[x]),
                    "masked Gaussian upsampling must preserve premultiplied alpha");
        }
    }
}

class PatternBackdropRenderer final : public SnowCanvasCustomRenderer {
  public:
    explicit PatternBackdropRenderer(const QImage& image) : m_image(image) {}

    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override {
        painter.drawImage(QRectF(context.viewportRect), m_image);
    }

  private:
    const QImage& m_image;
};

void movedFiltersMatchAFullRenderAfterDirtyRectangleUpdate() {
    const QSize logicalSize(257, 173);
    for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
        const QSize physicalSize(qCeil(logicalSize.width() * dpr),
                                 qCeil(logicalSize.height() * dpr));
        QImage background(physicalSize, QImage::Format_ARGB32_Premultiplied);
        background.setDevicePixelRatio(dpr);
        for (int y = 0; y < physicalSize.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(background.scanLine(y));
            for (int x = 0; x < physicalSize.width(); ++x) {
                line[x] = qRgb((x * 29 + y * 3) & 0xff, (x * 5 + y * 47) & 0xff,
                               (x * 17 + y * 11) & 0xff);
            }
        }
        SceneDisplayInfo displayInfo{};
        displayInfo.surface_width = logicalSize.width();
        displayInfo.surface_height = logicalSize.height();
        displayInfo.camera_zoom = 1.0;
        PatternBackdropRenderer backdropRenderer(background);

        const auto render = [&](QImage& output, const SnowCanvasSceneItem& item,
                                const QRegion& exposed, bool customBackground) {
            QPainter painter(&output);
            painter.setClipRegion(exposed);
            SnowCanvasRenderContext context{QRect(QPoint(), logicalSize), exposed, QTransform(),
                                            dpr};
            snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
                &painter, &displayInfo, &item, 1, exposed, nullptr, 0,
                customBackground ? nullptr : &background,
                customBackground ? &backdropRenderer : nullptr,
                customBackground ? &context : nullptr});
            painter.end();
        };

        for (bool customBackground : {false, true}) {
            for (std::uint32_t type : {0u, 1u}) {
                SnowSceneDisplayItem filter{};
                filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
                filter.center_x = -38.0;
                filter.center_y = -21.0;
                filter.width = 91.0;
                filter.height = 67.0;
                filter.filter = snow_filter_render_spec_resolve(type, 0.75);
                filter.opacity = 1.0;
                const SnowCanvasSceneItem oldItem(filter);

                QImage dirtyResult(physicalSize, QImage::Format_ARGB32_Premultiplied);
                dirtyResult.setDevicePixelRatio(dpr);
                dirtyResult.fill(Qt::transparent);
                render(dirtyResult, oldItem, QRegion(QRect(QPoint(), logicalSize)),
                       customBackground);

                const auto oldBounds = snow_canvas_render_geometry::alignedRectForBounds(
                    snow_canvas_render_geometry::sceneItemBounds(displayInfo, oldItem));
                filter.center_x += 73.0;
                filter.center_y += 19.0;
                const SnowCanvasSceneItem movedItem(filter);
                const auto newBounds = snow_canvas_render_geometry::alignedRectForBounds(
                    snow_canvas_render_geometry::sceneItemBounds(displayInfo, movedItem));
                const QRegion dirty = QRegion(oldBounds) + QRegion(newBounds);
                render(dirtyResult, movedItem, dirty, customBackground);

                QImage fullResult(physicalSize, QImage::Format_ARGB32_Premultiplied);
                fullResult.setDevicePixelRatio(dpr);
                fullResult.fill(Qt::transparent);
                render(fullResult, movedItem, QRegion(QRect(QPoint(), logicalSize)),
                       customBackground);
                require(dirtyResult == fullResult,
                        type == 0
                            ? "moving a mosaic must make dirty repaint match a full render"
                            : "moving a Gaussian blur must make dirty repaint match a full render");
            }
        }
    }
}

void croppedCoverageWorkspaceAndFailurePathsStayValid() {
    const QSize size(257, 129);
    QImage source(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(source.scanLine(y));
        for (int x = 0; x < source.width(); ++x) {
            const int alpha = 80 + ((x * 9 + y * 5) % 176);
            line[x] = qRgba((x * 3) % (alpha + 1), (y * 7) % (alpha + 1), (x + y * 2) % (alpha + 1),
                            alpha);
        }
    }
    const QRect coverage(71, 37, 91, 53);
    QImage fullMask(size, QImage::Format_Alpha8);
    fullMask.fill(0);
    QImage croppedMask(coverage.size(), QImage::Format_Alpha8);
    for (int y = 0; y < coverage.height(); ++y) {
        for (int x = 0; x < coverage.width(); ++x) {
            const uchar alpha = static_cast<uchar>((x * 11 + y * 17) & 255);
            fullMask.scanLine(coverage.top() + y)[coverage.left() + x] = alpha;
            croppedMask.scanLine(y)[x] = alpha;
        }
    }
    snow_canvas_filter_render::Parameters blur;
    blur.type = 1;
    blur.logicalSigma = 9.0;
    QImage fullResult = source;
    QImage croppedResult = source;
    require(snow_canvas_filter_render::applyMasked(source, fullResult, fullMask, coverage, blur),
            "the full-mask overload must render identically to the cropped-mask path");
    require(snow_canvas_filter_render::applyMasked(source, croppedResult, croppedMask,
                                                   coverage.topLeft(), coverage, blur),
            "cropped masks with an independent physical origin must render");
    require(fullResult == croppedResult,
            "cropped and full-size alpha masks must produce identical output");

    QImage opaqueMask(coverage.size(), QImage::Format_Alpha8);
    opaqueMask.fill(255);
    QImage maskedOpaque = source;
    QImage directOpaque = source;
    require(snow_canvas_filter_render::applyMasked(source, maskedOpaque, opaqueMask,
                                                   coverage.topLeft(), coverage, blur),
            "an opaque cropped mask must render");
    require(snow_canvas_filter_render::applyRect(source, directOpaque, coverage, 1.0, blur),
            "opaque rectangular coverage must use the mask-free path");
    require(maskedOpaque == directOpaque,
            "mask-free opaque reconstruction must match an opaque Alpha8 mask");

    QImage partialMask(coverage.size(), QImage::Format_Alpha8);
    partialMask.fill(117);
    QImage maskedPartial = source;
    QImage directPartial = source;
    require(snow_canvas_filter_render::applyMasked(source, maskedPartial, partialMask,
                                                   coverage.topLeft(), coverage, blur) &&
                snow_canvas_filter_render::applyRect(source, directPartial, coverage, 117.0 / 255.0,
                                                     blur),
            "constant-opacity rectangular coverage must render without a mask");
    require(maskedPartial == directPartial,
            "constant-opacity reconstruction must match a constant Alpha8 mask");

    const QRect secondCoverage(9, 7, 31, 23);
    QImage regionMask(size, QImage::Format_Alpha8);
    regionMask.fill(0);
    for (const QRect& rect : QRegion(coverage) + QRegion(secondCoverage)) {
        for (int y = rect.top(); y <= rect.bottom(); ++y) {
            std::fill(regionMask.scanLine(y) + rect.left(),
                      regionMask.scanLine(y) + rect.right() + 1, static_cast<uchar>(255));
        }
    }
    QImage maskedRegion = source;
    QImage directRegion = source;
    const QRegion region = QRegion(coverage) + QRegion(secondCoverage);
    require(snow_canvas_filter_render::applyMasked(source, maskedRegion, regionMask,
                                                   region.boundingRect(), blur) &&
                snow_canvas_filter_render::applyRegion(source, directRegion, region, blur),
            "disjoint opaque rectangles must share one mask-free filtered source");
    require(maskedRegion == directRegion,
            "opaque-region reconstruction must match its Alpha8 union mask");

    for (std::uint32_t type : {0u, 2u, 3u, 4u, 6u}) {
        snow_canvas_filter_render::Parameters color;
        color.type = type;
        color.strength = 0.5;
        color.logicalBlockSize = 7.0;
        QImage maskedColor = source;
        QImage directColor = source;
        require(snow_canvas_filter_render::applyMasked(
                    source, maskedColor, partialMask, coverage.topLeft(), coverage, color, nullptr,
                    snow_canvas_filter_render::ExecutionOptions{true, true}) &&
                    snow_canvas_filter_render::applyRect(source, directColor, coverage,
                                                         117.0 / 255.0, color),
                "constant-opacity color coverage must render without a mask");
        require(maskedColor == directColor,
                "direct color coverage must match the exact scalar Alpha8 reference");

        if (type == 0)
            continue;
        color.strength = 1.0;
        maskedColor = source;
        directColor = source;
        require(snow_canvas_filter_render::applyMasked(
                    source, maskedColor, regionMask, region.boundingRect(), color, nullptr,
                    snow_canvas_filter_render::ExecutionOptions{true, true}) &&
                    snow_canvas_filter_render::applyRegion(source, directColor, region, color),
                "opaque color regions must render without a mask");
        require(maskedColor == directColor,
                "direct color regions must match the exact scalar Alpha8 reference");
    }

    snow_canvas_filter_render::RenderWorkspace workspace;
    QImage cold = source;
    snow_canvas_filter_render::apply(cold, blur, &workspace);
    require(workspace.diagnostics().allocatedBytes > 0,
            "a cold Gaussian workspace must report its allocations");
    workspace.finishFrame();
    require(workspace.retainedBytes() <= 128u * 1024u * 1024u,
            "the Gaussian image pool must respect the 128 MiB canvas limit");
    workspace.resetDiagnostics();
    QImage warm = source;
    snow_canvas_filter_render::apply(warm, blur, &workspace);
    require(workspace.diagnostics().allocatedBytes == 0,
            "a stable Gaussian frame must allocate zero workspace bytes");
    require(warm == cold, "pooled workspace reuse must not change pixels");
    if (snow_canvas_filter_render::selectedSimdBackend() !=
        snow_canvas_filter_render::SimdBackend::Scalar) {
        const auto& diagnostics = workspace.diagnostics();
        require(diagnostics.backend == snow_canvas_filter_render::selectedSimdBackend() &&
                    diagnostics.gaussianAvx2Executions + diagnostics.gaussianNeonExecutions > 0,
                "Gaussian may report SIMD only after a vectorized Gaussian stage executes");
        require(diagnostics.gaussianDownsampleAvx2Executions +
                            diagnostics.gaussianDownsampleNeonExecutions >
                        0 &&
                    diagnostics.gaussianReconstructionAvx2Executions +
                            diagnostics.gaussianReconstructionNeonExecutions >
                        0,
                "Gaussian diagnostics must report downsample and reconstruction SIMD separately");
    }
    workspace.finishFrame();

    snow_canvas_filter_render::RenderWorkspace failingWorkspace;
    failingWorkspace.setAllocationFailureForTests(true);
    QImage preserved = source;
    require(!snow_canvas_filter_render::applyMasked(source, preserved, opaqueMask,
                                                    coverage.topLeft(), coverage, blur,
                                                    &failingWorkspace),
            "workspace allocation failure must be a recoverable masked dispatch failure");
    require(preserved == source,
            "allocation failure must preserve the unfiltered destination scene");
}

void renderWorkspaceClearReleasesCanvasScratch() {
    snow_canvas_filter_render::RenderWorkspace workspace;
    (void)workspace.argbScratchA(QSize(320, 240));
    (void)workspace.mosaicSampleScratch(4096);
    workspace.finishFrame();
    require(workspace.retainedBytes() > 0,
            "a populated render workspace must retain scratch memory before clearing");

    workspace.clear();
    require(workspace.retainedBytes() == 0,
            "clearing a render workspace must release all retained scratch memory");

    workspace.resetDiagnostics();
    (void)workspace.argbScratchA(QSize(320, 240));
    require(workspace.diagnostics().allocatedBytes > 0,
            "rendering after a workspace clear must allocate cold scratch storage");
}

void stableRendererFramesReuseOpaqueGaussianWorkspace() {
    const QSize size(320, 200);
    QImage background = QImage(size, QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(30, 80, 140));
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.width = 220.0;
    filter.height = 120.0;
    filter.filter = snow_filter_render_spec_resolve(1, 0.7);
    filter.opacity = 1.0;
    const SnowCanvasSceneItem item(filter);
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = size.width();
    displayInfo.surface_height = size.height();
    displayInfo.camera_zoom = 1.0;
    const QRegion exposed(size.width() / 2 - 80, size.height() / 2 - 50, 160, 100);
    snow_canvas_filter_render::RenderWorkspace workspace;
    const auto paint = [&] {
        QImage output(size, QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        snow_canvas_renderer::FilterRenderDiagnostics diagnostics;
        QPainter painter(&output);
        snow_canvas_renderer::renderSceneItems(
            snow_canvas_renderer::SceneRenderRequest{&painter,
                                                     &displayInfo,
                                                     &item,
                                                     1,
                                                     exposed,
                                                     nullptr,
                                                     0,
                                                     &background,
                                                     nullptr,
                                                     nullptr,
                                                     nullptr,
                                                     &workspace,
                                                     {},
                                                     &diagnostics});
        painter.end();
        return diagnostics;
    };
    const auto cold = paint();
    require(cold.allocatedBytes > 0,
            "a cold renderer frame must report pooled scene and Gaussian allocations");
    const auto warm = paint();
    require(warm.allocatedBytes == 0,
            "a stable renderer frame must allocate zero filter workspace bytes");
    require(warm.opaqueRectDispatchCount == 1 && warm.maskPixelCount == 0,
            "an opaque axis-aligned Gaussian must reconstruct without an Alpha8 mask");
    require(warm.retainedWorkspaceBytes <= 128u * 1024u * 1024u,
            "renderer workspace retention must remain under the per-canvas cap");
}

void mosaicReplayRendersEveryFreeDrawChunk() {
    const QSize size(180, 120);
    QImage background(size, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);

    constexpr int commandCount = 130;
    std::vector<SnowArrowPoint> points(commandCount);
    std::vector<SnowArrowPathCommand> commands(commandCount);
    for (int index = 0; index < commandCount; ++index) {
        points[static_cast<std::size_t>(index)] = SnowArrowPoint{
            -70.0 + 140.0 * index / (commandCount - 1),
            0.0,
        };
        commands[static_cast<std::size_t>(index)].kind =
            index == 0 ? SNOW_ARROW_PATH_COMMAND_MOVE_TO : SNOW_ARROW_PATH_COMMAND_LINE_TO;
        commands[static_cast<std::size_t>(index)].point = points[static_cast<std::size_t>(index)];
    }

    SnowSceneDisplayItem freeDraw{};
    freeDraw.kind = SNOW_SCENE_DISPLAY_ITEM_ARROW;
    freeDraw.stroke = SnowColorRgba8{0, 0, 0, 255};
    freeDraw.stroke_width = 6.0;
    freeDraw.arrow_points = points.data();
    freeDraw.arrow_point_count = commandCount;
    freeDraw.arrow_path_commands = commands.data();
    freeDraw.arrow_path_command_count = commandCount;
    freeDraw.arrow_type = SNOW_ARROW_TYPE_STRAIGHT;
    freeDraw.arrow_stroke_style = SNOW_STROKE_STYLE_SOLID;
    freeDraw.is_free_draw = 1;
    freeDraw.opacity = 1.0;

    SnowSceneDisplayItem mosaic{};
    mosaic.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    mosaic.width = size.width();
    mosaic.height = size.height();
    mosaic.filter = snow_filter_render_spec_resolve(0, 0.75);
    mosaic.opacity = 1.0;

    const SnowCanvasSceneItem filteredItems[] = {
        SnowCanvasSceneItem(mosaic),
        SnowCanvasSceneItem(freeDraw),
    };
    SceneDisplayInfo displayInfo{};
    displayInfo.surface_width = size.width();
    displayInfo.surface_height = size.height();
    displayInfo.camera_zoom = 1.0;
    const QRegion exposed(QRect(QPoint(), size));
    QImage filtered(size, QImage::Format_ARGB32_Premultiplied);
    filtered.fill(Qt::transparent);
    QPainter painter(&filtered);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRegion(exposed);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &displayInfo,
        filteredItems,
        2,
        exposed,
        nullptr,
        0,
        &background,
    });
    painter.end();

    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(diagnostics.usedFilterPath,
            "the free-draw regression must exercise the filter compositor");
    for (int x : {30, 80, 120, 150, 159}) {
        require(filtered.pixelColor(x, 60) == Qt::black,
                "mosaic replay must render every chunk of a long free-draw path");
    }
}

void rectangleFilterOutlineIsVisibleOnlyDuringEditing() {
    class Backdrop final : public SnowCanvasCustomRenderer {
      public:
        explicit Backdrop(const QColor& color) : m_color(color) {}

        void renderBeforeCanvas(QPainter& painter,
                                const SnowCanvasRenderContext& context) override {
            painter.fillRect(context.viewportRect, m_color);
        }

      private:
        QColor m_color;
    };

    const QColor gray(0x8c, 0x8c, 0x8c);
    // Center the one-pixel stroke on pixel centers for exact color checks.
    const QPointF start(48.5, 40.5);
    const QPointF end(104.5, 80.5);
    for (const QColor& background : {QColor(Qt::white), QColor(32, 32, 32)}) {
        Backdrop backdrop(background);
        SnowCanvasRuntime runtime;
        SnowCanvasWidget canvas(runtime);
        canvas.resize(160, 120);
        canvas.show();
        QApplication::processEvents();
        canvas.setCustomRenderer(&backdrop);
        require(runtime.setAutomaticallySelectNewlyCreatedElements(true) &&
                    runtime.setAutomaticSelectionExcludedTools({}) &&
                    canvas.setViewportCamera(80, 60, 1) &&
                    canvas.setCanvasTool(SnowCanvasTool::RectangleFilter) &&
                    canvas.setCanvasFilterStyle({SnowCanvasFilterType::GaussianBlur, 0.5, 1, 8},
                                                SnowCanvasFilterStylePropertyType |
                                                    SnowCanvasFilterStylePropertyStrength),
                "configure the rectangle filter outline fixture");

        const auto mouse = [&](QEvent::Type type, const QPointF& position, Qt::MouseButton button,
                               Qt::MouseButtons buttons) {
            QMouseEvent event(type, position, position, position, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(&canvas, &event);
        };
        const auto render = [&] {
            QImage image(canvas.size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            canvas.render(&painter);
            painter.end();
            return image;
        };
        const auto startDraft = [&] {
            mouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
            mouse(QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        };
        const auto release = [&] {
            mouse(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
        };
        const auto requireOutline = [&](const char* message) {
            const QImage image = render();
            require(image.pixelColor(48, 60) == gray && image.pixelColor(104, 60) == gray &&
                        image.pixelColor(76, 40) == gray && image.pixelColor(76, 80) == gray &&
                        image.pixelColor(47, 60) == background &&
                        image.pixelColor(49, 60) == background &&
                        image.pixelColor(76, 60) == background,
                    message);
        };

        const QImage baseline = render();
        startDraft();
        requireOutline("the draft must outline all four edges on a uniform background");
        mouse(QEvent::MouseMove, QPointF(112.5, 88.5), Qt::NoButton, Qt::LeftButton);
        const QImage expanded = render();
        require(expanded.pixelColor(112, 60) == gray && expanded.pixelColor(104, 60) == background,
                "resizing the draft must move the outline off the old edge");
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &escape);
        release();
        require(render() == baseline, "cancelling a filter draft must remove its outline");

        startDraft();
        release();
        requireOutline("the committed selection must keep the outline");
        require(canvas.renderContentToImage(canvas.size()).pixelColor(48, 60) == background,
                "a content snapshot must omit the selection outline");
        QImage base(canvas.size(), QImage::Format_ARGB32_Premultiplied);
        base.fill(background);
        const QRectF exportBounds(canvas.rect());
        const QImage exported =
            runtime.renderToImage(exportBounds, base.size(), {{base, exportBounds}});
        require(exported.pixelColor(48, 60) == background,
                "an export must omit the selection outline");

        require(canvas.setCanvasTool(SnowCanvasTool::Select) && canvas.resetEditingState(),
                "clear the committed selection");
        require(render() == baseline, "deselecting the filter must remove the outline");
        mouse(QEvent::MouseButtonPress, {76, 60}, Qt::LeftButton, Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease, {76, 60}, Qt::LeftButton, Qt::NoButton);
        requireOutline("reselecting an existing rectangle filter must restore the outline");

        require(canvas.undo() && canvas.resetEditingState() &&
                    canvas.setCanvasTool(SnowCanvasTool::RectangleFilter) &&
                    canvas.setCanvasFilterStyle({SnowCanvasFilterType::SmartErase, 0.5, 1, 8},
                                                SnowCanvasFilterStylePropertyType),
                "configure rectangle Smart Erase on the same backdrop");
        const auto requireSmartEraseBoundary = [&](const char* message) {
            const QImage image = render();
            const std::array edges{QPoint(48, 60), QPoint(104, 60), QPoint(76, 40), QPoint(76, 80)};
            for (const QPoint& edge : edges) {
                const QColor pixel = image.pixelColor(edge);
                require(pixel.red() > pixel.green() && pixel.red() > pixel.blue(), message);
            }
        };

        startDraft();
        requireSmartEraseBoundary("the Smart Erase draft must show its red boundary");
        release();
        const auto selected = canvas.canvasStyleToolbarState();
        require(selected.source == SnowCanvasStyleToolbarSource::SelectedRectangleFilter &&
                    selected.filterStyle.type == SnowCanvasFilterType::SmartErase,
                "the committed Smart Erase rectangle must be selected");
        requireSmartEraseBoundary("the selected Smart Erase rectangle must show its red boundary");
    }
}

void runtimeExportPreservesOffscreenSourceBoundaries() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(640, 128);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(320, 64, 1), "configure export ordering viewport");
    require(runtime.setQuickSelectionDisabledTools(
                {SnowCanvasTool::RectangleFilter, SnowCanvasTool::Shape}),
            "disable quick selection for the ordering fixture");
    require(canvas.setCanvasFilterStyle({SnowCanvasFilterType::Inversion, 1, 1, 30},
                                        SnowCanvasFilterStylePropertyType |
                                            SnowCanvasFilterStylePropertyStrength |
                                            SnowCanvasFilterStylePropertyOpacity),
            "configure opaque inversion");
    const auto draw = [&](SnowCanvasTool tool, QPointF start, QPointF end) {
        require(canvas.resetEditingStatePreservingTool(), "clear fixture selection");
        require(canvas.setCanvasTool(tool), "activate fixture drawing tool");
        for (const auto& [type, position, button, buttons] :
             {std::tuple{QEvent::MouseButtonPress, start, Qt::LeftButton,
                         Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseMove, end, Qt::NoButton, Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseButtonRelease, end, Qt::LeftButton,
                         Qt::MouseButtons(Qt::NoButton)}}) {
            QMouseEvent event(type, position, position, position, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(&canvas, &event);
        }
    };
    draw(SnowCanvasTool::RectangleFilter, {20, 20}, {620, 108});
    draw(SnowCanvasTool::Shape, {550, 40}, {560, 50});
    draw(SnowCanvasTool::RectangleFilter, {20, 20}, {620, 108});
    QImage base(640, 128, QImage::Format_ARGB32_Premultiplied);
    base.fill(QColor(120, 30, 10));
    const QList<CanvasExportSource> sources{{base, QRectF(0, 0, 640, 128)}};
    const auto wide = runtime.renderToImage(QRectF(0, 0, 640, 128), base.size(), sources);
    const auto cropped = runtime.renderToImage(QRectF(32, 32, 64, 64), QSize(64, 64), sources);
    require(cropped.pixelColor(32, 32) == QColor(120, 30, 10),
            "runtime export must sample the first inversion through the offscreen separator");
    require(cropped == wide.copy(32, 32, 64, 64),
            "export crop must preserve the uncropped render plan");
}

void runtimeExportUsesExactFractionalProjection() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(100, 64);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(50, 32, 1), "configure fractional export viewport");
    require(runtime.setQuickSelectionDisabledTools({SnowCanvasTool::RectangleFilter}),
            "disable quick selection for the fractional export fixture");
    require(canvas.setCanvasFilterStyle({SnowCanvasFilterType::Inversion, 1, 1, 30},
                                        SnowCanvasFilterStylePropertyType |
                                            SnowCanvasFilterStylePropertyStrength |
                                            SnowCanvasFilterStylePropertyOpacity),
            "configure fractional export inversion");
    require(canvas.setCanvasTool(SnowCanvasTool::RectangleFilter),
            "activate the fractional export filter tool");
    for (const auto& [type, position, button, buttons] :
         {std::tuple{QEvent::MouseButtonPress, QPointF(32.25, 10.0), Qt::LeftButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseMove, QPointF(60.25, 54.0), Qt::NoButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseButtonRelease, QPointF(60.25, 54.0), Qt::LeftButton,
                     Qt::MouseButtons(Qt::NoButton)}}) {
        QMouseEvent event(type, position, position, position, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &event);
    }

    QImage base(100, 64, QImage::Format_ARGB32_Premultiplied);
    base.fill(QColor(120, 30, 10));
    const QList<CanvasExportSource> sources{{base, QRectF(0, 0, 100, 64)}};
    const QImage exported =
        runtime.renderToImage(QRectF(0.25, 0, 64.5, 64), QSize(258, 256), sources);
    require(exported.pixelColor(85, 128) == QColor(120, 30, 10),
            "fractional export must preserve the source pixel before the filter edge");
    require(exported.pixelColor(130, 128) == QColor(135, 225, 245),
            "fractional export must place the filter edge using the exact export projection");

    for (int y = 0; y < base.height(); ++y)
        for (int x = 0; x < base.width(); ++x)
            base.setPixelColor(x, y,
                               QColor((x * 17 + y * 11) % 256, (x * 31 + y * 7) % 256,
                                      (x * 3 + y * 23) % 256, 48 + (x * 13 + y * 19) % 208));
    QImage overlay(7, 9, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < overlay.height(); ++y)
        for (int x = 0; x < overlay.width(); ++x)
            overlay.setPixelColor(
                x, y, QColor((x * 37) % 256, (y * 29) % 256, 190, 32 + (x * 23 + y * 17) % 224));
    const QList<CanvasExportSource> translucentSources{
        {base, QRectF(-0.75, -0.5, 100.25, 64.75), QRectF(1.125, 1.75, 90.5, 60.25)},
        {overlay, QRectF(29.25, 8.125, 10.25, 14.5), QRectF(30.375, 9.25, 7.75, 11.5)}};
    const QRectF frame(0.25, 0, 64.5, 64);
    for (const QSize size : {QSize(83, 81), QSize(129, 127), QSize(257, 253)}) {
        QImage background(size, QImage::Format_ARGB32_Premultiplied);
        background.fill(Qt::transparent);
        {
            // The pre-refactor compositor backdrop contract paints at DPR 1 with
            // independently projected pixel rectangles, before filtering occurs.
            QPainter painter(&background);
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            const auto project = [&](const QRectF& rect) {
                const qreal sx = size.width() / frame.width();
                const qreal sy = size.height() / frame.height();
                return QRectF((rect.x() - frame.x()) * sx, (rect.y() - frame.y()) * sy,
                              rect.width() * sx, rect.height() * sy);
            };
            for (const auto& source : translucentSources) {
                painter.save();
                painter.setClipRect(project(source.coverage), Qt::IntersectClip);
                painter.drawImage(project(source.canvasRect), source.image);
                painter.restore();
            }
        }
        const auto expected = runtime.renderToImage(frame, size, translucentSources, background);
        const auto actual = runtime.renderToImage(frame, size, translucentSources);
        require(
            !actual.isNull() && actual == expected,
            "automatic fractional backdrops must preserve DPR-1 source sampling before filters");
        require(expected != background,
                "fractional translucent backdrop comparison must exercise the partial filter");
    }
}

void explicitRenderPlanValidatesBoundariesAndCrops() {
    SnowSceneDisplayItem background{};
    background.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    background.width = 2304;
    background.height = 64;
    background.fill = SnowColorRgba8{120, 30, 10, 255};
    background.fill_style = SNOW_FILL_STYLE_SOLID;
    background.opacity = 1;
    SnowSceneDisplayItem filter{};
    filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    filter.element_id = {10, 7};
    filter.width = 2304;
    filter.height = 64;
    filter.opacity = 1;
    filter.filter = snow_filter_render_spec_resolve(3, 1);
    SnowSceneDisplayItem separator = background;
    separator.center_x = 1000;
    separator.width = 8;
    separator.opacity = 0; // Transparent ordinary drawables still establish a boundary.
    SnowSceneDisplayItem second = filter;
    second.element_id = {12, 9};
    const std::vector<SnowCanvasSceneItem> complete{
        SnowCanvasSceneItem(background), SnowCanvasSceneItem(filter),
        SnowCanvasSceneItem(separator), SnowCanvasSceneItem(second)};
    const std::vector<SnowCanvasSceneItem> cropped{complete[0], complete[1], complete[3]};
    const std::vector<SnowSceneRenderRun> widePlan{{{10, 7}, {10, 7}, 1, 1},
                                                   {{12, 9}, {12, 9}, 3, 1}};
    const std::vector<SnowSceneRenderRun> cropPlan{{{10, 7}, {10, 7}, 1, 1},
                                                   {{12, 9}, {12, 9}, 2, 1}};
    using snow_canvas_renderer::validateRenderPlan;
    require(validateRenderPlan(cropPlan, cropped.data(), 3),
            "culled separator may leave adjacent distinct source passes");
    require(validateRenderPlan({}, nullptr, 0), "empty plan must validate for an empty scene");
    require(!validateRenderPlan({}, cropped.data(), 3),
            "missing filter descriptors must be rejected");
    for (int invalid = 0; invalid < 6; ++invalid) {
        auto plan = cropPlan;
        if (invalid == 0) {
            plan[0].count = 0;
        }
        if (invalid == 1) {
            plan[1].count = 0xffffffffu;
        }
        if (invalid == 2) {
            plan[1].start = 1;
        }
        if (invalid == 3) {
            plan[0].start = 0;
        }
        if (invalid == 4) {
            plan[1].effect_run = plan[0].effect_run;
        }
        if (invalid == 5) {
            plan[1].start = 4;
        }
        require(!validateRenderPlan(plan, cropped.data(), 3),
                "malformed render descriptors must be rejected");
    }
    auto spanning = widePlan;
    spanning[1].source_pass = spanning[0].source_pass;
    require(!validateRenderPlan(spanning, complete.data(), 4),
            "a source pass cannot cross a displayed drawable");
    const auto render = [&](const std::vector<SnowCanvasSceneItem>& items,
                            const std::vector<SnowSceneRenderRun>& plan, int width, double dpr,
                            bool tiled, bool partial) {
        QImage image(QSize(qRound(width * dpr), qRound(64 * dpr)),
                     QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        SceneDisplayInfo info{};
        info.surface_width = width;
        info.surface_height = 64;
        info.camera_zoom = 1;
        int token = 0;
        snow_canvas_filter_tile_cache::clear();
        snow_canvas_renderer::SceneExecutionPlan execution;
        snow_canvas_renderer::prepareExecutionPlan(
            execution, items.data(), static_cast<std::uint32_t>(items.size()), info, dpr, plan, 1);
        for (int frame = 0; frame < 3; ++frame) {
            const QRegion region(partial && frame == 2 ? QRect(16, 8, 32, 40)
                                                       : QRect(0, 0, width, 64));
            QPainter painter(&image);
            painter.setClipRegion(region);
            snow_canvas_renderer::SceneRenderRequest request;
            request.painter = &painter;
            request.displayInfo = &info;
            request.sceneItems = items.data();
            request.sceneItemCount = static_cast<std::uint32_t>(items.size());
            request.exposedRegion = region;
            request.executionPlan = &execution;
            request.cacheNamespace = &token;
            if (tiled) {
                snow_canvas_renderer::renderSceneItemsTiled(request);
            } else {
                snow_canvas_renderer::renderSceneItems(request);
            }
            require(snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread()
                            .executionPlanBuildCount == 0,
                    "paints with a retained execution plan must not rebuild it");
        }
        require(execution.buildCount == 1,
                "tiles and partial paints must share one execution plan");
        snow_canvas_filter_tile_cache::clear();
        return image;
    };
    for (double dpr : {1.0, 1.25, 2.0}) {
        const auto wide = render(complete, widePlan, 2304, dpr, false, false);
        const auto crop = render(cropped, cropPlan, 64, dpr, false, false);
        require(crop.pixelColor(qRound(32 * dpr), qRound(32 * dpr)) == QColor(120, 30, 10),
                "offscreen drawable must keep the second inversion in its own source pass");
        require(wide.copy(qRound(1120 * dpr), 0, crop.width(), crop.height()) == crop,
                "uncropped and cropped scenes must have identical pixels at equal projection");
        require(render(cropped, cropPlan, 64, dpr, true, true) == crop,
                "cold, retained, partial and full paints must respect explicit source boundaries");
    }
}

// Ordered effects must be independent of tiling and spatial candidate selection.
void mixedEffectsPreservePaintOrderAcrossTiles() {
    const auto rectangle = [](double x, double width) {
        SnowSceneDisplayItem item{};
        item.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
        item.center_x = x;
        item.width = width;
        item.height = 64.0;
        item.fill = SnowColorRgba8{120, 30, 10, 255};
        item.fill_style = SNOW_FILL_STYLE_SOLID;
        item.opacity = 1.0;
        return item;
    };
    const auto filter = [](std::uint32_t id, std::uint32_t type, double x, double width) {
        SnowSceneDisplayItem item{};
        item.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        item.element_id = SnowElementId{id, 1};
        item.center_x = x;
        item.width = width;
        item.height = 64.0;
        item.filter = snow_filter_render_spec_resolve(type, 1.0);
        item.opacity = 1.0;
        return item;
    };
    const auto render = [](const std::vector<SnowCanvasSceneItem>& items, double dpr, bool tiled,
                           bool retained) {
        QImage image(QSize(qCeil(768 * dpr), qCeil(64 * dpr)), QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        SceneDisplayInfo info{};
        info.surface_width = 768;
        info.surface_height = 64;
        info.camera_zoom = 1.0;
        int cacheToken = 0;
        snow_canvas_filter_tile_cache::clear();
        for (int frame = 0; frame < (retained ? 2 : 1); ++frame) {
            image.fill(Qt::transparent);
            QPainter painter(&image);
            const QRegion region(QRect(0, 0, 768, 64));
            painter.setClipRegion(region);
            snow_canvas_renderer::SceneRenderRequest request;
            request.painter = &painter;
            request.displayInfo = &info;
            request.sceneItems = items.data();
            request.sceneItemCount = static_cast<std::uint32_t>(items.size());
            request.exposedRegion = region;
            request.cacheNamespace = &cacheToken;
            if (tiled) {
                snow_canvas_renderer::renderSceneItemsTiled(request);
            } else {
                snow_canvas_renderer::renderSceneItems(request);
            }
        }
        snow_canvas_filter_tile_cache::clear();
        return image;
    };
    const std::vector<SnowCanvasSceneItem> overlap = {
        SnowCanvasSceneItem(rectangle(0, 768)),
        SnowCanvasSceneItem(filter(1, 3, 0, 768)),
        SnowCanvasSceneItem(filter(2, 2, 0, 768)),
        SnowCanvasSceneItem(filter(3, 3, 0, 768)),
    };
    const std::vector<SnowCanvasSceneItem> separated = {
        overlap[0],
        SnowCanvasSceneItem(filter(1, 3, -300, 64)),
        overlap[2],
        SnowCanvasSceneItem(filter(3, 3, 300, 64)),
    };
    auto translucent = overlap;
    translucent[1].opacity = 0.4;
    translucent[2].filter = snow_filter_render_spec_resolve(2, 0.3);
    translucent[3].opacity = 0.7;
    const SnowArrowPoint points[]{{-300, 0}, {300, 0}};
    SnowSceneDisplayItem pen = filter(2, 2, 0, 768);
    pen.is_free_draw = 1;
    pen.arrow_points = points;
    pen.arrow_point_count = 2;
    pen.stroke_width = 24;
    pen.opacity = 0.6;
    auto penMixed = translucent;
    penMixed[2] = SnowCanvasSceneItem(pen);
    for (double dpr : {1.0, 1.25, 2.0}) {
        const QImage full = render(overlap, dpr, false, false);
        require(full.pixelColor(qRound(384 * dpr), qRound(32 * dpr)) == QColor(135, 225, 245),
                "the last opaque invert must remain above an intervening grayscale effect");
        require(full == render(overlap, dpr, true, false) &&
                    full == render(overlap, dpr, true, true),
                "overlapping effect order must match in full, cold tiled, and retained rendering");
        for (const auto& mixed : {translucent, penMixed}) {
            const auto reference = render(mixed, dpr, false, false);
            require(reference == render(mixed, dpr, true, false) &&
                        reference == render(mixed, dpr, true, true),
                    "mixed strengths, partial opacity and pen masks must preserve ordered "
                    "shared-source effects");
        }
        const QImage sparse = render(separated, dpr, false, false);
        require(sparse == render(separated, dpr, true, false) &&
                    sparse == render(separated, dpr, true, true),
                "culling a distant matching effect must not reorder the remaining effects");
    }
}

void groupedFilterMasksMatchAcrossFullAndPartialPaints() {
    constexpr qreal dpr = 1.25;
    const QSize viewportSize(32, 32);
    QImage background(viewportSize * dpr, QImage::Format_ARGB32_Premultiplied);
    background.setDevicePixelRatio(dpr);
    background.fill(Qt::black);

    SceneDisplayInfo info{};
    info.surface_width = viewportSize.width();
    info.surface_height = viewportSize.height();
    info.camera_center_x = viewportSize.width() / 2.0;
    info.camera_center_y = viewportSize.height() / 2.0;
    info.camera_zoom = 1.0;

    const auto inversion = [](const QRectF& bounds, double opacity) {
        SnowSceneDisplayItem item{};
        item.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        item.center_x = bounds.center().x();
        item.center_y = bounds.center().y();
        item.width = bounds.width();
        item.height = bounds.height();
        item.filter = snow_filter_render_spec_resolve(3, 1.0);
        item.opacity = opacity;
        return SnowCanvasSceneItem(item);
    };
    // The inner rectangle has device-aligned edges even when the mask origin shifts.
    const SnowCanvasSceneItem items[]{
        inversion(QRectF(5.7, 10.6, 14.22, 19.13), 0.63),
        inversion(QRectF(9 / dpr, 15 / dpr, 5 / dpr, 8 / dpr), 0.505)};
    const auto paint = [&](QImage& image, const QRect& exposed) {
        QPainter painter(&image);
        const QRegion damage(exposed);
        painter.setClipRegion(damage);
        snow_canvas_renderer::renderSceneItems(
            {&painter, &info, items, 2, damage, nullptr, 0, &background});
        const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
        require(diagnostics.batchedFilterCount == 1 && diagnostics.maskPixelCount > 0,
                "both inversion rectangles must contribute to one raster mask");
    };

    QImage full(background.size(), background.format());
    full.setDevicePixelRatio(dpr);
    full.fill(Qt::transparent);
    paint(full, QRect(QPoint(), viewportSize));

    QImage partial = full;
    paint(partial, QRect(0, 5, viewportSize.width(), viewportSize.height() - 5));
    require(partial == full, "grouped filter mask coverage must be independent of repaint bounds");
}

void adjacentLayerBatchesEffectsAndKeepsSparseComponents() {
    QImage image(400, 200, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    SnowSceneDisplayItem below{};
    below.kind = SNOW_SCENE_DISPLAY_ITEM_DRAW_RECT;
    below.width = 400.0;
    below.height = 200.0;
    below.fill = SnowColorRgba8{120, 30, 10, 255};
    below.fill_style = SNOW_FILL_STYLE_SOLID;
    below.opacity = 1.0;
    SnowSceneDisplayItem inversion{};
    inversion.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    inversion.width = 400.0;
    inversion.height = 200.0;
    inversion.filter = snow_filter_render_spec_resolve(3, 0.4);
    inversion.opacity = 0.6;
    SnowSceneDisplayItem strongerInversion = inversion;
    strongerInversion.filter = snow_filter_render_spec_resolve(3, 0.8);
    SnowSceneDisplayItem grayscale = inversion;
    grayscale.filter = snow_filter_render_spec_resolve(2, 0.4);
    const SnowCanvasSceneItem items[] = {
        SnowCanvasSceneItem(below),
        SnowCanvasSceneItem(inversion),
        SnowCanvasSceneItem(strongerInversion),
        SnowCanvasSceneItem(grayscale),
    };
    SceneDisplayInfo info{};
    info.surface_width = image.width();
    info.surface_height = image.height();
    info.camera_zoom = 1.0;
    const QRegion sparse = QRegion(QRect(5, 5, 20, 20)) + QRegion(QRect(370, 170, 20, 20));
    QPainter painter(&image);
    painter.setClipRegion(sparse);
    snow_canvas_renderer::renderSceneItems(
        snow_canvas_renderer::SceneRenderRequest{&painter, &info, items, 4, sparse});
    painter.end();
    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(diagnostics.surfaceComponentCount == 2,
            "distant exposed rectangles must remain separate working components");
    require(diagnostics.filterLayerCount == 2 && diagnostics.originalFilterCount == 6 &&
                diagnostics.effectDispatchCount == 4 && diagnostics.batchedFilterCount == 2,
            "each sparse component must batch equal effects within one adjacent layer");
}

void distantSameEffectFiltersUseIndependentSpatialGroups() {
    QImage background(900, 240, QImage::Format_ARGB32_Premultiplied);
    background.fill(QColor(35, 90, 145));
    QImage output(background.size(), QImage::Format_ARGB32_Premultiplied);
    output.fill(Qt::transparent);
    SnowSceneDisplayItem left{};
    left.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
    left.element_id = SnowElementId{301, 1};
    left.center_x = -330.0;
    left.width = 120.0;
    left.height = 120.0;
    left.filter = snow_filter_render_spec_resolve(1, 0.4);
    left.opacity = 1.0;
    SnowSceneDisplayItem right = left;
    right.element_id = SnowElementId{302, 1};
    right.center_x = 330.0;
    const SnowCanvasSceneItem items[] = {
        SnowCanvasSceneItem(left),
        SnowCanvasSceneItem(right),
    };
    SceneDisplayInfo info{};
    info.surface_width = output.width();
    info.surface_height = output.height();
    info.camera_zoom = 1.0;
    QPainter painter(&output);
    snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
        &painter,
        &info,
        items,
        2,
        QRegion(output.rect()),
        nullptr,
        0,
        &background,
    });
    painter.end();
    const auto diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
    require(diagnostics.originalFilterCount == 2 && diagnostics.spatialEffectGroupCount == 2 &&
                diagnostics.effectDispatchCount == 2,
            "distant same-effect filters must dispatch from two local spatial unions");
}

void filterSourceCacheKeepsOverlappingZBoundariesSeparate() {
    snow_canvas_filter_tile_cache::clear();
    int namespaceToken = 0;
    const QImage first(QSize(64, 64), QImage::Format_ARGB32_Premultiplied);
    const QImage second(QSize(64, 64), QImage::Format_ARGB32_Premultiplied);
    const QRect physicalRect(0, 0, 64, 64);
    const auto key = [&](std::uint64_t dependency, std::uint64_t node) {
        return snow_canvas_filter_tile_cache::Key{
            &namespaceToken,       QPoint(0, 0), physicalRect, QSize(64, 64),
            0x3ff0000000000000ULL, 17,           dependency,   node,
        };
    };
    require(snow_canvas_filter_tile_cache::store(key(11, 1), first, physicalRect),
            "the first filter boundary must be retained");
    require(snow_canvas_filter_tile_cache::store(key(29, 2), second, physicalRect),
            "the second overlapping filter boundary must be retained independently");
    require(snow_canvas_filter_tile_cache::find(key(11, 1)) != nullptr &&
                snow_canvas_filter_tile_cache::find(key(29, 2)) != nullptr,
            "overlapping filter boundaries must coexist for one tile coordinate");
    snow_canvas_filter_tile_cache::invalidateRegion(&namespaceToken, QRect(0, 0, 8, 8), 1.0, 11);
    require(snow_canvas_filter_tile_cache::find(key(11, 1)) == nullptr &&
                snow_canvas_filter_tile_cache::find(key(29, 2)) != nullptr,
            "dependency invalidation must remove only the affected boundary");
    snow_canvas_filter_tile_cache::clear();
}

QStringList retainedFilterPaintWarnings;

void retainedFilterCopiesPreserveScratchRowPadding() {
    class Backdrop final : public SnowCanvasCustomRenderer {
      public:
        QSize surfaceSize;
        void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext&) override {
            surfaceSize = static_cast<QImage*>(painter.device())->size();
            painter.fillRect(QRect(0, 0, 400, 400), QColor(37, 89, 143));
        }
    };
    for (const qreal dpr : {1.0, 1.125, 1.25}) {
        snow_canvas_filter_tile_cache::clear();
        int namespaceToken = 0;
        snow_canvas_filter_render::RenderWorkspace workspace;
        Backdrop backdrop;
        SnowCanvasRenderContext context;
        SceneDisplayInfo info{};
        info.surface_width = 263;
        info.surface_height = 263;
        info.camera_zoom = 1.0;
        SnowSceneDisplayItem raw{};
        raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        raw.element_id = SnowElementId{1, 1};
        raw.width = 220;
        raw.height = 220;
        raw.opacity = 1.0;
        raw.filter = snow_filter_render_spec_resolve(0, 0.3);
        const SnowCanvasSceneItem filter(raw);
        const auto render = [&] {
            QImage output(QSize(qCeil(263 * dpr), qCeil(263 * dpr)),
                          QImage::Format_ARGB32_Premultiplied);
            output.setDevicePixelRatio(dpr);
            output.fill(Qt::transparent);
            QPainter painter(&output);
            snow_canvas_renderer::SceneRenderRequest request;
            request.painter = &painter;
            request.displayInfo = &info;
            request.sceneItems = &filter;
            request.sceneItemCount = 1;
            request.exposedRegion = QRegion(QRect(0, 0, 263, 263));
            request.backgroundRenderer = &backdrop;
            request.backgroundContext = &context;
            request.workspace = &workspace;
            request.cacheNamespace = &namespaceToken;
            request.enableFilterTileCache = true;
            snow_canvas_renderer::renderSceneItems(request);
            painter.end();
            return output;
        };
        const QImage cold = render();
        require(!backdrop.surfaceSize.isEmpty(), "cold filter paint must render its backdrop");
        const auto padding = [&] {
            const QImage& surface = workspace.sceneScratch(backdrop.surfaceSize, dpr);
            const qsizetype activeBytes = surface.width() * qsizetype(sizeof(QRgb));
            require(surface.bytesPerLine() > activeBytes,
                    "cache-copy regression must exercise a padded scratch surface");
            std::vector<uchar> bytes;
            for (int y = 0; y < surface.height(); ++y) {
                const uchar* row = surface.constScanLine(y);
                bytes.insert(bytes.end(), row + activeBytes, row + surface.bytesPerLine());
            }
            return bytes;
        };
        const auto coldPadding = padding();
        (void)snow_canvas_filter_tile_cache::takeDiagnostics();
        require(render() == cold, "cached mosaic repaint must preserve visible pixels");
        require(snow_canvas_filter_tile_cache::takeDiagnostics().hits > 0,
                "padding regression must exercise a retained source cache hit");
        require(padding() == coldPadding,
                "cache restores must copy active pixels only, preserving scratch row padding");
        snow_canvas_filter_tile_cache::clear();
    }
}

void retainedFilterTilesRenderWithoutReopeningAnActivePainter() {
    const auto previousHandler = qInstallMessageHandler(
        [](QtMsgType type, const QMessageLogContext&, const QString& message) {
            if (type == QtWarningMsg && message.startsWith(QStringLiteral("QPainter::")))
                retainedFilterPaintWarnings.append(message);
        });
    retainedFilterPaintWarnings.clear();
    const QSize logicalSize(544, 288);
    const QImage background = noisyPatternImage(logicalSize);
    for (const qreal dpr : {1.0, 1.25, 2.0}) {
        for (int effect = 0; effect < 4; ++effect) {
            snow_canvas_filter_tile_cache::clear();
            int namespaceToken = 0;
            SceneDisplayInfo info{};
            info.surface_width = logicalSize.width();
            info.surface_height = logicalSize.height();
            info.camera_zoom = 1.0;
            SnowSceneDisplayItem raw{};
            raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
            raw.element_id = SnowElementId{1, 1};
            raw.width = 460.0;
            raw.height = 240.0;
            raw.opacity = 1.0;
            raw.filter = snow_filter_render_spec_resolve(static_cast<std::uint32_t>(effect), 0.3);
            const SnowCanvasSceneItem filter(raw);
            const auto render = [&]() {
                QImage image(
                    QSize(qRound(logicalSize.width() * dpr), qRound(logicalSize.height() * dpr)),
                    QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(dpr);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                snow_canvas_renderer::SceneRenderRequest request;
                request.painter = &painter;
                request.displayInfo = &info;
                request.sceneItems = &filter;
                request.sceneItemCount = 1;
                request.exposedRegion = QRegion(QRect(QPoint(), logicalSize));
                request.backgroundImage = &background;
                request.cacheNamespace = &namespaceToken;
                snow_canvas_renderer::renderSceneItemsTiled(request);
                painter.end();
                return image;
            };
            const QImage cold = render();
            for (int frame = 0; frame < 3; ++frame) {
                require(render() == cold,
                        "cached filter repaints must preserve cold-frame pixels at every DPR");
                require(
                    snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread().sourceTileHits >
                        0,
                    "repeated frames must exercise retained filter-source tiles");
            }
        }
    }
    qInstallMessageHandler(previousHandler);
    snow_canvas_filter_tile_cache::clear();
    if (!retainedFilterPaintWarnings.isEmpty())
        std::cerr << retainedFilterPaintWarnings.front().toStdString() << " ("
                  << retainedFilterPaintWarnings.size() << " occurrences)\n";
    require(retainedFilterPaintWarnings.isEmpty(),
            "retained filter repaints must not begin an already active painter");
}

void penFilterHoverDrawsAPathContour() {
    QImage image(QSize(120, 120), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const SnowArrowPoint points[] = {
        SnowArrowPoint{-30.0, 0.0},
        SnowArrowPoint{30.0, 0.0},
    };
    SnowArrowPathCommand commands[2]{};
    commands[0].kind = SNOW_ARROW_PATH_COMMAND_MOVE_TO;
    commands[0].point = SnowArrowPoint{-30.0, 0.0};
    commands[1].kind = SNOW_ARROW_PATH_COMMAND_LINE_TO;
    commands[1].point = SnowArrowPoint{30.0, 0.0};
    SnowOverlayDisplayItem contour{};
    contour.kind = SNOW_OVERLAY_DISPLAY_ITEM_PEN_FILTER_CONTOUR;
    contour.stroke = SnowColorRgba8{0x40, 0x96, 0xff, 0xff};
    contour.stroke_width = 20.0;
    contour.arrow_point_count = 2;
    contour.arrow_points = points;
    contour.arrow_path_command_count = 2;
    contour.arrow_path_commands = commands;

    OverlayDisplayInfo info{};
    info.item_count = 1;
    info.surface_width = image.width();
    info.surface_height = image.height();
    info.camera_zoom = 1.0;
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    snow_canvas_renderer::renderOverlayItems(painter, info, &contour, 1, QRegion(image.rect()));
    painter.end();

    const auto hasSelectionBlueNear = [&image](int centerX, int centerY) {
        for (int y = centerY - 1; y <= centerY + 1; ++y) {
            for (int x = centerX - 1; x <= centerX + 1; ++x) {
                const QColor pixel = image.pixelColor(x, y);
                if (pixel.alpha() > 0 && pixel.blue() > pixel.red()) {
                    return true;
                }
            }
        }
        return false;
    };
    require(hasSelectionBlueNear(60, 50) && hasSelectionBlueNear(60, 70),
            "pen-filter hover feedback must trace both sides of the filtered stroke");
    require(image.pixelColor(60, 60).alpha() == 0,
            "pen-filter hover feedback must leave the filtered stroke interior unobscured");
    require(image.pixelColor(30, 40).alpha() == 0,
            "pen-filter hover feedback must not draw the old bounding box");
}

} // namespace

namespace {
class ExposedPatternBackdropRenderer final : public SnowCanvasCustomRenderer {
  public:
    explicit ExposedPatternBackdropRenderer(const QImage& image) : m_image(image) {}

    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override {
        painter.save();
        painter.setClipRegion(context.exposedRegion, Qt::IntersectClip);
        painter.drawImage(QRectF(context.viewportRect), m_image);
        painter.restore();
    }

  private:
    const QImage& m_image;
};

class SparseFilterDamageBackdropRenderer final : public SnowCanvasCustomRenderer {
  public:
    explicit SparseFilterDamageBackdropRenderer(const QImage& image) : m_image(image) {}

    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override {
        exposedRegions.push_back(context.exposedRegion);
        painter.save();
        painter.setClipRegion(context.exposedRegion, Qt::IntersectClip);
        painter.drawImage(QRectF(context.viewportRect), m_image);
        painter.restore();
    }

    std::vector<QRegion> exposedRegions;

  private:
    const QImage& m_image;
};

struct SparseFilterDamageResult {
    QImage image;
    snow_canvas_renderer::FilterRenderDiagnostics diagnostics;
    std::vector<QRegion> backdropExposures;
};

SparseFilterDamageResult
renderSparseFilterDamage(const SnowCanvasSceneItem& item, const SceneDisplayInfo& info, qreal dpr,
                         const QRegion& exposed, bool tiled,
                         SparseFilterDamageBackdropRenderer& backdrop,
                         snow_canvas_filter_render::RenderWorkspace& workspace,
                         const void* cacheNamespace, const QRegion* requestedRegion = nullptr) {
    const QSize logicalSize(qRound(info.surface_width), qRound(info.surface_height));
    SparseFilterDamageResult result;
    result.image =
        QImage(QSize(qCeil(logicalSize.width() * dpr), qCeil(logicalSize.height() * dpr)),
               QImage::Format_ARGB32_Premultiplied);
    result.image.setDevicePixelRatio(dpr);
    result.image.fill(QColor(251, 239, 227));
    backdrop.exposedRegions.clear();
    const SnowCanvasRenderContext context{QRect(QPoint(), logicalSize), exposed, QTransform(), dpr};
    QPainter painter(&result.image);
    painter.setClipRegion(exposed);
    snow_canvas_renderer::SceneRenderRequest request;
    request.painter = &painter;
    request.displayInfo = &info;
    request.sceneItems = &item;
    request.sceneItemCount = 1;
    request.exposedRegion = requestedRegion != nullptr ? *requestedRegion : exposed;
    request.backgroundRenderer = &backdrop;
    request.backgroundContext = &context;
    request.workspace = &workspace;
    request.diagnostics = &result.diagnostics;
    request.cacheNamespace = cacheNamespace;
    if (tiled) {
        snow_canvas_renderer::renderSceneItemsTiled(request);
    } else {
        snow_canvas_renderer::renderSceneItems(request);
    }
    painter.end();
    result.backdropExposures = backdrop.exposedRegions;
    return result;
}

std::size_t damagedFilterTileCount(const QRegion& exposed, const QSize& logicalSize, qreal dpr) {
    // Count the union of physical tile coordinates touched by each damage rectangle. Holes
    // and disconnected components must not contribute the tiles in their bounding box.
    QRegion damagedTiles;
    const int tileSize = snow_canvas_filter_tile_cache::kTilePhysicalSize;
    for (const QRect& rect : exposed.intersected(QRect(QPoint(), logicalSize))) {
        const int left = qFloor(rect.x() * dpr / tileSize);
        const int top = qFloor(rect.y() * dpr / tileSize);
        const int right = (qCeil((rect.x() + rect.width()) * dpr) - 1) / tileSize;
        const int bottom = (qCeil((rect.y() + rect.height()) * dpr) - 1) / tileSize;
        damagedTiles += QRect(left, top, right - left + 1, bottom - top + 1);
    }
    std::size_t count = 0;
    for (const QRect& rect : damagedTiles) {
        count += static_cast<std::size_t>(rect.width()) * static_cast<std::size_t>(rect.height());
    }
    return count;
}

void sparseSelectionDamageSkipsUntouchedInteriorFilters() {
    const QSize logicalSize(820, 820);
    const QRegion ring = QRegion(QRect(QPoint(), logicalSize)) - QRect(16, 16, 788, 788);
    const QRegion disconnected = QRegion(QRect(6, 6, 24, 20)) + QRect(790, 782, 24, 26);
    const QRegion outside = QRegion(QRect(-30, -30, 24, 24)) + QRect(840, 840, 18, 18);
    for (const qreal dpr : {1.0, 1.125, 1.25, 1.5, 1.75, 2.0}) {
        QImage background(
            QSize(qCeil(logicalSize.width() * dpr), qCeil(logicalSize.height() * dpr)),
            QImage::Format_ARGB32_Premultiplied);
        background.fill(QColor(37, 89, 143));
        SparseFilterDamageBackdropRenderer backdrop(background);
        SceneDisplayInfo info{};
        info.surface_width = logicalSize.width();
        info.surface_height = logicalSize.height();
        info.camera_zoom = 1.0;
        SnowSceneDisplayItem raw{};
        raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        raw.element_id = SnowElementId{1, 1};
        raw.width = 60;
        raw.height = 60;
        raw.opacity = 1.0;
        raw.filter = snow_filter_render_spec_resolve(0, 0.7);
        const SnowCanvasSceneItem item(raw);
        int namespaceToken = 0;
        snow_canvas_filter_render::RenderWorkspace workspace;
        for (const QRegion& exposed : {ring, disconnected, ring + outside, outside}) {
            snow_canvas_filter_tile_cache::clear();
            const auto expected = renderSparseFilterDamage(item, info, dpr, exposed, false,
                                                           backdrop, workspace, &namespaceToken);
            const auto expectedTiles = damagedFilterTileCount(exposed, logicalSize, dpr);
            for (int frame = 0; frame < 2; ++frame) {
                const auto actual = renderSparseFilterDamage(item, info, dpr, exposed, true,
                                                             backdrop, workspace, &namespaceToken);
                require(actual.image == expected.image,
                        "sparse selection paints must match direct pixels and preserve holes");
                require(actual.backdropExposures.size() == expectedTiles,
                        "sparse selection damage must render only the tiles touched by damage");
                for (const QRegion& callback : actual.backdropExposures) {
                    require(!callback.intersected(exposed).isEmpty(),
                            "background callbacks must not render untouched interior tiles");
                }
                require(actual.diagnostics.effectDispatchCount == 0 &&
                            actual.diagnostics.sourceTileVisits == 0,
                        "untouched interior filters must not dispatch or visit retained sources");
            }
        }
        snow_canvas_filter_tile_cache::clear();
    }
}

void sparseSpatialFilterDamagePreservesHalosAndRetainedPixels() {
    const QSize logicalSize(544, 520);
    const QRegion ring = QRegion(QRect(5, 5, 534, 510)) - QRect(15, 15, 514, 490);
    const QRegion disconnected = (QRegion(QRect(1, 1, 73, 61)) - QRect(19, 21, 17, 13)) +
                                 QRect(299, 237, 53, 65) + QRect(515, 490, 24, 26);
    for (const qreal dpr : {1.0, 1.125, 1.25, 1.5, 1.75, 2.0}) {
        const QImage background = noisyPatternImage(
            QSize(qCeil(logicalSize.width() * dpr), qCeil(logicalSize.height() * dpr)));
        SparseFilterDamageBackdropRenderer backdrop(background);
        SceneDisplayInfo info{};
        info.surface_width = logicalSize.width();
        info.surface_height = logicalSize.height();
        info.camera_zoom = 1.0;
        // The exclusive edge crosses the first physical tile by a fraction of a logical
        // pixel (205 logical pixels at 125%). Culling must retain that final tile.
        const int exclusiveSize =
            qFloor(snow_canvas_filter_tile_cache::kTilePhysicalSize / dpr) + 1;
        const QRegion exclusiveBoundary = QRegion(QRect(0, 0, exclusiveSize, exclusiveSize)) -
                                          QRect(4, 4, exclusiveSize - 8, exclusiveSize - 8);
        for (const int filterType : {0, 1, 4}) {
            SnowSceneDisplayItem raw{};
            raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
            raw.element_id = SnowElementId{1, 1};
            raw.width = 3000;
            raw.height = 3000;
            raw.opacity = 1.0;
            raw.filter =
                snow_filter_render_spec_resolve(static_cast<std::uint32_t>(filterType), 0.7);
            const SnowCanvasSceneItem item(raw);
            int namespaceToken = 0;
            snow_canvas_filter_render::RenderWorkspace workspace;
            for (const QRegion& exposed : {ring, disconnected, exclusiveBoundary}) {
                snow_canvas_filter_tile_cache::clear();
                // Preserve the sparse outer painter clip while requesting the bounding tile
                // rectangle. This reproduces the original enumeration independently of culling,
                // including existing fractional-DPR filter-grid rounding at cropped origins.
                const QRegion uncullTileBounds(exposed.boundingRect());
                const auto expected =
                    renderSparseFilterDamage(item, info, dpr, exposed, true, backdrop, workspace,
                                             &namespaceToken, &uncullTileBounds);
                snow_canvas_filter_tile_cache::clear();
                const auto cold = renderSparseFilterDamage(item, info, dpr, exposed, true, backdrop,
                                                           workspace, &namespaceToken);
                require(cold.backdropExposures.size() ==
                            damagedFilterTileCount(exposed, logicalSize, dpr),
                        "spatial filters must render a sampling halo only for damaged tiles");
                require(cold.image == expected.image,
                        "sparse tile culling must preserve uncull spatial-filter pixels exactly");
                QImage clipMask(cold.image.size(), QImage::Format_ARGB32_Premultiplied);
                clipMask.setDevicePixelRatio(dpr);
                clipMask.fill(Qt::transparent);
                QPainter clipPainter(&clipMask);
                clipPainter.setClipRegion(exposed);
                clipPainter.fillRect(QRect(QPoint(), logicalSize), Qt::white);
                clipPainter.end();
                for (int y = 0; y < cold.image.height(); ++y) {
                    for (int x = 0; x < cold.image.width(); ++x) {
                        if (qAlpha(clipMask.pixel(x, y)) == 0) {
                            require(
                                cold.image.pixel(x, y) == qRgb(251, 239, 227),
                                "spatial tile paints must preserve pixels outside sparse damage");
                        }
                    }
                }
                const auto warm = renderSparseFilterDamage(item, info, dpr, exposed, true, backdrop,
                                                           workspace, &namespaceToken);
                require(warm.image == cold.image,
                        "retained sparse filter sources must preserve cold-render pixels exactly");
                require(warm.diagnostics.sourceTileHits > 0 &&
                            warm.diagnostics.sourceTileMisses == 0 &&
                            warm.backdropExposures.empty(),
                        "retained sparse filter sources must avoid replaying their backdrop");
            }
        }
        snow_canvas_filter_tile_cache::clear();
    }
}

void tiledFiltersCoverFractionalDevicePixels() {
    class Backdrop final : public SnowCanvasCustomRenderer {
      public:
        void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext&) override {
            painter.fillRect(QRect(0, 0, 1100, 1100), QColor(37, 89, 143));
        }
    } backdrop;
    for (const qreal dpr : {1.0, 1.125, 1.25, 1.5, 1.75, 2.0}) {
        const QSize logicalSize(820, 820);
        const QSize physicalSize(qCeil(logicalSize.width() * dpr),
                                 qCeil(logicalSize.height() * dpr));
        SceneDisplayInfo info{};
        info.surface_width = logicalSize.width();
        info.surface_height = logicalSize.height();
        info.camera_zoom = 1.0;
        SnowSceneDisplayItem raw{};
        raw.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        raw.width = 3000;
        raw.height = 3000;
        raw.opacity = 1.0;
        SnowCanvasRenderContext context;
        for (int filterType : {0, 1, 2, 3}) {
            raw.filter =
                snow_filter_render_spec_resolve(static_cast<std::uint32_t>(filterType), 0.7);
            const SnowCanvasSceneItem item(raw);
            int namespaceToken = 0;
            snow_canvas_filter_tile_cache::clear();
            snow_canvas_filter_render::RenderWorkspace workspace;
            const QRegion all(QRect(QPoint(), logicalSize));
            const auto render = [&](bool tiled, const QRegion& exposed) {
                QImage output(physicalSize, QImage::Format_ARGB32_Premultiplied);
                output.setDevicePixelRatio(dpr);
                output.fill(Qt::white);
                QPainter painter(&output);
                painter.setClipRegion(exposed);
                snow_canvas_renderer::SceneRenderRequest request;
                request.painter = &painter;
                request.displayInfo = &info;
                request.sceneItems = &item;
                request.sceneItemCount = 1;
                request.exposedRegion = exposed;
                request.backgroundRenderer = &backdrop;
                request.backgroundContext = &context;
                request.workspace = &workspace;
                request.cacheNamespace = &namespaceToken;
                if (tiled) {
                    snow_canvas_renderer::renderSceneItemsTiled(request);
                } else {
                    snow_canvas_renderer::renderSceneItems(request);
                }
                painter.end();
                return output;
            };
            const QImage expected = render(false, all);
            for (int frame = 0; frame < 2; ++frame) {
                const QImage actual = render(true, all);
                if (actual != expected) {
                    std::cerr << "Tile coverage mismatch at DPR " << dpr << ", filter "
                              << filterType << ", frame " << frame << '\n';
                }
                require(actual == expected,
                        "cold and retained tiled filters must cover every physical pixel");
            }
            // At 125%, the exclusive edge lands at physical pixel 257, just inside a new tile.
            const QRegion partial(QRect(0, 0, 205, 205));
            require(render(true, partial) == render(false, partial),
                    "partial repaints must include tiles touched by the final logical pixel");
        }
        snow_canvas_filter_tile_cache::clear();
    }
}

void tiledRenderMatchesFullRender() {
    const QSize surfaceSize(1024, 1024);
    QImage background(surfaceSize, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < background.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(background.scanLine(y));
        for (int x = 0; x < background.width(); ++x) {
            line[x] = qRgba((x * 7) % 256, (y * 13) % 256, ((x + y) * 3) % 256, 255);
        }
    }

    const auto runCase = [&](int filterType, double strength, const char* label) {
        SnowSceneDisplayItem filter{};
        filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        filter.center_x = 512.0;
        filter.center_y = 512.0;
        filter.width = 900.0;
        filter.height = 900.0;
        filter.filter =
            snow_filter_render_spec_resolve(static_cast<std::uint32_t>(filterType), strength);
        filter.opacity = 1.0;
        const SnowCanvasSceneItem items[] = {SnowCanvasSceneItem(filter)};
        SceneDisplayInfo displayInfo{};
        displayInfo.surface_width = surfaceSize.width();
        displayInfo.surface_height = surfaceSize.height();
        displayInfo.camera_zoom = 1.0;

        QImage full(surfaceSize, QImage::Format_ARGB32_Premultiplied);
        full.fill(Qt::transparent);
        QPainter fullPainter(&full);
        const QRegion all(QRect(QPoint(0, 0), surfaceSize));
        ExposedPatternBackdropRenderer backdrop(background);
        const SnowCanvasRenderContext context{
            QRect(QPoint(), surfaceSize),
            all,
            QTransform(),
            1.0,
        };
        snow_canvas_renderer::renderSceneItems(snow_canvas_renderer::SceneRenderRequest{
            &fullPainter, &displayInfo, items, 1, all, nullptr, 0, nullptr, &backdrop, &context});
        fullPainter.end();

        int renderToken = 0;
        snow_canvas_filter_tile_cache::clear();
        QImage tiled(surfaceSize, QImage::Format_ARGB32_Premultiplied);
        tiled.fill(Qt::transparent);
        QPainter tiledPainter(&tiled);
        snow_canvas_renderer::renderSceneItemsTiled(snow_canvas_renderer::SceneRenderRequest{
            &tiledPainter, &displayInfo, items,    1,       all,      nullptr, 0,
            nullptr,       &backdrop,    &context, nullptr, nullptr,  {},      nullptr,
            &renderToken,  nullptr,      false,    0,       QPoint(), true});
        tiledPainter.end();

        std::size_t mismatched = 0;
        int maxDelta = 0;
        std::vector<int> columnsWithDiff(surfaceSize.width(), 0);
        for (int y = 0; y < surfaceSize.height(); ++y) {
            const auto* fullLine = reinterpret_cast<const QRgb*>(full.constScanLine(y));
            const auto* tiledLine = reinterpret_cast<const QRgb*>(tiled.constScanLine(y));
            for (int x = 0; x < surfaceSize.width(); ++x) {
                const int delta = std::max({std::abs(qRed(fullLine[x]) - qRed(tiledLine[x])),
                                            std::abs(qGreen(fullLine[x]) - qGreen(tiledLine[x])),
                                            std::abs(qBlue(fullLine[x]) - qBlue(tiledLine[x]))});
                if (delta > 2) {
                    ++mismatched;
                    ++columnsWithDiff[static_cast<std::size_t>(x)];
                }
                maxDelta = std::max(maxDelta, delta);
            }
        }
        if (mismatched != 0) {
            std::cerr << label << ": tiled output differs from full output at " << mismatched
                      << " pixels (maximum channel delta " << maxDelta << "); boundary columns:";
            for (int x : {255, 256, 257, 511, 512, 513, 767, 768, 769}) {
                std::cerr << " x" << x << "=" << columnsWithDiff[static_cast<std::size_t>(x)];
            }
            std::cerr << '\n';
        }
        require(mismatched == 0,
                "tiled spatial filters must sample the same backdrop pixels as a full render");
    };

    runCase(0, 0.7, "mosaic strength 0.7");
    runCase(0, 0.2, "mosaic strength 0.2");
    runCase(1, 0.7, "blur strength 0.7");
    runCase(1, 0.2, "blur strength 0.2");
    runCase(2, 0.5, "grayscale");
    runCase(4, 0.5, "emboss strength 0.5");
    runCase(6, 0.75, "brightness strength 0.75");
}

struct SerialNumberFontRenderResult {
    QImage image;
    snow_canvas_renderer::FilterRenderDiagnostics diagnostics;
};

SerialNumberFontRenderResult renderSerialNumberWithFont(
    const QFont& font, const QByteArray& family, std::uint8_t badgeType, qreal dpr, bool tiled,
    bool includeFilter, bool overlappingFilter, const void* cacheNamespace,
    QPainter::RenderHints hints = QPainter::Antialiasing | QPainter::TextAntialiasing,
    SnowCanvasCustomRenderer* backdrop = nullptr) {
    const QSize logicalSize(640, 256);
    SceneDisplayInfo info{};
    info.surface_width = logicalSize.width();
    info.surface_height = logicalSize.height();
    info.camera_center_x = 320;
    info.camera_center_y = 128;
    info.camera_zoom = 1;
    info.clear_color = {255, 255, 255, 255};

    SnowCanvasSceneItem serial;
    serial.kind = SNOW_SCENE_DISPLAY_ITEM_SERIAL_NUMBER;
    serial.element_id = {1, 1};
    serial.serial_number_type = badgeType;
    serial.serial_number = 27;
    serial.center_x = 160;
    serial.center_y = 128;
    serial.width = serial.height = 100;
    serial.font_size = 63.25;
    serial.stroke_width = 3;
    serial.stroke = serial.fill = {255, 255, 255, 255};
    serial.text_color = {0, 0, 0, 255};
    serial.fill_style = SNOW_FILL_STYLE_SOLID;
    serial.opacity = 1;
    serial.setTextUtf8("27");
    serial.setFontFamilyUtf8(family);
    std::vector<SnowCanvasSceneItem> items{serial};
    if (includeFilter) {
        SnowCanvasSceneItem filter;
        filter.kind = SNOW_SCENE_DISPLAY_ITEM_FILTER;
        filter.element_id = {2, 1};
        filter.center_x = overlappingFilter ? serial.center_x : 520;
        filter.center_y = 128;
        filter.width = filter.height = overlappingFilter ? 140 : 40;
        filter.opacity = 1;
        filter.filter = snow_filter_render_spec_resolve(2, 1.0);
        items.push_back(filter);
    }

    SerialNumberFontRenderResult result;
    result.image =
        QImage(QSize(qRound(logicalSize.width() * dpr), qRound(logicalSize.height() * dpr)),
               QImage::Format_ARGB32_Premultiplied);
    result.image.setDevicePixelRatio(dpr);
    result.image.fill(Qt::white);
    QPainter painter(&result.image);
    painter.setFont(font);
    painter.setRenderHints(painter.renderHints(), false);
    painter.setRenderHints(hints);
    snow_canvas_renderer::SceneRenderRequest request;
    request.painter = &painter;
    request.displayInfo = &info;
    request.sceneItems = items.data();
    request.sceneItemCount = static_cast<std::uint32_t>(items.size());
    request.exposedRegion = QRegion(QRect(QPoint(), logicalSize));
    request.cacheNamespace = cacheNamespace;
    request.filterTileContentKey = 1;
    request.diagnostics = &result.diagnostics;
    const SnowCanvasRenderContext context{QRect(QPoint(), logicalSize), request.exposedRegion,
                                          QTransform(), dpr};
    request.backgroundRenderer = backdrop;
    request.backgroundContext = backdrop != nullptr ? &context : nullptr;
    if (tiled) {
        snow_canvas_renderer::renderSceneItemsTiled(request);
    } else {
        snow_canvas_renderer::renderSceneItems(request);
    }
    painter.end();
    return result;
}

QImage serialNumberFontBadgeRegion(const QImage& image) {
    const qreal dpr = image.devicePixelRatio();
    return image.copy(qRound(80 * dpr), qRound(60 * dpr), qRound(160 * dpr), qRound(140 * dpr));
}

void serialNumberFontsStayIdenticalAcrossDirectAndTiledRendering() {
    const QFont defaultFont = QApplication::font();
    QFont inheritedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    inheritedFont.setBold(true);
    inheritedFont.setItalic(true);
    QFont spacedFont = defaultFont;
    spacedFont.setStretch(QFont::Expanded);
    spacedFont.setLetterSpacing(QFont::AbsoluteSpacing, 3.0);
    for (const QFont& font : {defaultFont, inheritedFont, spacedFont}) {
        for (const QByteArray& family : {QByteArray(), defaultFont.family().toUtf8()}) {
            for (const std::uint8_t badgeType :
                 std::array<std::uint8_t, 2>{SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE,
                                             SNOW_SERIAL_NUMBER_TYPE_SOLID_SQUARE}) {
                for (const QPainter::RenderHints hints :
                     {QPainter::RenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing),
                      QPainter::RenderHints(QPainter::Antialiasing)}) {
                    for (const qreal dpr : {1.0, 2.0}) {
                        int namespaceToken = 0;
                        snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
                        const auto direct =
                            renderSerialNumberWithFont(font, family, badgeType, dpr, false, false,
                                                       false, &namespaceToken, hints);
                        const auto directFiltered =
                            renderSerialNumberWithFont(font, family, badgeType, dpr, false, true,
                                                       false, &namespaceToken, hints);
                        const auto tiledPlain =
                            renderSerialNumberWithFont(font, family, badgeType, dpr, true, false,
                                                       false, &namespaceToken, hints);
                        const auto tiledFiltered =
                            renderSerialNumberWithFont(font, family, badgeType, dpr, true, true,
                                                       false, &namespaceToken, hints);
                        const QImage badge = serialNumberFontBadgeRegion(direct.image);
                        require(serialNumberFontBadgeRegion(directFiltered.image) == badge,
                                "a distant filter must preserve the font and exact "
                                "text-antialiasing state");
                        require(
                            serialNumberFontBadgeRegion(tiledPlain.image) == badge,
                            "the filter-free tiled entry point must preserve the incoming font");
                        if (serialNumberFontBadgeRegion(tiledFiltered.image) != badge) {
                            std::cerr << "serial font=" << font.toString().toStdString()
                                      << " item family=" << family.toStdString()
                                      << " badge type=" << static_cast<int>(badgeType)
                                      << " DPR=" << dpr
                                      << " hints=" << static_cast<unsigned int>(hints) << '\n';
                        }
                        require(serialNumberFontBadgeRegion(tiledFiltered.image) == badge,
                                "filter tiles must preserve every inherited serial-number font "
                                "attribute, exact render hints and the direct glyph placement");
                        snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
                    }
                }
            }
        }
    }
}

void retainedSerialNumberSourcesTrackFontAndRenderHints() {
    const QFont originalFont = QApplication::font();
    QFont changedFont = originalFont;
    // Spacing is outside the bucket hash; full font equality must still
    // invalidate retained pixels when it changes.
    changedFont.setLetterSpacing(QFont::AbsoluteSpacing, 3.0);
    const QPainter::RenderHints originalHints = QPainter::Antialiasing | QPainter::TextAntialiasing;
    for (const qreal dpr : {1.0, 2.0}) {
        for (const QByteArray& family : {QByteArray(), originalFont.family().toUtf8()}) {
            for (const bool changeFont : {true, false}) {
                int namespaceToken = 0;
                snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
                const auto render = [&](const QFont& font, bool tiled,
                                        QPainter::RenderHints hints) {
                    return renderSerialNumberWithFont(font, family,
                                                      SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, dpr,
                                                      tiled, true, true, &namespaceToken, hints);
                };
                const auto cold = render(originalFont, true, originalHints);
                const auto retained = render(originalFont, true, originalHints);
                require(retained.image == cold.image && retained.diagnostics.sourceTileHits > 0,
                        "unchanged serial-number fonts must reuse identical retained sources");

                // Keep both the namespace and caller-provided content key unchanged: the
                // incoming painter state is an independent dependency of the source pixels.
                const QFont& nextFont = changeFont ? changedFont : originalFont;
                const QPainter::RenderHints nextHints =
                    changeFont ? originalHints : QPainter::RenderHints{};
                const auto expected = render(nextFont, false, nextHints);
                if (changeFont) {
                    const auto original = render(originalFont, false, originalHints);
                    require(serialNumberFontBadgeRegion(original.image) !=
                                serialNumberFontBadgeRegion(expected.image),
                            "font-cache regression must exercise a visible font change");
                }
                const auto changed = render(nextFont, true, nextHints);
                if (serialNumberFontBadgeRegion(changed.image) !=
                    serialNumberFontBadgeRegion(expected.image)) {
                    std::cerr << "retained serial source after "
                              << (changeFont ? "font" : "render-hint") << " change, DPR=" << dpr
                              << " item family=" << family.toStdString() << '\n';
                }
                require(serialNumberFontBadgeRegion(changed.image) ==
                            serialNumberFontBadgeRegion(expected.image),
                        "retained serial-number sources must follow changed fonts and render "
                        "hints without stale glyphs or baselines");
                require(changed.diagnostics.sourceTileMisses > 0,
                        "changed font or render hints must rebuild dependent source tiles");
                const auto reused = render(nextFont, true, nextHints);
                require(reused.image == changed.image && reused.diagnostics.sourceTileHits > 0,
                        "rebuilt serial-number sources must be reusable with unchanged state");
                snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
            }
        }
    }
}
class PainterStateBackdropRenderer final : public SnowCanvasCustomRenderer {
  public:
    PainterStateBackdropRenderer(const QFont& font, QPainter::RenderHints hints)
        : expectedFont(font), expectedHints(hints) {}

    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override {
        ++calls;
        preservedState = preservedState && painter.font() == expectedFont &&
                         painter.renderHints() == expectedHints;
        painter.fillRect(context.viewportRect, Qt::white);
    }

    const QFont expectedFont;
    const QPainter::RenderHints expectedHints;
    int calls = 0;
    bool preservedState = true;
};

void offscreenSerialScenesPreserveExactPainterState() {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setItalic(true);
    const QPainter::RenderHints hints = QPainter::Antialiasing;
    for (bool tiled : {false, true}) {
        int namespaceToken = 0;
        PainterStateBackdropRenderer backdrop(font, hints);
        renderSerialNumberWithFont(font, {}, SNOW_SERIAL_NUMBER_TYPE_OUTLINED_CIRCLE, 1.0, tiled,
                                   true, false, &namespaceToken, hints, &backdrop);
        require(backdrop.calls > 0, "the regression must render an offscreen filter backdrop");
        require(backdrop.preservedState,
                "offscreen serial scenes must preserve the incoming font and disabled text "
                "antialiasing for custom backdrop renderers");
        snow_canvas_filter_tile_cache::invalidateNamespace(&namespaceToken);
    }
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    snow_canvas_render_diagnostics::setEnabled(true);
    if (application.arguments().contains(QStringLiteral("--simd-only"))) {
        scalarAvx2AndThreadingProduceIdenticalPixels();
        maskedKernelsMatchAcrossBackendsAndRespectBlurMemoryBound();
        penMaskRasterizersAndTailInvalidationStayDeterministic();
        adaptiveGaussianReductionAndOpaqueMaskStayValid();
        gaussianCropMatchesFullFilteringWithoutPaddedDestination();
        croppedCoverageWorkspaceAndFailurePathsStayValid();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--serial-number-font-only"))) {
        serialNumberFontsStayIdenticalAcrossDirectAndTiledRendering();
        retainedSerialNumberSourcesTrackFontAndRenderHints();
        offscreenSerialScenesPreserveExactPainterState();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--export-only"))) {
        exportWithoutRuntimeStillRendersSources();
        sourceOnlyExportMatchesDocumentSamplingOnWorkers();
        plainExportUsesDirectSourceFastPath();
        nativeFilteredExportPreservesTranslucentBackdrop();
        scaledFilteredExportMatchesPreparedBackdrop();
        mappedScaledFilteredExportPreservesTransparentGaps();
        annotatedExportUsesDirectSourceFastPath();
        runtimeExportPreservesOffscreenSourceBoundaries();
        runtimeExportUsesExactFractionalProjection();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--public-region-api-only"))) {
        publicRegionFilterApiRestrictsEffectsToTheRequestedRegion();
        publicSingleThreadedRegionFilterMatchesDefaultAndRetainsBoundedScratch();
        fullGaussianDestinationDoesNotNeedSourceCopy();
        gaussianCropMatchesFullFilteringWithoutPaddedDestination();
        gaussianCropValidatesInputsAndSharedStorage();
        regionFilterSupportPixelsMatchesGaussianPlan();
        croppedRegionFilterMatchesFullFrameRender();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--retained-filter-paint-only"))) {
        retainedFilterCopiesPreserveScratchRowPadding();
        retainedFilterTilesRenderWithoutReopeningAnActivePainter();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--rectangle-filter-outline-only"))) {
        rectangleFilterOutlineIsVisibleOnlyDuringEditing();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--background-alpha-only"))) {
        cachedFiltersPreserveTransparentBackdrops();
        filteredBackgroundIsCompositedOnce();
        emptySceneStillRendersBackgroundOnce();
        customBackdropIsRenderedOnceBelowFilters();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--sparse-filter-damage-only"))) {
        sparseSelectionDamageSkipsUntouchedInteriorFilters();
        sparseSpatialFilterDamagePreservesHalosAndRetainedPixels();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--memory-ownership-only"))) {
        filteredImagesReturnMappedStorageAfterDetaching();
        return 0;
    }
    filteredImagesReturnMappedStorageAfterDetaching();
    rectangleFilterOutlineIsVisibleOnlyDuringEditing();
    brightnessHasNeutralMidpointAndPreservesAlpha();
    publicRegionFilterApiRestrictsEffectsToTheRequestedRegion();
    publicSingleThreadedRegionFilterMatchesDefaultAndRetainsBoundedScratch();
    fullGaussianDestinationDoesNotNeedSourceCopy();
    gaussianCropMatchesFullFilteringWithoutPaddedDestination();
    gaussianCropValidatesInputsAndSharedStorage();
    regionFilterSupportPixelsMatchesGaussianPlan();
    croppedRegionFilterMatchesFullFrameRender();
    sparseSelectionDamageSkipsUntouchedInteriorFilters();
    sparseSpatialFilterDamagePreservesHalosAndRetainedPixels();
    tiledFiltersCoverFractionalDevicePixels();
    tiledRenderMatchesFullRender();
    serialNumberFontsStayIdenticalAcrossDirectAndTiledRendering();
    retainedSerialNumberSourcesTrackFontAndRenderHints();
    offscreenSerialScenesPreserveExactPainterState();
    inversionPreservesPremultipliedAlpha();
    grayscalePreservesPremultipliedAlpha();
    colorEffectStrengthHasExactEndpointsAndInterpolation();
    embossMatchesPixiFormulaAndPreservesPremultipliedAlpha();
    embossMatchesReferenceAcrossChannelDeltasAndAlpha();
    embossRenderingPathsShareOneImmutableSource();
    intensityFilterBatchingRequiresEqualNormalizedStrength(4);
    intensityFilterBatchingRequiresEqualNormalizedStrength(6);
    partialFilterRenderUsesABoundedSurface();
    uniformGaussianBlurPreservesColor();
    approximateGaussianMeetsReferenceQualityFloor();
    adaptiveGaussianReductionAndOpaqueMaskStayValid();
    mosaicIntensityDoesNotAffectTransparency();
    mosaicRenderingIsIndependentOfFilterBounds();
    maskedMosaicMatchesReferenceAcrossCoverageAndOrigins();
    nearlyAlignedMosaicMatchesPixelAlignedCoverage();
    mosaicPlanningCropsDirtyOutputAndBatchesEquivalentBlocks();
    movedFiltersMatchAFullRenderAfterDirtyRectangleUpdate();
    filteredBackgroundIsCompositedOnce();
    cachedFiltersPreserveTransparentBackdrops();
    emptySceneStillRendersBackgroundOnce();
    penFilterUsesRawRoundStrokeMaskForEveryEffect();
    penSpatialFiltersUseSingleImmutableSource();
    penFilterGeometryCacheRebuildsOnlyTheFinalChunk();
    retainedPenFilterMaskSkipsRasterAndScanOnReuse();
    penMaskRasterizersAndTailInvalidationStayDeterministic();
    sparseAndForcedDensePenFiltersMatch();
    customBackdropIsRenderedOnceBelowFilters();
    exportWithoutRuntimeStillRendersSources();
    sourceOnlyExportMatchesDocumentSamplingOnWorkers();
    plainExportUsesDirectSourceFastPath();
    nativeFilteredExportPreservesTranslucentBackdrop();
    scaledFilteredExportMatchesPreparedBackdrop();
    mappedScaledFilteredExportPreservesTransparentGaps();
    annotatedExportUsesDirectSourceFastPath();
    scalarAvx2AndThreadingProduceIdenticalPixels();
    maskedKernelsMatchAcrossBackendsAndRespectBlurMemoryBound();
    croppedCoverageWorkspaceAndFailurePathsStayValid();
    renderWorkspaceClearReleasesCanvasScratch();
    stableRendererFramesReuseOpaqueGaussianWorkspace();
    mosaicReplayRendersEveryFreeDrawChunk();
    runtimeExportPreservesOffscreenSourceBoundaries();
    runtimeExportUsesExactFractionalProjection();
    explicitRenderPlanValidatesBoundariesAndCrops();
    mixedEffectsPreservePaintOrderAcrossTiles();
    groupedFilterMasksMatchAcrossFullAndPartialPaints();
    adjacentLayerBatchesEffectsAndKeepsSparseComponents();
    distantSameEffectFiltersUseIndependentSpatialGroups();
    filterSourceCacheKeepsOverlappingZBoundariesSeparate();
    retainedFilterCopiesPreserveScratchRowPadding();
    retainedFilterTilesRenderWithoutReopeningAnActivePainter();
    penFilterHoverDrawsAPathContour();
    return 0;
}
