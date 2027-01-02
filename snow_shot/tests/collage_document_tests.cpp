// SPDX-License-Identifier: GPL-3.0-only
#include "snow_shot/presentation/collagedocument.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "../src/presentation/collage/collageresourcebudget_p.h"

#include <QCoreApplication>
#include <QColorSpace>
#include <QPainter>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace snow_shot::presentation;

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

QImage fixture(QSize size, QColor color = Qt::red) {
    QImage image(size, QImage::Format_RGBA8888);
    image.fill(color);
    image.setColorSpace(QColorSpace(QColorSpace::SRgb));
    return image;
}

QImage asymmetricFixture() {
    QImage image = fixture({3, 2});
    const std::array<QColor, 6> colors = {Qt::red,    Qt::green,   Qt::blue,
                                          Qt::yellow, Qt::magenta, Qt::cyan};
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            image.setPixelColor(x, y, colors[size_t(y) * 3 + size_t(x)]);
    return image;
}

ImageStitchingSettings customSettings(std::optional<int> count = std::nullopt) {
    ImageStitchingSettings settings;
    settings.layoutType = ImageStitchingLayoutType::Custom;
    settings.custom.count = count;
    return settings;
}

QVector<ImageStitchingSettings> automaticLayouts() {
    ImageStitchingSettings horizontal;
    horizontal.layoutType = ImageStitchingLayoutType::Horizontal;
    QVector<ImageStitchingSettings> layouts{ImageStitchingSettings{}, horizontal};
    for (const auto style : {ImageStitchingLayoutStyle::Grid, ImageStitchingLayoutStyle::Masonry})
        for (const auto direction :
             {ImageStitchingLayoutDirection::Vertical, ImageStitchingLayoutDirection::Horizontal}) {
            auto settings = customSettings(2);
            settings.custom.style = style;
            settings.custom.direction = direction;
            layouts.append(settings);
        }
    return layouts;
}

void narrowPreviewSurvivesImport() {
    QImage original = fixture({8, 4096});
    original.setDevicePixelRatio(2);
    original.setColorSpace(QColorSpace::DisplayP3);
    const QImage preview = prepareImageStitchingPreview(original);
    require(preview.size() == QSize(1, 256) && preview.devicePixelRatio() == 1 &&
                preview.colorSpace() == QColorSpace(QColorSpace::SRgb),
            "a narrow source produces a normalized preview before document admission");
    ImageStitchingDocument document;
    require(document.append(original, QStringLiteral("narrow"), preview) &&
                document.items().front().preview.constBits() == preview.constBits() &&
                document.items().front().image.constBits() == original.constBits(),
            "the document shares prepared preview and original pixels");
}

void geometry() {
    ImageStitchingDocument document;
    require(!document.layout().isValid() && document.selectedId() == 0,
            "empty document has no layout or selection");
    require(document.settings() == ImageStitchingSettings{},
            "initial settings match specification");
    const auto a = document.append(fixture({4, 2}), QStringLiteral("a"));
    document.append(fixture({2, 4}), QStringLiteral("b"));
    document.append(fixture({3, 3}), QStringLiteral("c"));
    require(document.selectedId() == a, "first import selects first image");
    auto layout = document.layout();
    require(layout.size == QSize(4, 14) && layout.rects[1] == QRect(0, 2, 4, 8),
            "uniform vertical geometry references first width");

    ImageStitchingSettings settings;
    settings.sizing = ImageStitchingSizing::Original;
    settings.border = 2;
    settings.spacing = 3;
    document.setSettings(settings);
    layout = document.layout();
    require(layout.size == QSize(8, 19), "border bands and adjacent spacing appear once");
    require(layout.rects ==
                QVector<QRect>{QRect(2, 2, 4, 2), QRect(3, 7, 2, 4), QRect(2, 14, 3, 3)},
            "original vertical images center with deterministic odd-pixel placement");

    settings.layoutType = ImageStitchingLayoutType::Horizontal;
    document.setSettings(settings);
    layout = document.layout();
    require(layout.size == QSize(19, 8) && layout.rects[0] == QRect(2, 3, 4, 2) &&
                layout.rects[1] == QRect(9, 2, 2, 4),
            "original horizontal images center vertically");

    settings.sizing = ImageStitchingSizing::Uniform;
    document.setSettings(settings);
    require(document.layout().size == QSize(17, 6) &&
                document.layout().rects[1].size() == QSize(1, 2),
            "uniform horizontal images reference first height");

    settings.border = std::numeric_limits<int>::max();
    document.setSettings(settings);
    require(!document.layout().isValid() && !document.layout().error.isEmpty(),
            "integer overflow and output limit produce an actionable layout error");
    settings.border = -1;
    document.setSettings(settings);
    require(document.settings().border == std::numeric_limits<int>::max(),
            "negative settings do not replace valid settings");

    ImageStitchingDocument single;
    QImage dpiImage = fixture({4, 2});
    dpiImage.setDevicePixelRatio(2);
    single.append(dpiImage, QStringLiteral("dpi"));
    ImageStitchingSettings singleSettings;
    singleSettings.spacing = std::numeric_limits<int>::max();
    single.setSettings(singleSettings);
    require(
        single.layout().size == QSize(4, 2) &&
            materializeImageStitchingRows(prepareImageStitchingRows(single.items(), singleSettings))
                    .size() == QSize(4, 2),
        "output pixels are DPI independent and single-image spacing cannot overflow");
}

void freeLayoutGeometryAndLifecycle() {
    ImageStitchingDocument document;
    const auto a = document.append(fixture({40, 20}), QStringLiteral("a"));
    const auto b = document.append(fixture({20, 40}), QStringLiteral("b"));
    auto settings = document.settings();
    settings.layoutType = ImageStitchingLayoutType::Free;
    settings.border = 3;
    settings.spacing = 5;
    document.setSettings(settings);
    const auto placement = [&](quint64 id) {
        return document.items()[document.indexOf(id)].freePlacement.value();
    };
    const auto world = [&](quint64 id) {
        const auto layout = document.layout();
        return QRectF(layout.imageRects[document.indexOf(id)]).translated(layout.origin);
    };
    require(document.layout().size == QSize(61, 26) && world(a) == QRectF(0, -10, 40, 20) &&
                world(b) == QRectF(45, -10, 10, 20),
            "first Free layout uses rotated reference height, list order, spacing and border");
    require(document.setFreePlacement(a, {{96, -40}, {}}),
            "move first image beyond the last list item");
    const auto c = document.append(fixture({9, 9}), QStringLiteral("c"));
    const auto d = document.append(fixture({8, 4}), QStringLiteral("d"));
    require(world(c).left() == world(a).right() + 5 && world(d).left() == world(c).right() + 5 &&
                placement(d).centerPixels.y() == -40 && world(b).left() == 45,
            "batch appends use rightmost geometry in sequence and preserve existing images");

    const auto centerB = placement(b).centerPixels;
    require(document.setFreePlacement(b, {centerB, 1.5}), "store source-relative manual scale");
    settings.sizing = ImageStitchingSizing::Original;
    document.setSettings(settings);
    require(world(b).size() == QSizeF(30, 60) && world(c).size() == QSizeF(9, 9),
            "only automatic images follow sizing mode");
    settings.sizing = ImageStitchingSizing::Uniform;
    document.setSettings(settings);
    require(document.rotate(a, true) && world(c).size() == QSizeF(40, 40) &&
                world(b).size() == QSizeF(30, 60) && placement(b).centerPixels == centerB,
            "rotating the reference changes automatic sizes around saved centers");
    const auto centerC = placement(c).centerPixels;
    require(document.swapItems(c, a) && placement(c).centerPixels == centerC &&
                world(b).size() == QSizeF(30, 60) && world(a).height() == 9 &&
                !document.reverseItems(),
            "swapping changes the reference and preserves centers and manual scale");
    require(document.rotate(b, true) && document.resetTransform(b) &&
                document.items()[document.indexOf(b)].transform.isIdentity() &&
                !placement(b).pixelsPerPixel && placement(b).centerPixels == centerB &&
                world(b).height() == 9,
            "reset restores orientation and automatic sizing at the original center");
    require(document.setFreePlacement(b, {centerB, 3.0}) &&
                document.replace(b, fixture({18, 9}), QStringLiteral("new")) &&
                placement(b).centerPixels == centerB && !placement(b).pixelsPerPixel &&
                world(b).size() == QSizeF(18, 9),
            "replacement follows sizing mode at the same center");
    require(document.remove(c) && world(b).size() == QSizeF(18, 9) &&
                placement(b).centerPixels == centerB,
            "deleting the reference retains remaining centers");
    require(document.setFreePlacement(b, {centerB, 2.0}),
            "give the hidden Free layout a manual scale");
    const auto oldLayout = document.layout();
    const auto oldItems = document.items();
    require(!document.setFreePlacement(b, {{1e11, 0}, {}}) &&
                !document.setFreePlacement(b, {centerB, std::numeric_limits<double>::infinity()}) &&
                oldLayout.imageRects == document.layout().imageRects,
            "invalid candidates leave the last admitted layout intact");
    settings.layoutType = ImageStitchingLayoutType::Custom;
    document.setSettings(settings);
    document.setOutputType(ImageStitchingOutputType::PdfDocument);
    require(document.resetTransform(b) && placement(b).pixelsPerPixel == 2.0,
            "reset in PDF mode preserves the hidden Free scale");
    document.setOutputType(ImageStitchingOutputType::StaticImage);
    settings.layoutType = ImageStitchingLayoutType::Free;
    document.setSettings(settings);
    require(document.layout().origin == oldLayout.origin &&
                document.layout().imageRects == oldLayout.imageRects &&
                oldItems[0].freePlacement == document.items()[0].freePlacement,
            "Free arrangement survives layout and output changes");
    document.setOutputType(ImageStitchingOutputType::PdfDocument);
    require(document.reverseItems(),
            "PDF permits reverse while the saved static direction is Free");
    const auto extra = document.append(fixture({1, 1}), QStringLiteral("PDF import"));
    document.setOutputType(ImageStitchingOutputType::StaticImage);
    qreal right = world(extra).left() - settings.spacing;
    bool touches = false;
    for (const auto& item : document.items()) {
        if (item.id == extra)
            continue;
        require(world(item.id).right() <= right, "hidden append is beyond all existing images");
        touches |= world(item.id).right() == right &&
                   placement(item.id).centerPixels.y() == placement(extra).centerPixels.y();
    }
    require(touches && placement(b).centerPixels == centerB,
            "images imported in PDF append to the restored Free arrangement");
}

void freeSparseCanvasAtOutputLimit() {
    ImageStitchingDocument document;
    auto settings = document.settings();
    settings.layoutType = ImageStitchingLayoutType::Free;
    settings.sizing = ImageStitchingSizing::Original;
    settings.background = Qt::transparent;
    document.setSettings(settings);
    const auto first = document.append(fixture({1, 1}), QStringLiteral("first"));
    const auto last =
        document.append(fixture({1, 1}, QColor(0, 0, 255, 128)), QStringLiteral("last"));
    const auto height = std::numeric_limits<int>::max();
    const auto center = document.items()[document.indexOf(first)].freePlacement->centerPixels;
    require(document.setFreePlacement(last, {center + QPointF(0, height - 1), {}}) &&
                document.layout().size == QSize(1, height),
            "a narrow Free canvas can reach the maximum representable height");
    require(!document.setFreePlacement(last, {center + QPointF(1, height - 1), {}}),
            "adding one column would exceed the raster budget");
    const auto rows = prepareImageStitchingRows(document.items(), settings);
    std::array<uchar, 4> pixel{};
    require(rows.isValid() && rows.readRows(height - 1, 1, 4, pixel.data(), 4) &&
                pixel == std::array<uchar, 4>{0, 0, 255, 128},
            "the last translucent pixel of a sparse canvas streams without allocating the canvas "
            "or overflowing the row index");

    const auto beforeAppend = document.layout();
    const auto overlap = document.append(fixture({1, 1}), QStringLiteral("overlap"));
    const auto withOverlap = document.layout();
    require(overlap != 0 && withOverlap.isValid() && withOverlap.size == beforeAppend.size &&
                withOverlap.origin == beforeAppend.origin &&
                withOverlap.imageRects[0] == beforeAppend.imageRects[0] &&
                withOverlap.imageRects[1] == beforeAppend.imageRects[1] &&
                withOverlap.imageRects[2] == beforeAppend.imageRects[0],
            "append falls back to the existing bounds when the normal placement is too large");

    const auto revision = document.contentRevision();
    const auto reserved = imageStitchingResourceUsage().reservedBytes;
    require(document.append(fixture({2, 1}), QStringLiteral("too wide")) == 0 &&
                !document.lastError().isEmpty() && document.items().size() == 3 &&
                document.layout().imageRects == withOverlap.imageRects &&
                document.contentRevision() == revision && document.selectedId() == first &&
                imageStitchingResourceUsage().reservedBytes == reserved,
            "an append with no valid placement leaves the document and resource budget intact");
    require(document.append(fixture({1, 1}), QStringLiteral("retry")) != 0 &&
                document.lastError().isEmpty() && document.layout().size == beforeAppend.size,
            "a rejected append does not affect the next valid placement");
}

void freeSpacingAndLayers() {
    ImageStitchingDocument document;
    auto settings = document.settings();
    settings.layoutType = ImageStitchingLayoutType::Free;
    settings.spacing = 10;
    settings.border = 2;
    settings.background = Qt::transparent;
    document.setSettings(settings);
    const auto a =
        document.append(fixture({20, 20}, QColor(255, 0, 0, 128)), QStringLiteral("bottom"));
    const auto b =
        document.append(fixture({20, 20}, QColor(0, 0, 255, 128)), QStringLiteral("middle"));
    const auto c = document.append(fixture({20, 20}, Qt::transparent), QStringLiteral("top"));
    const auto center = [&](quint64 id) {
        return document.items()[document.indexOf(id)].freePlacement->centerPixels;
    };
    document.setFreePlacement(a, {{-30, -30}, {}});
    document.setFreePlacement(b, {{-22, 30}, {}});
    document.setFreePlacement(c, {{-22, 30}, {}});
    settings.layoutType = ImageStitchingLayoutType::Horizontal;
    document.setSettings(settings);
    settings.spacing = 20;
    document.setSettings(settings);
    settings.layoutType = ImageStitchingLayoutType::Free;
    document.setSettings(settings);
    require(center(a) == QPointF(-30, -30) && center(b) == QPointF(-12, 40) &&
                center(c) == center(b),
            "spacing edited away from Free changes a 12 px overlap to 2 px and a 40 px gap to 50 "
            "px while coincident images stay together");
    settings.spacing = 0;
    document.setSettings(settings);
    require(center(b) == QPointF(-30, 20) && center(c) == center(b),
            "decreasing spacing clamps each axis at coincidence");
    document.setFreePlacement(b, {{-32, -30}, {}});
    document.setFreePlacement(c, {{-32, -30}, {}});
    const auto rows = prepareImageStitchingRows(document.items(), settings);
    const auto full = materializeImageStitchingRows(rows);
    require(full.size() == QSize(26, 24) && full.pixelColor(0, 0) == QColor(0, 0, 0, 0) &&
                full.pixelColor(2, 2) == QColor(0, 0, 255, 128) &&
                full.pixelColor(5, 5) == QColor(85, 0, 170, 192),
            "later images composite over earlier pixels in list order even when the upper layer "
            "starts farther left");
    QImage region(8, 4, QImage::Format_RGBA8888);
    require(rows.readRegion(QRect(1, 1, 8, 4), region.bytesPerLine(), region.bits(),
                            region.sizeInBytes()) &&
                region.pixelColor(4, 3) == full.pixelColor(5, 4),
            "partial reads preserve the full composition");
    require(document.swapItems(a, b), "swap layers");
    settings.background = QColor(0, 255, 0, 128);
    document.setSettings(settings);
    const auto reordered =
        materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
    const auto mixed = reordered.pixelColor(5, 5);
    require(mixed.red() > mixed.blue() && mixed.blue() > mixed.green() && mixed.alpha() == 224 &&
                reordered.pixelColor(0, 0) == settings.background &&
                materializeImageStitchingRows(rows) == full,
            "translucent backgrounds and older export snapshots retain their own stacking order");
}

void customGridGeometry() {
    ImageStitchingDocument document;
    const auto first = document.append(fixture({4, 2}), QStringLiteral("first"));
    document.append(fixture({2, 4}, Qt::blue), QStringLiteral("second"));
    document.append(fixture({3, 3}, Qt::green), QStringLiteral("third"));
    auto settings = customSettings(2);
    settings.border = 2;
    settings.spacing = 3;
    document.setSettings(settings);
    auto layout = document.layout();
    require(
        layout.size == QSize(15, 11) &&
            layout.rects ==
                QVector<QRect>{QRect(2, 2, 4, 2), QRect(10, 2, 1, 2), QRect(3, 7, 2, 2)},
        "uniform custom cells use the first image dimensions and center aspect-preserving fits");

    settings.sizing = ImageStitchingSizing::Original;
    document.setSettings(settings);
    layout = document.layout();
    require(layout.size == QSize(15, 15) &&
                layout.rects ==
                    QVector<QRect>{QRect(2, 3, 4, 2), QRect(10, 2, 2, 4), QRect(2, 9, 3, 3)},
            "original custom cells use global maximum dimensions without resizing their images");

    settings.sizing = ImageStitchingSizing::Uniform;
    settings.border = 0;
    settings.spacing = 0;
    document.setSettings(settings);
    require(document.rotate(first, true) && document.layout().size == QSize(4, 8) &&
                document.layout().rects[2] == QRect(0, 5, 2, 2),
            "rotating the uniform reference immediately updates custom cell dimensions");
    require(document.swapItems(first, document.items()[2].id) &&
                document.layout().size == QSize(6, 6),
            "custom uniform cells follow the first image after reordering");

    ImageStitchingDocument single;
    single.append(fixture({4, 2}), QStringLiteral("single"));
    settings = customSettings(std::numeric_limits<int>::max());
    settings.spacing = std::numeric_limits<int>::max();
    for (const auto style : {ImageStitchingLayoutStyle::Grid, ImageStitchingLayoutStyle::Masonry}) {
        settings.custom.style = style;
        single.setSettings(settings);
        require(single.layout().size == QSize(4, 2) && single.settings() == settings &&
                    single.layout().rects == QVector<QRect>{QRect(0, 0, 4, 2)},
                "counts are capped before allocating columns and single images have no gaps");
    }

    settings = customSettings(2);
    settings.custom.direction = ImageStitchingLayoutDirection::Horizontal;
    settings.sizing = ImageStitchingSizing::Original;
    const auto horizontal = calculateImageStitchingLayout(document.items(), settings);
    require(horizontal.size == QSize(6, 8) &&
                horizontal.rects ==
                    QVector<QRect>{QRect(0, 0, 3, 3), QRect(0, 4, 2, 4), QRect(3, 0, 2, 4)},
            "horizontal original sizing centers transformed images in maximum-size cells");
}

void customCountLifecycle() {
    for (const auto count : {1, 2, 3, 4, 5, 10, 17}) {
        ImageStitchingDocument document;
        for (int i = 0; i < count; ++i)
            document.append(fixture({1, 1}), QString::number(i));
        int initialized = 0;
        QObject::connect(&document, &ImageStitchingDocument::customCountInitialized,
                         [&] { ++initialized; });
        document.setSettings(customSettings());
        auto settings = document.settings();
        const int expected = static_cast<int>(std::ceil(std::sqrt(double(count))));
        require(settings.custom.count == expected && initialized == 1,
                "first Custom selection calculates one count from the available images");
        settings.layoutType = ImageStitchingLayoutType::Horizontal;
        document.setSettings(settings);
        document.append(fixture({2, 1}), QStringLiteral("extra"));
        settings.layoutType = ImageStitchingLayoutType::Custom;
        settings.custom.direction = ImageStitchingLayoutDirection::Horizontal;
        settings.custom.style = ImageStitchingLayoutStyle::Masonry;
        document.setSettings(settings);
        require(document.remove(document.items().front().id) &&
                    document.replace(document.items().front().id, fixture({3, 2}),
                                     QStringLiteral("new")),
                "image removal and replacement succeed");
        document.clear();
        document.append(fixture({2, 1}), QStringLiteral("after clear"));
        require(document.settings().custom.count == expected && initialized == 1 &&
                    document.layout().size == QSize(2, 1),
                "style, direction, updates and clearing preserve the configured count");
    }

    ImageStitchingDocument document;
    document.setSettings(customSettings());
    document.beginImportBatch();
    document.endImportBatch();
    require(!document.settings().custom.count, "an empty batch leaves initialization pending");
    document.beginImportBatch();
    for (int i = 0; i < 5; ++i)
        document.append(fixture({2, 1}), QString::number(i));
    require(!document.settings().custom.count && document.layout().size == QSize(2, 5),
            "progressive previews cannot commit a partial count");
    document.endImportBatch();
    require(document.settings().custom.count == 3 && document.layout().size == QSize(6, 2),
            "the first completed import invalidates the preview and initializes from all images");
    for (const int invalid : {0, -1}) {
        document.setSettings(customSettings(invalid));
        require(document.settings().custom.count == 3,
                "nonpositive counts must not replace valid settings");
    }

    ImageStitchingDocument switched;
    switched.setSettings(customSettings());
    switched.beginImportBatch();
    switched.append(fixture({1, 1}), QStringLiteral("first"));
    auto other = switched.settings();
    other.layoutType = ImageStitchingLayoutType::Horizontal;
    switched.setSettings(other);
    switched.append(fixture({1, 1}), QStringLiteral("second"));
    switched.endImportBatch();
    require(switched.settings().custom.count == 2 && switched.layout().size == QSize(2, 1),
            "the count finishes initializing after switching away during the first batch");

    ImageStitchingDocument manual;
    manual.beginImportBatch();
    manual.append(fixture({1, 1}), QStringLiteral("first"));
    manual.setSettings(customSettings());
    require(!manual.settings().custom.count, "entering Custom mid-import waits for completion");
    manual.setSettings(customSettings(1));
    manual.append(fixture({1, 1}), QStringLiteral("second"));
    manual.endImportBatch();
    require(manual.settings().custom.count == 1 && manual.layout().size == QSize(1, 2),
            "an explicit one during loading is distinct from the provisional one");
}

void masonryGeometryAndPixels() {
    const std::array<QSize, 5> sizes{QSize(4, 6), QSize(8, 4), QSize(2, 1), QSize(4, 3),
                                     QSize(3, 4)};
    const std::array<QColor, 5> colors{Qt::red, Qt::green, Qt::blue, Qt::magenta, Qt::cyan};
    for (const bool vertical : {true, false}) {
        ImageStitchingDocument document;
        for (size_t i = 0; i < sizes.size(); ++i)
            document.append(fixture(vertical ? sizes[i] : sizes[i].transposed(), colors[i]),
                            QString::number(i));
        auto settings = customSettings(2);
        settings.custom.direction = vertical ? ImageStitchingLayoutDirection::Vertical
                                             : ImageStitchingLayoutDirection::Horizontal;
        settings.custom.style = ImageStitchingLayoutStyle::Masonry;
        settings.sizing = ImageStitchingSizing::Original;
        settings.spacing = 2;
        settings.border = 1;
        settings.background = QColor(30, 70, 130, 110);
        document.setSettings(settings);
        const auto layout = document.layout();
        const QVector<QRect> expected =
            vertical ? QVector<QRect>{{1, 1, 4, 6},
                                      {7, 1, 4, 2},
                                      {7, 5, 4, 2},
                                      {1, 9, 4, 3},
                                      {7, 9, 4, 5}}
                     : QVector<QRect>{
                           {1, 1, 6, 4}, {1, 7, 2, 4}, {5, 7, 2, 4}, {9, 1, 3, 4}, {9, 7, 5, 4}};
        require(
            layout.size == (vertical ? QSize(12, 15) : QSize(15, 12)) && layout.rects == expected &&
                layout.clipRects == expected && layout.imageRects == expected,
            "Masonry uses the shortest stack including gaps, breaks ties by index and rounds once");
        const auto output =
            materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
        require(output.size() == layout.size,
                "Masonry export spans the longest stack and both borders");
        for (int y = 0; y < output.height(); ++y)
            for (int x = 0; x < output.width(); ++x) {
                auto color = settings.background;
                for (qsizetype i = 0; i < expected.size(); ++i)
                    if (expected[i].contains(x, y))
                        color = colors[static_cast<size_t>(i)];
                require(output.pixelColor(x, y) == color,
                        "export uses the preview placement, including background in all gaps");
            }
        const auto first = document.items().front().id;
        require(document.setStaticPlacement(first, {{1, -1}, 2}) &&
                    document.layout().imageRects.front() != expected.front() &&
                    document.layout().clipRects == expected &&
                    document.layout().size == layout.size,
                "cropping the first image leaves the reference and neighboring images intact");
        require(document.rotate(first, true) && document.layout().rects.front().size() ==
                                                    (vertical ? QSize(6, 4) : QSize(4, 6)),
                "rotating the first image updates the reference even after manual cropping");
        require(document.flip(first, false) && document.reverseItems() &&
                    document.layout().rects.front().size() ==
                        (vertical ? sizes.back() : sizes.back().transposed()),
                "reversing the order sets a new Masonry reference");
        require(document.swapItems(first, document.items().front().id) &&
                    document.replace(first, fixture({5, 3}), QStringLiteral("replacement")) &&
                    document.layout().rects.front().size() == QSize(5, 3) &&
                    document.settings().custom.count == 2,
                "swapping and replacing the reference recalculate layout without changing count");
    }
}

void customGridPixelsAndLimits() {
    ImageStitchingDocument document;
    document.append(fixture({2, 2}), QStringLiteral("red"));
    document.append(fixture({2, 2}, Qt::blue), QStringLiteral("blue"));
    document.append(fixture({2, 2}, Qt::green), QStringLiteral("green"));
    auto settings = customSettings(2);
    settings.border = 1;
    settings.spacing = 1;
    settings.background = QColor(20, 40, 60, 80);
    document.setSettings(settings);
    auto output = materializeImageStitchingRows(
        prepareImageStitchingRows(document.items(), document.settings()));
    require(output.size() == QSize(7, 7) && output.pixelColor(1, 1) == Qt::red &&
                output.pixelColor(4, 1) == Qt::blue && output.pixelColor(1, 4) == Qt::green &&
                output.pixelColor(4, 4) == settings.background &&
                output.pixelColor(0, 0) == settings.background &&
                output.pixelColor(3, 2) == settings.background,
            "custom export fills cells row-major and preserves background in empty cells, borders "
            "and gaps");
    document.append(fixture({2, 2}, Qt::yellow), QStringLiteral("yellow"));
    document.append(fixture({2, 2}, Qt::cyan), QStringLiteral("cyan"));
    output = materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
    require(output.size() == QSize(7, 10) && output.pixelColor(1, 4) == Qt::green &&
                output.pixelColor(4, 4) == Qt::yellow && output.pixelColor(1, 7) == Qt::cyan &&
                output.pixelColor(4, 7) == settings.background,
            "vertical Grid keeps two columns and grows down");
    settings.custom.direction = ImageStitchingLayoutDirection::Horizontal;
    document.setSettings(settings);
    const auto rows = prepareImageStitchingRows(document.items(), document.settings());
    output = materializeImageStitchingRows(rows);
    require(output.size() == QSize(10, 7) && output.pixelColor(1, 4) == Qt::blue &&
                output.pixelColor(4, 1) == Qt::green && output.pixelColor(4, 4) == Qt::yellow &&
                output.pixelColor(7, 1) == Qt::cyan &&
                output.pixelColor(7, 4) == settings.background,
            "horizontal Grid fills two rows before growing to the right");
    const qsizetype stride = qsizetype(output.width()) * 4 + 5;
    QByteArray buffer(stride * 2, '\x5a');
    require(rows.readRows(3, 2, stride, reinterpret_cast<uchar*>(buffer.data()), buffer.size()) &&
                std::memcmp(buffer.constData(), output.constScanLine(3),
                            size_t(output.width()) * 4) == 0 &&
                std::memcmp(buffer.constData() + stride, output.constScanLine(4),
                            size_t(output.width()) * 4) == 0 &&
                buffer[output.width() * 4] == '\x5a',
            "partial grid row reads cross gaps and images correctly with padded strides");

    ImageStitchingDocument fitted;
    fitted.append(fixture({4, 2}, Qt::green), QStringLiteral("reference"));
    QImage portrait = fixture({2, 4}, QColor(255, 0, 0, 128));
    portrait.setPixelColor(0, 0, QColor(0, 0, 255, 128));
    fitted.append(portrait, QStringLiteral("portrait"));
    settings = customSettings(2);
    settings.background = Qt::transparent;
    fitted.setSettings(settings);
    output =
        materializeImageStitchingRows(prepareImageStitchingRows(fitted.items(), fitted.settings()));
    require(output.size() == QSize(8, 2) && output.pixelColor(4, 0).alpha() == 0 &&
                output.pixelColor(6, 0).alpha() == 0 && output.pixelColor(5, 1).red() >= 254 &&
                output.pixelColor(5, 1).alpha() == 128,
            "fitting portrait images centers letterboxing and preserves their scaled alpha");

    ImageStitchingDocument small;
    small.append(fixture({1, 1}), QStringLiteral("small"));
    const auto rejects = [&small](ImageStitchingSettings candidate) {
        const auto layout = calculateImageStitchingLayout(small.items(), candidate);
        return !layout.isValid() && !layout.error.isEmpty();
    };
    small.append(fixture({1, 1}), QStringLiteral("second"));
    for (const auto style : {ImageStitchingLayoutStyle::Grid, ImageStitchingLayoutStyle::Masonry}) {
        settings = customSettings(std::numeric_limits<int>::max());
        settings.custom.style = style;
        settings.spacing = std::numeric_limits<int>::max();
        require(rejects(settings), "gap overflow is rejected before allocating output");
        settings.spacing = 0;
        settings.border = 30000;
        require(rejects(settings), "large borders respect the output byte limit");
        settings.border = 0;
        settings.custom.count = 0;
        require(rejects(settings), "pure layout rejects zero count");
    }
    ImageStitchingDocument narrow;
    narrow.append(fixture({1, 5}), QStringLiteral("longest"));
    narrow.append(fixture({20, 1}), QStringLiteral("short"));
    narrow.append(fixture({20, 1}), QStringLiteral("shorter"));
    settings = customSettings(2);
    settings.custom.style = ImageStitchingLayoutStyle::Masonry;
    const auto thin = calculateImageStitchingLayout(narrow.items(), settings);
    require(thin.size == QSize(2, 5) && thin.rects.back() == QRect(1, 1, 1, 1),
            "thin images have at least one pixel and the last stack need not be the longest");
    ImageStitchingDocument extreme;
    extreme.append(fixture({50000, 1}), QStringLiteral("wide"));
    extreme.append(fixture({1, 50000}), QStringLiteral("tall"));
    settings = customSettings(1);
    settings.custom.style = ImageStitchingLayoutStyle::Masonry;
    require(!calculateImageStitchingLayout(extreme.items(), settings).isValid(),
            "a scaled Masonry height exceeding the integer range fails before conversion");
}

void referenceAndManagement() {
    ImageStitchingDocument document;
    const auto a = document.append(fixture({4, 2}), QStringLiteral("a"));
    const auto b = document.append(fixture({2, 4}), QStringLiteral("b"));
    require(document.layout().size == QSize(4, 10), "initial reference is first item");
    require(document.rotate(a, true) && document.layout().size == QSize(2, 8),
            "rotating first item changes uniform reference immediately");
    require(document.swapItems(a, b) && document.items()[0].id == b &&
                document.items()[1].id == a && document.selectedId() == a,
            "swap preserves identity and selection");
    require(!document.swapItems(a, 9999) && !document.swapItems(a, a),
            "invalid and self swaps do not change ordering");
    document.resetTransform(a);
    require(document.layout().size == QSize(2, 5), "reset applies only to selected item");
    document.rotate(b, true);
    require(document.replace(b, fixture({6, 3}, Qt::blue), QStringLiteral("replacement")),
            "replacement succeeds");
    require(document.items()[0].id == b && document.items()[0].transform.isIdentity() &&
                document.layout().size == QSize(6, 6),
            "replacement preserves position, resets transform, and changes first reference");
    const auto oldKey = document.items()[0].image.cacheKey();
    require(!document.replace(b, {}, QStringLiteral("failed")) &&
                document.items()[0].image.cacheKey() == oldKey,
            "failed replacement keeps original item intact");
    require(document.remove(b) && document.layout().size == QSize(4, 2),
            "deleting first item changes reference");
    require(document.remove(a) && !document.layout().isValid() && document.selectedId() == 0,
            "deleting final image produces empty state");
    require(document.append({}, QStringLiteral("failed")) == 0 && !document.lastError().isEmpty(),
            "failed import is reported without adding an item");
    const auto duplicate = fixture({2, 2});
    const auto first = document.append(duplicate, QStringLiteral("duplicate"));
    const auto second = document.append(duplicate, QStringLiteral("duplicate"));
    require(first != second && document.items().size() == 2,
            "repeated source images remain independent collection items");
    document.clear();
    require(document.items().isEmpty() && document.selectedId() == 0,
            "clear resets collection and selection");
}

void transformations() {
    ImageStitchingDocument document;
    const QImage source = asymmetricFixture();
    const auto id = document.append(source, QStringLiteral("source"));
    const auto sourceKey = source.cacheKey();
    auto output = [&] {
        ImageStitchingSettings settings;
        settings.sizing = ImageStitchingSizing::Original;
        return materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
    };
    document.rotate(id, true);
    QImage rotated = output();
    require(rotated.size() == QSize(2, 3) && rotated.pixelColor(1, 0) == Qt::red &&
                rotated.pixelColor(0, 0) == Qt::yellow && rotated.pixelColor(1, 2) == Qt::blue,
            "clockwise quarter-turn is exact");
    document.flip(id, true);
    QImage flipped = output();
    require(flipped.pixelColor(0, 0) == Qt::red && flipped.pixelColor(1, 0) == Qt::yellow,
            "horizontal flip uses current visual orientation");
    document.flip(id, false);
    flipped = output();
    require(flipped.pixelColor(0, 2) == Qt::red && flipped.pixelColor(1, 2) == Qt::yellow,
            "vertical flip uses current visual orientation");
    document.resetTransform(id);
    require(output() == source, "reset restores source pixel order");
    document.rotate(id, false);
    rotated = output();
    require(rotated.pixelColor(0, 0) == Qt::blue && rotated.pixelColor(1, 0) == Qt::cyan,
            "counterclockwise quarter-turn is exact");
    document.rotate(id, true);
    require(output() == source && document.items()[0].image.cacheKey() == sourceKey,
            "inverse rotations restore transform without altering original pixels");
    require(transformedPreview(document.items()[0]).size() == source.size(),
            "small previews reflect current transform");
    ImageStitchingItem large;
    large.image = fixture({400, 300});
    large.transform = QTransform(0, 1, -1, 0, 0, 0);
    require(transformedPreview(large).size() == QSize(192, 256),
            "missing previews derive bounded images before transforming");
}

void transformedRowsPreserveNativePixelsAndBoundMemory() {
    const std::array<QTransform, 8> transforms{QTransform{},
                                               QTransform(0, 1, -1, 0, 0, 0),
                                               QTransform(-1, 0, 0, -1, 0, 0),
                                               QTransform(0, -1, 1, 0, 0, 0),
                                               QTransform(-1, 0, 0, 1, 0, 0),
                                               QTransform(1, 0, 0, -1, 0, 0),
                                               QTransform(0, 1, 1, 0, 0, 0),
                                               QTransform(0, -1, -1, 0, 0, 0)};
    QImage colors(257, 129, QImage::Format_RGBA8888);
    for (int y = 0; y < colors.height(); ++y)
        for (int x = 0; x < colors.width(); ++x)
            colors.setPixelColor(x, y,
                                 QColor(x % 256, y % 256, (x * 7 + y * 11) % 256,
                                        (x + y) % 4 == 0   ? 0
                                        : (x + y) % 4 == 1 ? 127
                                                           : 255));
    colors.setColorSpace(QColorSpace(QColorSpace::DisplayP3));
    ImageStitchingSettings settings;
    settings.sizing = ImageStitchingSizing::Original;
    settings.background = Qt::transparent;
    for (const auto format :
         {QImage::Format_RGBA8888, QImage::Format_ARGB32_Premultiplied, QImage::Format_RGB32,
          QImage::Format_RGB888, QImage::Format_RGBA64_Premultiplied, QImage::Format_Grayscale16,
          QImage::Format_Indexed8, QImage::Format_Mono}) {
        const auto source = colors.convertToFormat(format);
        for (const auto& transform : transforms) {
            const auto native = snowCanvasTransformImage(source, transform);
            QVector<ImageStitchingItem> expectedItems{{1, 1, native, {}, {}, {}, {}, {}}};
            QVector<ImageStitchingItem> actualItems{{1, 1, source, {}, transform, {}, {}, {}}};
            const auto expected =
                materializeImageStitchingRows(prepareImageStitchingRows(expectedItems, settings));
            auto rows = prepareImageStitchingRows(actualItems, settings);
            require(rows.isValid() && materializeImageStitchingRows(rows) == expected,
                    "bounded transforms preserve native orientation, alpha and ICC pixels");
            const qsizetype stride = qsizetype(rows.size.width()) * 4 + 12;
            QByteArray storage(stride * 3, char(0x5a));
            for (const int first : {0, 63, 64, rows.size.height() - 3, 17}) {
                require(rows.readRows(first, 3, stride, reinterpret_cast<uchar*>(storage.data()),
                                      storage.size()),
                        "transformed rows support padded and nonsequential reads");
                for (int row = 0; row < 3; ++row) {
                    require(std::memcmp(storage.constData() + row * stride,
                                        expected.constScanLine(first + row),
                                        size_t(expected.width()) * 4) == 0,
                            "random transformed row pixels match native reference");
                    for (qsizetype x = expected.width() * 4; x < stride; ++x)
                        require(storage[row * stride + x] == char(0x5a),
                                "transformed row reads leave destination padding untouched");
                }
            }
        }
    }
    auto highDpiSource = colors;
    highDpiSource.setDevicePixelRatio(2);
    const auto highDpiKey = highDpiSource.cacheKey();
    for (const auto& transform : transforms) {
        const auto native = snowCanvasTransformImage(highDpiSource, transform);
        const QVector<ImageStitchingItem> expectedItems{{1, 1, native, {}, {}, {}, {}, {}}};
        const QVector<ImageStitchingItem> actualItems{
            {1, 1, highDpiSource, {}, transform, {}, {}, {}}};
        const auto expected =
            materializeImageStitchingRows(prepareImageStitchingRows(expectedItems, settings));
        const auto actual =
            materializeImageStitchingRows(prepareImageStitchingRows(actualItems, settings));
        require(!actual.isNull() && actual == expected && native.devicePixelRatio() == 2 &&
                    highDpiSource.cacheKey() == highDpiKey,
                "high-DPI transforms preserve native fallback pixels and source metadata");
    }
    const auto baseline = imageStitchingResourceUsage().reservedBytes;
    {
        ImageStitchingDocument document;
        for (int i = 0; i < 12; ++i) {
            const auto id = document.append(fixture({1024, 1024}), QString::number(i));
            require(id != 0 && document.rotate(id, true), "large transform fixture admission");
        }
        const auto owned = imageStitchingResourceUsage().reservedBytes;
        auto rows = prepareImageStitchingRows(document.items(), settings);
        require(rows.isValid() &&
                    imageStitchingResourceUsage().reservedBytes - owned < 32 * 1024 * 1024,
                "export retains bounded transform caches rather than all rotated rasters");
        document.clear();
        QByteArray row(rows.size.width() * 4, Qt::Uninitialized);
        require(rows.readRows(rows.size.height() - 1, 1, row.size(),
                              reinterpret_cast<uchar*>(row.data()), row.size()),
                "bounded transform readers retain originals after document clear");
    }
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "bounded transform resources retire with the final reader");
}

void regionReadsAndLazyResize(bool manualPlacement = false) {
    ImageStitchingDocument document;
    const auto first = document.append(asymmetricFixture(), QStringLiteral("first"));
    document.append(fixture({7, 5}, QColor(20, 100, 200, 128)), QStringLiteral("resized"));
    document.append(fixture({4, 9}, QColor(100, 20, 60, 0)), QStringLiteral("transparent"));
    require(document.rotate(first, true), "region rotation fixture");
    if (manualPlacement) {
        document.setStaticPlacement(first, {{1, -1}, 3});
        document.setStaticPlacement(document.items()[1].id, {{-2, 1}, .75});
    }
    for (auto settings : automaticLayouts()) {
        settings.border = 2;
        settings.spacing = 3;
        for (const auto background :
             {QColor(Qt::transparent), QColor(70, 30, 90, 128), QColor(Qt::white)}) {
            settings.background = background;
            auto rows = prepareImageStitchingRows(document.items(), settings);
            const auto full = materializeImageStitchingRows(rows);
            require(!full.isNull() && rows.readRegion &&
                        rows.isKnownOpaque == (background.alpha() == 255),
                    "collage regions expose a structurally valid opacity guarantee");
            const std::array<QRect, 4> regions{QRect(0, 0, 1, 1),
                                               QRect(1, 1, full.width() - 2, full.height() - 2),
                                               QRect(full.width() - 2, full.height() - 2, 2, 2),
                                               QRect(full.width() / 2, 0, 1, full.height())};
            for (const auto& region : regions) {
                const qsizetype stride = region.width() * 4 + 7;
                QByteArray storage(stride * region.height(), char(0x5a));
                require(rows.readRegion(region, stride, reinterpret_cast<uchar*>(storage.data()),
                                        storage.size()),
                        "native region read succeeds across borders, gaps and scaled items");
                for (int y = 0; y < region.height(); ++y) {
                    require(std::memcmp(storage.constData() + y * stride,
                                        full.constScanLine(region.top() + y) + region.left() * 4,
                                        size_t(region.width()) * 4) == 0,
                            "native region matches full composition without alpha changes");
                    for (qsizetype x = region.width() * 4; x < stride; ++x)
                        require(storage[y * stride + x] == char(0x5a),
                                "native regions preserve destination padding");
                }
            }
            uchar storage[4]{};
            require(!rows.readRegion({}, 0, storage, 0) &&
                        !rows.readRegion(QRect(-1, 0, 1, 1), 4, storage, 4) &&
                        !rows.readRegion(QRect(full.width(), 0, 1, 1), 4, storage, 4) &&
                        !rows.readRegion(QRect(0, 0, 1, 1), 3, storage, 4),
                    "invalid native regions fail before arithmetic or pixel access");
            const auto& image = document.items().front().image;
            const auto unchanged = image.copy();
            require(!rows.readRegion(QRect(0, 0, 1, 1), 4, const_cast<uchar*>(image.constBits()),
                                     image.sizeInBytes()) &&
                        image == unchanged,
                    "aliased native regions fail without modifying immutable originals");
            auto* wrapped =
                reinterpret_cast<uchar*>(std::numeric_limits<std::uintptr_t>::max() - 1);
            require(!rows.readRegion(QRect(0, 0, 1, 1), 4, wrapped, 4),
                    "wrapped destination addresses fail before background fills");
        }
    }
    if (manualPlacement)
        return;
    {
        ImageStitchingSettings settings;
        settings.sizing = ImageStitchingSizing::Original;
        settings.background = QColor(0, 0, 255, 128);
        auto oldRows = prepareImageStitchingRows(document.items(), settings);
        const auto oldPixels = materializeImageStitchingRows(oldRows);
        require(document.replace(first, fixture({3, 2}, QColor(255, 0, 0, 128)),
                                 QStringLiteral("replacement")),
                "replace an original whose opacity was cached");
        const auto replaced =
            materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
        const auto topLeft =
            calculateImageStitchingLayout(document.items(), settings).rects.front().topLeft();
        require(replaced.pixelColor(topLeft) == QColor(170, 0, 85, 192) &&
                    materializeImageStitchingRows(oldRows) == oldPixels,
                "replacement invalidates opacity while older export snapshots remain unchanged");
    }
    const auto baseline = imageStitchingResourceUsage().reservedBytes;
    {
        ImageStitchingDocument large;
        for (int index = 0; index < 12; ++index)
            require(large.append(fixture(index == 0 ? QSize(1024, 1024) : QSize(2048, 1024)),
                                 QString::number(index)) != 0,
                    "large uniform resize fixture admission");
        const auto owned = imageStitchingResourceUsage().reservedBytes;
        auto rows = prepareImageStitchingRows(large.items(), ImageStitchingSettings{});
        require(rows.isValid() &&
                    imageStitchingResourceUsage().reservedBytes - owned < 32 * 1024 * 1024,
                "uniform export retains plans and tiles rather than every resized raster");
        large.clear();
        QByteArray storage(4, Qt::Uninitialized);
        require(rows.readRegion(QRect(0, rows.size.height() - 1, 1, 1), 4,
                                reinterpret_cast<uchar*>(storage.data()), storage.size()),
                "lazy resized rows survive document clear");
    }
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "lazy resize plans, tiles and reservations retire together");
}

void alphaAndRowReads() {
    ImageStitchingDocument document;
    QImage image = fixture({2, 2}, QColor(255, 0, 0, 128));
    image.setPixelColor(1, 1, Qt::transparent);
    document.append(image, QStringLiteral("alpha"));
    ImageStitchingSettings settings;
    settings.border = 1;
    settings.background = QColor(0, 0, 255, 128);
    document.setSettings(settings);
    QString error;
    const auto rows = prepareImageStitchingRows(document.items(), settings, {}, &error);
    require(rows.isValid() && rows.backingImage.isNull() && error.isEmpty(),
            "export returns an immutable row source without materializing full output");
    const QImage output = materializeImageStitchingRows(rows);
    require(output.size() == QSize(4, 4) && output.pixelColor(0, 0) == settings.background,
            "outer band retains semitransparent background");
    const QColor color = output.pixelColor(1, 1);
    require(color.red() == 170 && color.blue() == 85 && color.alpha() == 192,
            "straight alpha composition retains semitransparency");
    require(output.pixelColor(2, 2) == settings.background,
            "fully transparent source reveals background");

    const qsizetype stride = output.width() * 4 + 7;
    QByteArray buffer(stride * output.height(), '\x5a');
    require(rows.readRows(1, 2, stride, reinterpret_cast<uchar*>(buffer.data()), buffer.size()),
            "arbitrary multi-row reads accept padded strides");
    require(std::memcmp(buffer.constData(), output.constScanLine(1), size_t(output.width()) * 4) ==
                    0 &&
                std::memcmp(buffer.constData() + stride, output.constScanLine(2),
                            size_t(output.width()) * 4) == 0 &&
                buffer[output.width() * 4] == '\x5a',
            "partial reads match whole output and leave padding untouched");
    require(
        !rows.readRows(-1, 1, stride, reinterpret_cast<uchar*>(buffer.data()), buffer.size()) &&
            !rows.readRows(3, 2, stride, reinterpret_cast<uchar*>(buffer.data()), buffer.size()) &&
            !rows.readRows(0, 2, stride, reinterpret_cast<uchar*>(buffer.data()), 1),
        "invalid destination ranges are rejected safely");
    require(materializeImageStitchingRows(rows, 1).isNull(),
            "test materializer obeys explicit allocation limit");

    settings.background = Qt::transparent;
    const QImage transparent =
        materializeImageStitchingRows(prepareImageStitchingRows(document.items(), settings));
    require(transparent.pixelColor(1, 1) == image.pixelColor(0, 0) &&
                transparent.pixelColor(0, 0).alpha() == 0,
            "transparent backgrounds preserve source alpha");
}

void importReservationCanTransferStorage() {
    const auto usage = [] { return imageStitchingResourceUsage().reservedBytes; };
    const auto baseline = usage();
    auto aggregate = reserveImageStitchingImport(1024);
    require(aggregate && !aggregate->splitOff(-1) && !aggregate->splitOff(0) &&
                !aggregate->splitOff(1025) && usage() == baseline + 1024,
            "invalid transfers leave the admission intact");
    auto first = aggregate->splitOff(384);
    require(first && !aggregate->splitOff(641) && usage() == baseline + 1024,
            "a split transfers existing bytes without double charging them");
    auto second = aggregate->splitOff(640);
    require(second && aggregate->resize(128) && usage() == baseline + 1152,
            "a fully transferred reservation can admit new work");
    aggregate.reset();
    first.reset();
    require(usage() == baseline + 640, "independent owners release only their own bytes");
    second.reset();
    require(usage() == baseline, "all transferred storage is released");
}

void snapshotsAndResources() {
    const qint64 baseline = imageStitchingResourceUsage().reservedBytes;
    QVector<ImageStitchingItem> snapshot;
    {
        ImageStitchingDocument first;
        ImageStitchingDocument second;
        first.append(fixture({20, 10}), QStringLiteral("first"));
        second.append(fixture({10, 20}), QStringLiteral("second"));
        auto settings = first.settings();
        settings.layoutType = ImageStitchingLayoutType::Horizontal;
        first.setSettings(settings);
        first.rotate(first.items()[0].id, true);
        require(second.settings().layoutType == ImageStitchingLayoutType::Vertical &&
                    second.items()[0].transform.isIdentity(),
                "document editing and settings remain independent");
        snapshot = first.items();
    }
    require(imageStitchingResourceUsage().reservedBytes > baseline,
            "snapshots retain source memory admission after window destruction");
    auto rows = prepareImageStitchingRows(snapshot, ImageStitchingSettings{});
    snapshot.clear();
    require(rows.isValid() && imageStitchingResourceUsage().reservedBytes > baseline &&
                !materializeImageStitchingRows(rows).isNull(),
            "prepared rows keep snapshot source storage and reservations alive");
    rows = {};
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "last reader retirement releases all resource reservations");

    QString error;
    auto reservation = reserveImageStitchingImport(1, &error);
    require(reservation && reservation->resize(2, &error), "import reservation can grow");
    require(reservation->resize(qint64{513} * 1024 * 1024, &error),
            "import rasters are not charged to the smaller painting scratch pool");
    require(!reservation->resize(imageStitchingResourceUsage().limitBytes + 1, &error) &&
                !error.isEmpty(),
            "imports still enforce the shared memory budget");
    reservation.reset();
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "rejected reservation growth retains and later releases prior admission");

    ImageStitchingDocument document;
    document.append(fixture({2, 2}), QStringLiteral("cancel"));
    std::atomic_bool cancel{true};
    require(!prepareImageStitchingRows(
                 document.items(), document.settings(), [&] { return cancel.load(); }, &error)
                    .isValid() &&
                !error.isEmpty(),
            "already cancelled preparation returns clear failure");
    cancel.store(false);
    auto cancellable = prepareImageStitchingRows(
        document.items(), document.settings(), [&] { return cancel.load(); }, &error);
    cancel.store(true);
    require(materializeImageStitchingRows(cancellable).isNull(),
            "row production honors cancellation");
    require(!reserveImageStitchingClipboard({2000000, 1000000}, &error) && !error.isEmpty(),
            "clipboard resource limits fail before native allocations");

    const auto small = estimateImageStitchingClipboard({1, 2});
    require(small.isValid(),
            "small clipboard estimates are independent of current available memory");
#ifdef Q_OS_WIN
    require(small.dibBytes == 8 && small.rowScratchBytes == 8 &&
                small.bytes == qint64{64} * 1024 * 1024 + 32,
            "clipboard estimate includes padded DIB stride, both PNG representations, and scratch");
    const auto wide = estimateImageStitchingClipboard({384000, 2160});
    require(wide.isValid() && wide.rowScratchBytes == qint64{384000} * 4 * 64 &&
                wide.dibBytes == qint64{384000} * 3 * 2160 &&
                wide.bytes ==
                    qint64{384000} * 2160 * 11 + wide.rowScratchBytes + qint64{64} * 1024 * 1024,
            "horizontal stress admission includes the complete 64-row native scratch buffer");
    require(!estimateImageStitchingClipboard({449350, 3840}).isValid(),
            "mixed horizontal stress output is rejected before overflowing native DIB capacity");
#else
    require(small.dibBytes == 0 && small.rowScratchBytes == 0 &&
                small.bytes == qint64{64} * 1024 * 1024 + 8,
            "non-Windows clipboard estimates cover PNG preparation without a native DIB");
#endif
    require(!estimateImageStitchingClipboard({}).isValid() &&
                !estimateImageStitchingClipboard({-1, 2}).isValid() &&
                !estimateImageStitchingClipboard({std::numeric_limits<int>::max(), 1}).isValid(),
            "clipboard dimension and stride bounds reject invalid sizes without allocating");
}

void capturedImagesAdmitMemoryBeforePaintingAndOwnTheirReservation() {
    const qint64 baseline = imageStitchingResourceUsage().reservedBytes;
    int captures = 0;
    const auto capture = [&] {
        ++captures;
        return fixture({3, 2});
    };
    QString error;
    require(captureImageStitchingImage({65536, 32769}, capture, &error).isNull() && captures == 0 &&
                !error.isEmpty(),
            "oversized captures fail before calling the rasterizer");
    auto occupied = image_stitching_detail::reserveWorking(qint64{512} * 1024 * 1024);
    require(occupied != nullptr, "occupy the shared painting budget without allocating pixels");
    require(captureImageStitchingImage({3, 2}, capture, &error).isNull() && captures == 0 &&
                !error.isEmpty(),
            "memory-limited captures fail before calling the rasterizer");
    occupied.reset();
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "rejected captures leave no reservations behind");

    const uchar* capturedPixels = nullptr;
    QImage captured = captureImageStitchingImage(
        {3, 2},
        [&] {
            QImage pixels = fixture({3, 2}, QColor(50, 100, 150, 96));
            pixels.setDevicePixelRatio(2);
            pixels.setDotsPerMeterX(1234);
            pixels.setDotsPerMeterY(5678);
            pixels.setOffset({7, 9});
            pixels.setText(QStringLiteral("description"), QStringLiteral("captured image"));
            capturedPixels = pixels.constBits();
            return pixels;
        },
        &error);
    require(!captured.isNull() && error.isEmpty() && captured.constBits() == capturedPixels &&
                captured.colorSpace() == QColorSpace(QColorSpace::SRgb) &&
                captured.devicePixelRatio() == 2 && captured.dotsPerMeterX() == 1234 &&
                captured.dotsPerMeterY() == 5678 && captured.offset() == QPoint(7, 9) &&
                captured.text(QStringLiteral("description")) == QStringLiteral("captured image") &&
                captured.pixelColor(1, 1) == QColor(50, 100, 150, 96) &&
                imageStitchingResourceUsage().reservedBytes == baseline + captured.sizeInBytes(),
            "captured pixels own their admission without copying or losing image metadata");
    QImage queuedCopy = captured;
    captured = {};
    require(imageStitchingResourceUsage().reservedBytes == baseline + queuedCopy.sizeInBytes(),
            "a queued image copy keeps its raster accounted for");
    occupied = image_stitching_detail::reserveWorking(qint64{512} * 1024 * 1024);
    require(occupied != nullptr, "retained captures do not occupy the temporary painting budget");
    occupied.reset();
    queuedCopy = {};
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "the last image reader releases the captured raster reservation");
    require(captureImageStitchingImage(
                {3, 2}, [] { return QImage{}; }, &error)
                    .isNull() &&
                !error.isEmpty() && imageStitchingResourceUsage().reservedBytes == baseline,
            "failed rasterization releases both retained and working reservations");
    require(imageStitchingImageImportBytes({8000, 8000}, &error) == 512'000'000 &&
                error.isEmpty() && imageStitchingImageImportBytes({}, &error) == 0 &&
                !error.isEmpty(),
            "capture and import share inclusive pixel limits and reject invalid dimensions");
    require(imageStitchingImageImportBytes({2048, 32769}, &error) == qint64{2048} * 32769 * 8 &&
                error.isEmpty(),
            "scrolling imports above 64 million pixels reserve both raster and preparation bytes");
    require(imageStitchingImageImportBytes({65536, 32768}, &error) ==
                    qint64{16} * 1024 * 1024 * 1024 &&
                error.isEmpty() && imageStitchingImageImportBytes({65536, 32769}, &error) == 0 &&
                !error.isEmpty(),
            "image imports use the inclusive 8 GiB raster ceiling");
    require(imageStitchingImageImportBytes({std::numeric_limits<int>::max(), 1}, &error) == 0 &&
                !error.isEmpty(),
            "imports reject dimensions that cannot be represented by the image bridge");
}

void staticPlacementGeometryAndLifecycle() {
    for (auto settings : automaticLayouts()) {
        for (const auto sizing : {ImageStitchingSizing::Original, ImageStitchingSizing::Uniform}) {
            ImageStitchingDocument document;
            const auto first = document.append(fixture({80, 40}), QStringLiteral("first"));
            const auto second =
                document.append(fixture({40, 80}, Qt::blue), QStringLiteral("second"));
            settings.sizing = sizing;
            settings.border = 4;
            settings.spacing = 6;
            document.setSettings(settings);
            const auto automatic = document.layout();
            const auto revision = document.contentRevision();
            const auto original = document.items()[0].image.cacheKey();
            int changes = 0;
            QObject::connect(&document, &ImageStitchingDocument::staticPlacementChanged, &document,
                             [&](quint64) { ++changes; });
            const ImageStitchingStaticPlacement placement{{3, -2}, .5};
            require(document.setStaticPlacement(first, placement), "static placement is admitted");
            const auto placed = document.layout();
            require(placed.size == automatic.size && placed.rects == automatic.rects &&
                        placed.clipRects == automatic.clipRects &&
                        placed.imageRects[0].size() == QSize(40, 20) &&
                        QRectF(placed.imageRects[0]).center() ==
                            QRectF(placed.clipRects[0]).center() + QPointF(3, -2) &&
                        placed.imageRects[1] == automatic.imageRects[1] && changes == 1 &&
                        document.contentRevision() == revision &&
                        document.items()[0].image.cacheKey() == original,
                    "manual edits affect only placed bounds, never slots, neighbors or source "
                    "revisions");
            require(!document.setStaticPlacement(first, placement) && changes == 1,
                    "unchanged placement emits no notification");
            document.setOutputType(ImageStitchingOutputType::PdfDocument);
            auto pdf = document.pdfSettings();
            pdf.page.margins.setTop(pdf.page.margins.top() + 1);
            document.setPdfSettings(pdf);
            document.setOutputType(ImageStitchingOutputType::StaticImage);
            settings.background = Qt::transparent;
            document.setSettings(settings);
            require(document.items()[0].staticPlacement == placement,
                    "mode, PDF geometry and background changes preserve static placement");
            document.rotate(first, true);
            require(document.layout().imageRects[0].size() == QSize(20, 40) &&
                        document.items()[0].staticPlacement == placement,
                    "rotation preserves manual source scale and center offset");
            document.flip(first, true);
            require(document.items()[0].staticPlacement == placement, "flip preserves placement");
            document.resetTransform(first);
            require(document.items()[0].staticPlacement == ImageStitchingStaticPlacement{} &&
                        document.layout().imageRects == automatic.imageRects,
                    "reset restores orientation and automatic placement");
            document.setStaticPlacement(first, placement);
            document.resetTransform(first);
            require(document.items()[0].staticPlacement == ImageStitchingStaticPlacement{},
                    "reset clears placement even when orientation is already identity");
            document.setStaticPlacement(first, placement);
            document.swapItems(first, second);
            require(document.items()[1].staticPlacement == ImageStitchingStaticPlacement{},
                    "swapping clears the affected placement");
            document.setStaticPlacement(first, placement);
            settings.spacing += 1;
            document.setSettings(settings);
            require(document.items()[1].staticPlacement == ImageStitchingStaticPlacement{},
                    "layout geometry edits restore automatic placements");
            document.setStaticPlacement(first, placement);
            document.replace(first, fixture({80, 40}), QStringLiteral("replacement"));
            require(document.items()[1].staticPlacement == ImageStitchingStaticPlacement{},
                    "replacement clears placement");
            for (const qreal invalid : {qreal(0), qreal(-1), std::numeric_limits<qreal>::infinity(),
                                        std::numeric_limits<qreal>::quiet_NaN(), qreal(1e20)}) {
                require(!document.setStaticPlacement(first, {{}, invalid}),
                        "invalid and unrepresentable scales are rejected");
            }
            require(!document.setStaticPlacement(first, {{1e20, 0}, 1}) &&
                        !document.setStaticPlacement(999, placement),
                    "invalid offsets and unknown IDs are rejected");
        }
    }
}

void staticPlacementPixelsAndRegions() {
    const auto baseline = imageStitchingResourceUsage().reservedBytes;
    {
        ImageStitchingDocument document;
        const auto first =
            document.append(fixture({40, 20}, QColor(255, 0, 0, 128)), QStringLiteral("alpha"));
        document.append(fixture({40, 20}, Qt::blue), QStringLiteral("neighbor"));
        const auto output = [&] {
            return materializeImageStitchingRows(
                prepareImageStitchingRows(document.items(), document.settings()));
        };
        document.setStaticPlacement(first, {{}, .5});
        auto pixels = output();
        require(pixels.size() == QSize(40, 40) && pixels.pixelColor(0, 0) == Qt::white &&
                    pixels.pixelColor(20, 10) == QColor(255, 127, 127) &&
                    pixels.pixelColor(20, 30) == Qt::blue,
                "shrink exposes background and composites source alpha exactly once");
        document.setStaticPlacement(first, {{10, 0}, 2});
        pixels = output();
        require(pixels.pixelColor(0, 0) == QColor(255, 127, 127) &&
                    pixels.pixelColor(39, 19) == QColor(255, 127, 127) &&
                    pixels.pixelColor(20, 20) == Qt::blue,
                "enlarged images are clipped before the neighboring slot");
        auto settings = document.settings();
        settings.background = Qt::transparent;
        document.setSettings(settings);
        document.setStaticPlacement(first, {{20, 0}, 1});
        const auto rows = prepareImageStitchingRows(document.items(), document.settings());
        pixels = materializeImageStitchingRows(rows);
        require(pixels.pixelColor(19, 10).alpha() == 0 &&
                    pixels.pixelColor(20, 10) == QColor(255, 0, 0, 128),
                "translation crops the source and leaves transparent whitespace");
        const QRect region(16, 7, 12, 21);
        QImage partial(region.size(), QImage::Format_RGBA8888);
        partial.setColorSpace(pixels.colorSpace());
        require(
            rows.readRegion(region, partial.bytesPerLine(), partial.bits(),
                            partial.sizeInBytes()) &&
                partial == pixels.copy(region),
            "partial regions crossing cropped content, whitespace and neighbors match full export");
        document.setStaticPlacement(first, {{100, 100}, 1});
        pixels = output();
        require(pixels.pixelColor(20, 10).alpha() == 0 && pixels.pixelColor(20, 30) == Qt::blue,
                "an image wholly outside its slot exports only the remaining composition");
        require(materializeImageStitchingRows(rows).pixelColor(20, 10) == QColor(255, 0, 0, 128),
                "prepared output owns an immutable placement snapshot");

        // Asymmetric colors catch source-offset errors in both opaque and blending paths.
        for (const auto background : {QColor(Qt::white), QColor(Qt::transparent)}) {
            ImageStitchingDocument colors;
            colors.append(asymmetricFixture(), QStringLiteral("colors"));
            auto config = colors.settings();
            config.background = background;
            colors.setSettings(config);
            colors.setStaticPlacement(colors.selectedId(), {{1, 0}, 1});
            const auto result =
                materializeImageStitchingRows(prepareImageStitchingRows(colors.items(), config));
            require(result.pixelColor(1, 0) == Qt::red && result.pixelColor(2, 0) == Qt::green &&
                        result.pixelColor(1, 1) == Qt::yellow &&
                        result.pixelColor(2, 1) == Qt::magenta,
                    "cropped row readers retain the correct source origin");
        }
    }
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "placement row resources retire with their readers");
}

void enlargedPlacementUsesBoundedRowsAndPreview() {
    const auto baseline = imageStitchingResourceUsage().reservedBytes;
    {
        ImageStitchingDocument document;
        const auto id = document.append(fixture({3000, 1800}, Qt::red), QStringLiteral("large"));
        require(document.setStaticPlacement(id, {{100, -20}, 4}), "large placement is admitted");
        const auto owned = imageStitchingResourceUsage().reservedBytes;
        auto rows = prepareImageStitchingRows(document.items(), document.settings());
        require(rows.isValid() &&
                    imageStitchingResourceUsage().reservedBytes - owned < 32 * 1024 * 1024,
                "an enlarged virtual image uses bounded plans and tiles instead of a full scaled "
                "raster");
        uchar pixel[4]{};
        require(rows.readRegion(QRect(0, 0, 1, 1), 4, pixel, 4) && pixel[0] == 255 &&
                    pixel[3] == 255 && rows.readRegion(QRect(2999, 1799, 1, 1), 4, pixel, 4) &&
                    pixel[0] == 255,
                "cropped lazy rows cover both output edges without materializing overflow");
        require(!rows.previewImage.isNull() && rows.previewImage.pixelColor(0, 0) == Qt::red,
                "large export preview hints apply enlarged placement and clipping");
        document.setStaticPlacement(id, {{}, .5});
        auto smaller = prepareImageStitchingRows(document.items(), document.settings());
        require(!smaller.previewImage.isNull() &&
                    smaller.previewImage.pixelColor(0, 0) == Qt::white &&
                    smaller.previewImage.pixelColor(smaller.previewImage.width() / 2,
                                                    smaller.previewImage.height() / 2) == Qt::red,
                "large export preview hints show the same shrink whitespace as native rows");
        bool cancelled = false;
        auto cancellable = prepareImageStitchingRows(document.items(), document.settings(),
                                                     [&] { return cancelled; });
        cancelled = true;
        require(!cancellable.readRegion(QRect(0, 0, 1, 1), 4, pixel, 4),
                "placed row readers honor cancellation before accessing pixels");
    }
    require(imageStitchingResourceUsage().reservedBytes == baseline,
            "all placed preview and export reservations retire");
}

void scalingAndLargeAxes() {
    ImageStitchingDocument document;
    document.append(fixture({2, 2}, Qt::blue), QStringLiteral("reference"));
    document.append(fixture({4, 2}, QColor(255, 0, 0, 128)), QStringLiteral("scaled"));
    ImageStitchingSettings settings;
    settings.background = Qt::transparent;
    const auto rows = prepareImageStitchingRows(document.items(), settings);
    const QImage output = materializeImageStitchingRows(rows);
    require(output.size() == QSize(2, 3) && output.pixelColor(0, 2).red() >= 254 &&
                output.pixelColor(0, 2).alpha() == 128,
            "uniform resizing preserves contents and alpha without cropping");

    QVector<ImageStitchingItem> items;
    for (int index = 0; index < 40; ++index)
        items.append({quint64(index + 1),
                      1,
                      fixture({1000, 1}, Qt::green),
                      {},
                      {},
                      QString::number(index),
                      {},
                      {}});
    settings.layoutType = ImageStitchingLayoutType::Horizontal;
    settings.sizing = ImageStitchingSizing::Original;
    const auto wide = prepareImageStitchingRows(items, settings);
    const QImage result = materializeImageStitchingRows(wide);
    require(result.size() == QSize(40000, 1) && result.pixelColor(39999, 0) == Qt::green,
            "row composition remains correct beyond raster painter coordinate limits");

    QVector<ImageStitchingItem> thinItems;
    thinItems.reserve(140000);
    const QImage thinImage = fixture({1000, 1});
    for (int index = 0; index < 140000; ++index)
        thinItems.append({quint64(index + 1), 1, thinImage, {}, {}, {}, {}, {}});
    const auto thinLayout = calculateImageStitchingLayout(thinItems, settings);
    require(thinLayout.isValid() && thinLayout.size == QSize(140000000, 1),
            "very wide single-row geometry fits the output image limit");
    QString error;
    int cancellationChecks = 0;
    const qint64 baseline = imageStitchingResourceUsage().reservedBytes;
    const auto rejected = prepareImageStitchingRows(
        thinItems, settings,
        [&] {
            ++cancellationChecks;
            return false;
        },
        &error);
    require(!rejected.isValid() && !error.isEmpty() && cancellationChecks == 1 &&
                imageStitchingResourceUsage().reservedBytes == baseline,
            "complete output row scratch is rejected before preparing items or reading pixels");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        narrowPreviewSurvivesImport();
        geometry();
        freeLayoutGeometryAndLifecycle();
        freeSpacingAndLayers();
        freeSparseCanvasAtOutputLimit();
        customGridGeometry();
        customCountLifecycle();
        masonryGeometryAndPixels();
        customGridPixelsAndLimits();
        referenceAndManagement();
        transformations();
        transformedRowsPreserveNativePixelsAndBoundMemory();
        regionReadsAndLazyResize();
        regionReadsAndLazyResize(true);
        alphaAndRowReads();
        importReservationCanTransferStorage();
        snapshotsAndResources();
        capturedImagesAdmitMemoryBeforePaintingAndOwnTheirReservation();
        staticPlacementGeometryAndLifecycle();
        staticPlacementPixelsAndRegions();
        enlargedPlacementUsesBoundedRowsAndPreview();
        scalingAndLargeAxes();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Collage document tests passed\n";
    return 0;
}
