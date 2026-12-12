// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>

namespace {
QByteArray pinnedExportHistoryStroke(QPointF offset = {}) {
    QJsonArray points;
    for (int i = 0; i < 8192; ++i)
        points.append(QJsonArray{offset.x() + 10.0 + double(i) / 8192 * 100.0,
                                 offset.y() + 40.0 + std::sin(i * 0.07) * 25.0});
    return QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                     {QStringLiteral("operations"),
                                      QJsonArray{QJsonObject{
                                          {QStringLiteral("type"), QStringLiteral("freehand")},
                                          {QStringLiteral("points"), points}}}}})
        .toJson(QJsonDocument::Compact);
}

QImage pinnedExportSnapshotPixels(const std::shared_ptr<ScreenshotExportArtifact>& artifact,
                                  QObject& receiver) {
    bool completed = false;
    ScreenshotExportImageResult result;
    require(artifact && artifact->requestImage(&receiver,
                                               [&](auto value) {
                                                   result = std::move(value);
                                                   completed = true;
                                               }),
            "pinned export snapshot request starts");
    QElapsedTimer deadline;
    deadline.start();
    while (!completed && deadline.elapsed() < 10000)
        waitForUi(1);
    require(completed && result.succeeded(), "pinned export snapshot renders successfully");
    return result.image;
}

void requirePinnedExportPixels(const QImage& image, const QImage& expected, const char* message) {
    auto pixels = image.convertToFormat(expected.format());
    // File encoding may tag untagged source pixels as sRGB without changing the raster.
    pixels.setColorSpace(expected.colorSpace());
    if (pixels != expected) {
        QPoint first(-1, -1);
        qsizetype different = 0;
        for (int y = 0; y < std::min(pixels.height(), expected.height()); ++y)
            for (int x = 0; x < std::min(pixels.width(), expected.width()); ++x)
                if (pixels.pixel(x, y) != expected.pixel(x, y)) {
                    if (different == 0)
                        first = {x, y};
                    ++different;
                }
        qWarning() << "Pinned pixel mismatch" << message << "actual" << pixels.size() << "expected"
                   << expected.size() << "different" << different << "first" << first
                   << "actualPixel" << (first.x() < 0 ? QColor() : pixels.pixelColor(first))
                   << "expectedPixel" << (first.x() < 0 ? QColor() : expected.pixelColor(first))
                   << "format" << pixels.format() << expected.format();
    }
    require(!pixels.isNull() && pixels == expected, message);
}

QImage pinnedScalingTestImage() {
    QImage image(96, 72, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.fillRect(image.rect(), Qt::black);
    for (int x = 1; x < image.width(); x += 2)
        painter.fillRect(x, 0, 1, image.height(), Qt::white);
    painter.end();
    return image;
}

QImage pinnedScalingCanvasImage(ScreenshotPinnedWindow& window) {
    auto* canvas = window.findChild<SnowCanvasWidget*>();
    require(canvas, "the pin has a paintable canvas");
    const auto canvasRect = window.persistenceSnapshot().contentCanvasRect;
    const auto view = canvas->canvasToViewTransform().mapRect(canvasRect);
    const auto painted = canvas->grab();
    const auto dpr = painted.devicePixelRatio();
    const QRect target((view.topLeft() * dpr).toPoint(), (view.size() * dpr).toSize());
    require(painted.rect().contains(target) && target.width() > 8 && target.height() > 8,
            "the grabbed canvas contains the complete test raster");
    return painted.toImage().copy(target);
}

bool pinnedScalingHasBlendedStripe(const QImage& image) {
    require(image.width() > 8 && image.height() > 8, "inspect the interior of an exported stripe");
    for (int x = 4; x < image.width() - 4; ++x) {
        const int red = qRed(image.pixel(x, image.height() / 2));
        if (red > 0 && red < 255)
            return true;
    }
    return false;
}

void pinnedImageScalingEffect() {
    using Access = ScreenshotPinnedWindowTestAccess;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.imageScalingEffect();
    const auto restore = qScopeGuard([&] { settings.setImageScalingEffect(previous); });
    require(settings.setImageScalingEffect(QStringLiteral("smooth")), "begin in Smooth mode");
    const auto stripes = pinnedScalingTestImage();
    PinnedSelectionFixture fixture;
    auto& pin = fixture.add({35, 50}, stripes.size(), [&](auto& config) {
        config.creationSource = snow_shot::storage::PinnedWindowCreationSource::Screenshot;
        config.imageSource = ScreenshotImageSource::fromImage(stripes, config.canvasSourceRect);
    });
    const auto exportPixels = [&] {
        return pinnedExportSnapshotPixels(Access::viewportExport(pin), pin);
    };
    Access::applyFractionalScale(pin, 200);
    const auto smoothSnapshot = pin.stitchingSnapshot();
    require(pinnedScalingHasBlendedStripe(pinnedScalingCanvasImage(pin)),
            "Smooth enlarges the source with blended pixels on screen");
    auto* canvas = pin.findChild<SnowCanvasWidget*>();
    PaintEventCounter paints(*canvas);
    require(settings.setImageScalingEffect(QStringLiteral("sharp")), "enable Sharp on an open pin");
    translation_tests::waitUntil([&] { return paints.count() > 0; },
                                 "changing sampling schedules a canvas repaint");
    require(!pinnedScalingHasBlendedStripe(pinnedScalingCanvasImage(pin)),
            "Sharp preserves the original stripe colors on screen");
    const auto sharpSnapshot = pin.stitchingSnapshot();
    ScreenshotExportArtifact smoothArtifact(smoothSnapshot.source);
    ScreenshotExportArtifact sharpArtifact(sharpSnapshot.source);
    QImage smoothPng, sharpPng;
    const auto decodePng = [](QImage& target) {
        return [&target](const ScreenshotExportEncodingResult& result) {
            require(result.succeeded(), "the snapshot encodes to PNG");
            target = QImage::fromData(result.image.bytes(), "PNG");
        };
    };
    require(smoothArtifact.requestCanonicalPng(&pin, decodePng(smoothPng)) &&
                sharpArtifact.requestCanonicalPng(&pin, decodePng(sharpPng)),
            "encode snapshots from opposite sides of the setting change concurrently");
    translation_tests::waitUntil([&] { return !smoothPng.isNull() && !sharpPng.isNull(); },
                                 "both encoded snapshots finish");
    require(pinnedScalingHasBlendedStripe(smoothPng), "a captured snapshot retains Smooth");
    const auto enlarged = exportPixels();
    requirePinnedExportPixels(enlarged, stripes.scaled(stripes.size() * 2),
                              "Sharp exports exactly the nearest-neighbor enlargement");
    requirePinnedExportPixels(sharpPng, enlarged, "Sharp gets its own encoded pixels");

    Access::applyFractionalScale(pin, 50);
    const auto sharpReduction = exportPixels();
    const auto sharpReductionDisplay = pinnedScalingCanvasImage(pin);
    require(settings.setImageScalingEffect(QStringLiteral("smooth")), "compare Smooth reduction");
    require(pinnedScalingHasBlendedStripe(sharpReduction) &&
                pinnedScalingHasBlendedStripe(sharpReductionDisplay) &&
                exportPixels() == sharpReduction &&
                pinnedScalingCanvasImage(pin) == sharpReductionDisplay,
            "both modes use identical smooth sampling for reductions");
    Access::applyFractionalScale(pin, 100);
    requirePinnedExportPixels(exportPixels(), stripes, "Smooth preserves source pixels at 1:1");
    require(settings.setImageScalingEffect(QStringLiteral("sharp")), "check Sharp at source scale");
    requirePinnedExportPixels(exportPixels(), stripes, "Sharp preserves source pixels at 1:1");

    require(
        !Access::applyAnnotationTransaction(
             pin,
             R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[58,49,20,16],"style":{"filter":"inversion","strength":1}}]})")
             .isEmpty(),
        "add a filter so the canvas presents its retained source-grid scene");
    Access::applyFractionalScale(pin, 137.5);
    const auto sharpFiltered = exportPixels();
    require(!pinnedScalingHasBlendedStripe(pinnedScalingCanvasImage(pin)) &&
                !pinnedScalingHasBlendedStripe(sharpFiltered),
            "a filtered pin and its export use Sharp sampling at fractional zoom");
    require(settings.setImageScalingEffect(QStringLiteral("smooth")) &&
                pinnedScalingHasBlendedStripe(pinnedScalingCanvasImage(pin)) &&
                pinnedScalingHasBlendedStripe(exportPixels()),
            "the retained filtered scene and its export also honor Smooth");
    require(settings.setImageScalingEffect(QStringLiteral("sharp")), "export the Sharp crop");
    require(Access::crop(pin, QRectF(12, 8, 40, 32)), "crop the filtered pin");
    const auto sharpCrop = exportPixels();
    require(!pinnedScalingHasBlendedStripe(sharpCrop), "a clipped export retains Sharp sampling");
    const auto record = pin.persistenceSnapshot();
    const auto prepared = captureScreenshotPinnedRenderPreparation(&pin);
    requirePinnedExportPixels(
        snow_shot::presentation::renderScreenshotPinnedImageRecord(record, prepared).image,
        sharpCrop, "open and saved pins share the sampling policy");
    const auto unscaled = pinnedRenderedSnapshot(pin, ScreenshotPinnedRenderMode::SourceResolution);
    requirePinnedExportPixels(pinnedExportSnapshotPixels(
                                  std::make_shared<ScreenshotExportArtifact>(unscaled.source), pin),
                              stripes.copy(12, 8, 40, 32),
                              "source-resolution export preserves the crop's original pixels");

    ScreenshotPinnedViewportExportSource styled{
        {}, stripes, QRectF(stripes.rect()), stripes.size() * 2, {}, {}};
    styled.visibleCanvasRect = QRectF(12, 8, 40, 32);
    styled.resultStyle.cornerRadius = 6;
    styled.upscalingMode = Qt::FastTransformation;
    const auto plan = screenshotPinnedViewportRenderPlan(styled);
    require(plan && plan->contentPixelRect,
            "the styled crop exercises bounded background projection");
    requirePinnedExportPixels(renderScreenshotPinnedViewport(styled), enlarged.copy(24, 16, 80, 64),
                              "a styled viewport retains the full projection's Sharp pixels");
}

void pinnedRecognitionOverlayScalingEffect() {
    const auto stripes = pinnedScalingTestImage().copy(0, 0, 96, 32);
    for (const auto& orientation : {QTransform{}, QTransform().rotate(90)}) {
        const auto oriented = stripes.transformed(orientation);
        QImage background(oriented.size(), stripes.format());
        background.fill(Qt::black);
        ScreenshotPinnedViewportExportSource source{
            {}, background, QRectF(background.rect()), background.size(), {}, {}};
        auto& overlay = source.recognitionOverlay.emplace();
        overlay.filteredImage = stripes;
        overlay.filteredCanvasRect = QRectF(stripes.rect());
        overlay.filteredToCanvas =
            QImage::trueMatrix(orientation, stripes.width(), stripes.height());

        const auto render = [&](const QSize& size, Qt::TransformationMode mode) {
            source.contentPixelSize = size;
            source.upscalingMode = mode;
            return renderScreenshotPinnedViewport(source);
        };
        const auto hasBlendedStripe = [&](const QImage& image) {
            return pinnedScalingHasBlendedStripe(image.transformed(orientation.inverted()));
        };

        const auto enlarged = oriented.size() * 2;
        require(hasBlendedStripe(render(enlarged, Qt::SmoothTransformation)),
                "Smooth blends enlarged OCR overlay pixels");
        requirePinnedExportPixels(render(enlarged, Qt::FastTransformation),
                                  oriented.scaled(enlarged),
                                  "Sharp preserves nearest-neighbor OCR overlay pixels");

        const auto reduced = oriented.size() / 2;
        const auto smoothReduction = render(reduced, Qt::SmoothTransformation);
        require(hasBlendedStripe(smoothReduction), "Smooth blends reduced OCR overlay pixels");
        requirePinnedExportPixels(render(reduced, Qt::FastTransformation), smoothReduction,
                                  "Sharp also smooths reduced OCR overlay pixels");
        requirePinnedExportPixels(render(oriented.size(), Qt::SmoothTransformation), oriented,
                                  "OCR exports preserve source pixels at 1:1");
    }
}

void pinnedAnimationAndTextScalingEffect() {
    using Access = ScreenshotPinnedWindowTestAccess;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.imageScalingEffect();
    const auto restore = qScopeGuard([&] { settings.setImageScalingEffect(previous); });
    const auto checkEnlargement = [&](ScreenshotPinnedWindow& pin, const QImage& original,
                                      const char* content) {
        require(settings.setImageScalingEffect(QStringLiteral("smooth")), "start with Smooth");
        const auto smoothDisplay = pinnedScalingCanvasImage(pin);
        const auto smoothExport = pinnedExportSnapshotPixels(Access::viewportExport(pin), pin);
        require(settings.setImageScalingEffect(QStringLiteral("sharp")), "switch to Sharp");
        const auto sharpExport = pinnedExportSnapshotPixels(Access::viewportExport(pin), pin);
        const auto sharpDisplay = pinnedScalingCanvasImage(pin);
        if (sharpExport == smoothExport || sharpDisplay == smoothDisplay) {
            qWarning() << content << "at scale" << Access::scale(pin) << "source" << original.size()
                       << "export" << sharpExport.size() << (sharpExport != smoothExport)
                       << "display" << sharpDisplay.size() << (sharpDisplay != smoothDisplay);
        }
        require(sharpExport != smoothExport && sharpDisplay != smoothDisplay,
                "the source uses the preference on screen and in its export");
        requirePinnedExportPixels(sharpExport, original.scaled(sharpExport.size()),
                                  "the enlarged raster contains nearest-neighbor samples");
    };
    PinnedSelectionFixture fixture;
    ScreenshotClipboardOriginalContent original;
    original.text = QStringLiteral("Pin me");
    original.textStyle = snow_shot::storage::PinnedTextStyle{};
    original.textStyle->fontFamily = QApplication::font().family();
    const auto text =
        ScreenshotClipboardContentReader::renderOriginalText(original, 1.0, Qt::white);
    require(text && text->isFormattedText(), "prepare actual clipboard text for pinning");
    auto& textPin = fixture.add({20, 25}, text->image.size(), [&](auto& config) {
        config.imageSource = ScreenshotImageSource::fromImage(text->image, config.canvasSourceRect);
        config.originalClipboardContent = text->originalContent;
        config.formattedTextDocument = text->formattedDocument;
        config.formattedTextDevicePixelRatio = text->formattedTextDevicePixelRatio;
    });
    Access::applyFractionalScale(textPin, 200);
    checkEnlargement(textPin, text->image, "clipboard text");

    const auto animation = snow_shot::image_codec::decodeAnimationSource(
        pinned_animation_fixtures::hiddenPosterAnimation().bytes);
    require(animation != nullptr, "decode an animation with a partial second frame");
    auto& animated = fixture.add({220, 25}, QSize(24, 24), [&](auto& config) {
        config.imageSource =
            ScreenshotImageSource::fromImage(animation->firstFrame, config.canvasSourceRect);
        config.animationSource = animation;
        config.restorePersistentState = true;
        config.persistedAnimationPlaying = false;
    });
    Access::applyFractionalScale(animated, 400);
    require(Access::scale(animated) == 400, "enlarge the animation before exporting its frame");
    Access::animationCommand(animated, QStringLiteral("next_frame"));
    translation_tests::waitUntil(
        [&] { return Access::originalImage(animated) != animation->firstFrame; },
        "publish the next animation frame before sampling it");
    checkEnlargement(animated, Access::originalImage(animated), "animation frame");
}

void pinnedExportProcessingOptions() {
    using Access = ScreenshotPinnedWindowTestAccess;
    using namespace snow_shot::presentation;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.ignoredExportImageProcessing();
    const auto restore = qScopeGuard([&] { settings.setIgnoredExportImageProcessing(previous); });
    require(settings.setIgnoredExportImageProcessing({}), "start with every option unchecked");

    QImage image(120, 80, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::red);
    {
        QPainter painter(&image);
        painter.fillRect(60, 0, 60, 40, Qt::blue);
        painter.fillRect(0, 40, 60, 40, Qt::green);
        painter.fillRect(60, 40, 60, 40, Qt::yellow);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(39, 28, 12, 10, Qt::transparent);
    }
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({45, 65}, image.size(), [&](auto& config) {
        config.imageSource = ScreenshotImageSource::fromImage(image, config.canvasSourceRect);
    });
    for (const auto* command : {"rotate_clockwise", "flip_horizontal", "flip_vertical"})
        ScreenshotLivePinnedWindowTestAccess::command(window, QString::fromLatin1(command));
    constexpr qreal zoom = 1.375;
    Access::applyFractionalScale(window, zoom * 100);
    Access::setGeneralOpacity(window, 50);
    const QRect crop(16, 8, 72, 48);
    const auto orientation = window.persistenceSnapshot().imageTransform;
    const auto map = QImage::trueMatrix(orientation, image.width(), image.height());
    require(Access::crop(window, map.mapRect(QRectF(crop))), "crop the oriented source image");
    const auto saved = window.persistenceSnapshot();
    const auto immutableArtifact = Access::viewportExport(window);
    const auto originalCrop = image.copy(crop);
    const auto orientedCrop = originalCrop.transformed(orientation, Qt::SmoothTransformation);
    QImage defaultOutput;
    for (int mask = 0; mask < 8; ++mask) {
        const bool ignoreOpacity = (mask & 1) != 0;
        const bool ignoreScale = (mask & 2) != 0;
        const bool ignoreTransform = (mask & 4) != 0;
        QStringList selection;
        if (ignoreOpacity)
            selection.append(QStringLiteral("opacity"));
        if (ignoreScale)
            selection.append(QStringLiteral("scale"));
        if (ignoreTransform)
            selection.append(QStringLiteral("transform"));
        require(settings.setIgnoredExportImageProcessing(selection),
                "choose export processing options");
        const auto output = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        const auto& native = ignoreTransform ? originalCrop : orientedCrop;
        const qreal scale = ignoreScale ? 1.0 : zoom;
        require(output.size() == (QSizeF(native.size()) * scale).toSize(),
                "export dimensions use the chosen resolution and orientation independently");
        for (const QPoint& point :
             {QPoint(5, 5), QPoint(native.width() - 6, 5), QPoint(5, native.height() - 6),
              QPoint(native.width() - 6, native.height() - 6)}) {
            QColor expected = native.pixelColor(point);
            expected.setAlpha(ignoreOpacity ? 255 : 128);
            requireColorNear(
                output.pixelColor(qRound(point.x() * scale), qRound(point.y() * scale)), expected,
                1, "export applies opacity and orientation independently");
        }
        const auto persisted = renderScreenshotPinnedImageRecord(
            saved, captureScreenshotPinnedRenderPreparation(&window));
        requirePinnedExportPixels(persisted.image, output,
                                  "open and saved pins apply the same options");
        if (mask == 0)
            defaultOutput = output;
        if (mask == 7)
            requirePinnedExportPixels(output, originalCrop,
                                      "ignoring window opacity preserves source alpha");
    }
    requirePinnedExportPixels(pinnedExportSnapshotPixels(immutableArtifact, window), defaultOutput,
                              "a snapshot retains its export settings across later changes");
    const auto after = window.persistenceSnapshot();
    require(after.cropRect == saved.cropRect && after.scalePercent == saved.scalePercent &&
                after.opacityPercent == saved.opacityPercent &&
                after.imageTransform == saved.imageTransform,
            "export options preserve the pin's current crop and appearance state");
}

void pinnedDrawingSurvivesChangingOrientation() {
    using Access = ScreenshotPinnedWindowTestAccess;
    using namespace snow_shot::presentation;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.ignoredExportImageProcessing();
    const auto restore = qScopeGuard([&] { settings.setIgnoredExportImageProcessing(previous); });
    require(settings.setIgnoredExportImageProcessing({}), "use the displayed orientation");
    PinnedSelectionFixture fixture;
    QImage original(120, 80, QImage::Format_ARGB32_Premultiplied);
    original.fill(QColor(64, 64, 64));
    {
        QPainter painter(&original);
        painter.fillRect(QRect(12, 8, 28, 28), QColor(16, 32, 96));
    }
    original.setColorSpace(QColorSpace::SRgbLinear);
    auto& window = fixture.add({20, 20}, original.size(), [&](auto& config) {
        config.imageSource = ScreenshotImageSource::fromImage(original, config.canvasSourceRect);
    });
    require(
        !Access::applyAnnotationTransaction(
             window,
             R"({"version":1,"operations":[{"type":"rectangle","bounds":[92,22,18,16],"style":{"fill":[128,128,128,255],"stroke":[128,128,128,255]}}]})")
             .isEmpty(),
        "draw on the right edge of the unrotated source");
    const auto before = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(before.pixelColor(100, 30) == QColor(128, 128, 128), "annotation uses sRGB");
    auto* canvas = window.findChild<SnowCanvasWidget*>();
    require(canvas && canvas->setCanvasTool(SnowCanvasTool::FreeDraw),
            "activate a drawing tool before rotating the pin");
    ScreenshotLivePinnedWindowTestAccess::command(window, QStringLiteral("rotate_clockwise"));
    require(canvas->canvasTool() == SnowCanvasTool::FreeDraw,
            "rotating an annotated pin keeps its active drawing tool");
    const auto saved = window.persistenceSnapshot();
    const auto displayed = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(displayed.size() == QSize(80, 120) &&
                displayed.pixelColor(49, 100) == QColor(128, 128, 128),
            "the original mark follows the rotated image");
    require(settings.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
            "request source orientation after drawing and rotating");
    requirePinnedExportPixels(pinnedExportSnapshotPixels(Access::viewportExport(window), window),
                              before,
                              "unrotated export preserves colored pixels and the entire mark");
    requirePinnedExportPixels(
        renderScreenshotPinnedImageRecord(saved, captureScreenshotPinnedRenderPreparation()).image,
        before, "saved and open pins composite annotations in the same color space");

    require(
        !Access::applyAnnotationTransaction(
             window,
             R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[50,12,22,25],"style":{"filter":"inversion","strength":1}}]})")
             .isEmpty(),
        "add a filter in the displayed coordinates after rotation");
    const auto filtered = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(filtered.pixelColor(22, 19) != before.pixelColor(22, 19) &&
                filtered.pixelColor(80, 50) == before.pixelColor(80, 50),
            "a source-orientation export samples the colored region under its filter");
    requirePinnedExportPixels(
        renderScreenshotPinnedImageRecord(window.persistenceSnapshot(),
                                          captureScreenshotPinnedRenderPreparation())
            .image,
        filtered, "saved and open drawings sample the same displayed pixels");

    const QRectF legacySource(0, 0, 120, 40);
    const QRectF legacyDisplay(0, 0, 80, 60);
    auto& legacy = fixture.add({170, 20}, original.size(), [&](auto& config) {
        config.canvasSourceRect = legacySource;
        config.imageSource = ScreenshotImageSource::fromImage(original, legacySource);
        config.restorePersistentState = true;
        config.persistedImageTransform = saved.imageTransform;
        config.persistedQuarterTurns = saved.quarterTurns;
        config.persistedContentCanvasRect = legacyDisplay;
    });
    require(legacy.persistenceSnapshot().contentCanvasRect == legacyDisplay,
            "reopening an older pin preserves its stored drawing coordinate system");
    ScreenshotLivePinnedWindowTestAccess::command(legacy, QStringLiteral("rotate_clockwise"));
    require(legacy.persistenceSnapshot().contentCanvasRect.size() ==
                legacyDisplay.size().transposed(),
            "additional rotations carry forward the restored canvas dimensions");

    auto croppedRecord = saved;
    croppedRecord.image = QImage(1024, 768, QImage::Format_ARGB32_Premultiplied);
    croppedRecord.image.fill(Qt::white);
    croppedRecord.canvasSourceRect = croppedRecord.image.rect();
    croppedRecord.contentCanvasRect = QRectF(0, 0, 768, 1024);
    croppedRecord.cropRect = QRectF(10, 10, 32, 24);
    auto preparation = captureScreenshotPinnedRenderPreparation();
    preparation.exportOptions.ignoreScale = true;
    // The repository retains the input and allows for a normalized copy. A plain
    // shape over a small crop only needs crop-sized scratch beyond those pixels.
    const qint64 budget = 2 * croppedRecord.image.sizeInBytes() + 128 * 1024;
    const auto croppedSnapshot = renderScreenshotPinnedImageRecord(
        croppedRecord, preparation, {}, [budget](qint64 requested) { return requested <= budget; });
    require(croppedSnapshot.image.size() == QSize(32, 24),
            "a cropped ordinary drawing does not reserve a second full-size filter donor");
}

void pinnedDrawingExportProcessing() {
    using Access = ScreenshotPinnedWindowTestAccess;
    using namespace snow_shot::presentation;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.ignoredExportImageProcessing();
    const auto restore = qScopeGuard([&] { settings.setIgnoredExportImageProcessing(previous); });

    PinnedSelectionFixture fixture;
    for (const bool styled : {false, true}) {
        require(settings.setIgnoredExportImageProcessing({}), "start with the displayed rotation");
        auto& window = fixture.add({45, 65}, QSize(120, 80), [styled](auto& config) {
            if (styled) {
                ScreenshotResultStyle style;
                style.region = QRegion(0, 0, 120, 80).subtracted(QRect(30, 25, 20, 20));
                composePinBackground(config, style);
            }
        });
        ScreenshotLivePinnedWindowTestAccess::command(window, QStringLiteral("rotate_clockwise"));
        require(
            !Access::applyAnnotationTransaction(
                 window,
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[32,94,12,12],"style":{"fill":[255,0,255,255],"stroke":[255,0,255,255]}}]})")
                 .isEmpty(),
            "draw near the bottom of the rotated pin");
        const auto displayed = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        require(displayed.pixelColor(38, 100) == QColor(Qt::magenta),
                "the mark is visible in the rotated export");
        require(settings.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
                "export the annotated pin in its original orientation");
        const auto artifact = Access::viewportExport(window);
        const auto unrotated = pinnedExportSnapshotPixels(artifact, window);
        require(unrotated.size() == QSize(120, 80) &&
                    unrotated.pixelColor(100, 42) == QColor(Qt::magenta),
                "the exported drawing follows its source pixels");
        if (styled) {
            require(unrotated.pixelColor(40, 35).alpha() == 0 &&
                        unrotated.pixelColor(70, 35).alpha() == 255,
                    "the asymmetric capture mask stays with its source pixels");
        } else {
            requireReorientedClipboardPlacement(artifact, window, unrotated.size(),
                                                Access::contentGeometry(window));
        }

        const QRect crop(74, 12, 37, 40);
        const auto orientation = window.persistenceSnapshot().imageTransform;
        require(
            Access::crop(window, QImage::trueMatrix(orientation, 120, 80).mapRect(QRectF(crop))),
            "crop the rotated pin around the drawing");
        const auto cropped = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        require(cropped.size() == crop.size() &&
                    cropped.pixelColor(100 - crop.x(), 42 - crop.y()) == QColor(Qt::magenta),
                "cropping retains the drawing in the original orientation");
        const auto stored = renderScreenshotPinnedImageRecord(
            window.persistenceSnapshot(), captureScreenshotPinnedRenderPreparation(&window));
        requirePinnedExportPixels(stored.image, cropped,
                                  "saved and open pins reorient drawings the same way");
    }
}

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
void pinnedTableExportProcessing() {
    using Access = ScreenshotPinnedWindowTestAccess;
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previous = settings.ignoredExportImageProcessing();
    const auto restore = qScopeGuard([&] { settings.setIgnoredExportImageProcessing(previous); });
    require(settings.setIgnoredExportImageProcessing({}), "start with the displayed rotation");

    auto config = cachedOcrPinConfig(nullptr);
    SnowShotTableResult result;
    result.html = QStringLiteral("<table><tr><td>Item</td><td>Quantity</td></tr>"
                                 "<tr><td>Paper</td><td>3</td></tr></table>");
    config.recognitionResults.table = result;
    ScreenshotPinnedWindow window;
    window.setAttribute(Qt::WA_DeleteOnClose, false);
    require(window.present(config), "present the cached table pin");
    translation_tests::waitUntil([&] { return Access::recognitionReady(window); },
                                 "the pin loads the cached table");
    Access::transformForHideTest(window, false);
    auto* session = Access::recognition(window);
    require(session, "the table pin has a recognition session");
    session->activate(ScreenshotRecognitionSessionController::Mode::Table);
    translation_tests::waitUntil(
        [&] {
            const auto* editor = window.findChild<ScreenshotTableEditor*>();
            return editor && editor->model() && editor->isVisible();
        },
        "the table is displayed in the rotated pin");

    const auto displayed = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(displayed.width() < displayed.height(), "the displayed table is portrait");
    require(settings.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
            "ignore the image orientation on export");
    requirePinnedExportPixels(pinnedExportSnapshotPixels(Access::viewportExport(window), window),
                              displayed, "the table retains its dimensions and text proportions");
}
#endif

void pinnedToolbarImageEditingUsesSaveOutput() {
    using Access = ScreenshotPinnedWindowTestAccess;
    using namespace snow_shot::presentation;
    const QString editShortcut = QStringLiteral("image_editing");
    const snow_shot::storage::PinToScreenShortcutSettings shortcuts;
    const auto previousShortcut = shortcuts.shortcuts(editShortcut);
    const auto restoreShortcut =
        qScopeGuard([&] { shortcuts.setShortcuts(editShortcut, previousShortcut); });
    require(shortcuts.setShortcuts(editShortcut, {QStringLiteral("F7")}),
            "configure the shared pin Image editing shortcut");

    PinnedSelectionFixture fixture;
    auto& window = fixture.add({40, 60});
    require(
        !Access::applyAnnotationTransaction(
             window,
             R"({"version":1,"operations":[{"type":"rectangle","bounds":[20,20,40,30],"style":{"fill":[255,0,255,255]}}]})")
             .isEmpty(),
        "pin editing fixture has annotations");
    Access::transformReplacement(window);
    Access::applyFractionalScale(window, 137.5);
    Access::setGeneralOpacity(window, 55);
    require(Access::crop(window, QRectF(10, 20, 40, 60)), "pin editing fixture has a crop");
    Access::editSelectionOffscreen(window, true);
    const auto expected = pinnedExportSnapshotPixels(Access::imageOutput(window), window);
    const auto expectedSource = pinnedRenderedEditingSource(window).image;
    require(expected.size() == QSize(55, 83) && expectedSource.size() == QSize(40, 60),
            "the save output and source resolution differ");
    const auto before = window.persistenceSnapshot();
    const QRect geometry = window.currentNativeGeometry();
    const QByteArray checkpoint = Access::drawingRuntime(window).documentCheckpoint();

    ImageEditingWindowCoordinator editors({{}, &fixture.groups, nullptr});
    QObject::connect(&window, &ScreenshotPinnedWindow::imageEditingOutputRequested, &editors,
                     [&](const ScreenshotExportSource& source) { editors.presentSource(source); });
    QObject::connect(&window, &ScreenshotPinnedWindow::imageEditingRequested, &editors,
                     [&](const QString& id) { editors.presentPinnedRecord(id); });
    const auto loadedEditor = [&] {
        translation_tests::waitUntil(
            [&] {
                return editors.windows().size() == 1 && editors.windows().first() &&
                       !editors.windows().first()->document()->image().isNull();
            },
            "one independent editor loads the pin image");
        return editors.windows().first().data();
    };
    auto* editing = window.findChild<ScreenshotPinnedEditController*>();
    require(editing && editing->toolbarWindow(), "the pin shows its annotation toolbar");
    auto* palette = editing->toolbarWindow()->palette();
    require(palette, "the pin annotation toolbar has a palette");
    adqt::widgets::AdPopover* popover = nullptr;
    for (auto* button : palette->mainPanel()->findChildren<adqt::widgets::AdButton*>()) {
        if (!button->isHidden() && button->property("screenshotToolbarItemId").toString() ==
                                       QStringLiteral("save-as-file"))
            popover = button->findChild<adqt::widgets::AdPopover*>();
    }
    require(popover, "Save as file has an expanded group");
    popover->show();
    require(popover->contentWidget(), "the Save as file options materialize on show");
    auto* action = popover->contentWidget()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotActionToolGroupOption-image-editing"));
    require(action, "the pinned Save as file group contains Image editing");
    action->click();
    auto* editor = loadedEditor();
    requirePinnedExportPixels(editor->document()->image(), expected,
                              "the toolbar imports exactly the Save as file raster");
    require(editor->document()->crop(ImageEditingDocument::CropAxis::Rows, 2, 12),
            "the exported copy can be independently edited");
    const auto after = window.persistenceSnapshot();
    require(window.isVisible() && editing->editMode() &&
                window.currentNativeGeometry() == geometry && after.cropRect == before.cropRect &&
                after.opacityPercent == before.opacityPercent &&
                after.scalePercent == before.scalePercent &&
                after.imageTransform == before.imageTransform &&
                Access::drawingRuntime(window).documentCheckpoint() == checkpoint,
            "editing the copy preserves the original pin and annotation state");
    editors.shutdown();

    auto* canvas = window.findChild<SnowCanvasWidget*>();
    require(canvas, "the pinned shortcut fixture has a canvas");
    const auto press = [&] {
        window.activateWindow();
        canvas->setFocus();
        sendShortcut(*canvas, Qt::Key_F7);
    };
    press();
    requirePinnedExportPixels(loadedEditor()->document()->image(), expected,
                              "the shared shortcut uses toolbar output in annotation mode");
    editors.shutdown();

    materializePinnedMenuTree(window);
    auto* menuAction =
        window.findChild<QAction*>(QStringLiteral("screenshotPinnedImageEditingAction"));
    require(menuAction && menuAction->isEnabled(),
            "the pin's processing menu offers Image editing");
    menuAction->trigger();
    requirePinnedExportPixels(loadedEditor()->document()->image(), expectedSource,
                              "the context menu uses source resolution while annotating");
    editors.shutdown();

    Access::editSelectionOffscreen(window, false);
    press();
    requirePinnedExportPixels(loadedEditor()->document()->image(), expectedSource,
                              "the shared shortcut uses source resolution outside annotation mode");
    editors.shutdown();

    const snow_shot::storage::PinToScreenSettings processing;
    const auto beforeProcessing = processing.ignoredExportImageProcessing();
    const auto restoreProcessing =
        qScopeGuard([&] { processing.setIgnoredExportImageProcessing(beforeProcessing); });
    require(processing.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
            "ignore the transform while leaving scale and opacity unchecked");
    const auto untransformedSource = pinnedRenderedEditingSource(window).image;
    require(untransformedSource.size() == QSize(60, 40) &&
                untransformedSource.pixelColor(0, 0).alpha() == 255,
            "the source-resolution editor ignores scale and opacity with either orientation");
    materializePinnedMenuTree(window);
    auto* untransformedMenuAction =
        window.findChild<QAction*>(QStringLiteral("screenshotPinnedImageEditingAction"));
    require(untransformedMenuAction && untransformedMenuAction->isEnabled(),
            "the context menu still offers Image editing after changing the preference");
    untransformedMenuAction->trigger();
    requirePinnedExportPixels(loadedEditor()->document()->image(), untransformedSource,
                              "context-menu Image editing uses only the transform option");
    editors.shutdown();

    Access::editSelectionOffscreen(window, true);
    const auto toolbarOutput = pinnedExportSnapshotPixels(Access::imageOutput(window), window);
    require(toolbarOutput.size() == QSize(83, 55) && toolbarOutput.pixelColor(0, 0).alpha() == 140,
            "toolbar export keeps the current scale and opacity when those options are unchecked");
    press();
    requirePinnedExportPixels(loadedEditor()->document()->image(), toolbarOutput,
                              "toolbar Image editing exports the selected processing options");
}

void pinnedSnapshotMemoryMetadataTracksCachedDocument() {
    using Access = ScreenshotPinnedWindowTestAccess;
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({40, 60});
    const auto empty = pinnedRenderedSnapshot(window);
    const auto emptyCached = pinnedRenderedSnapshot(window);
    require(empty.renderingBytes > 0 && emptyCached.renderingBytes == empty.renderingBytes &&
                emptyCached.outputSize == empty.outputSize,
            "cached empty pinned snapshots retain their render memory plan");
    require(
        !Access::applyAnnotationTransaction(
             window,
             R"({"version":1,"operations":[{"type":"rectangle","bounds":[20,20,12,12],"style":{"stroke":[0,255,0,255],"fill":[0,255,0,255]}}]})")
             .isEmpty(),
        "cached snapshot memory fixture adds committed drawing content");
    const auto annotated = pinnedRenderedSnapshot(window);
    const auto annotatedCached = pinnedRenderedSnapshot(window);
    require(annotated.renderingBytes > empty.renderingBytes &&
                annotatedCached.renderingBytes == annotated.renderingBytes &&
                annotatedCached.outputSize == empty.outputSize,
            "drawing snapshots plan their committed document before caching memory metadata");
}

void pinnedExportPixelsAreSharedOnlyWhileCommandsOwnThem() {
    using Access = ScreenshotPinnedWindowTestAccess;
    QImage held;
    {
        PinnedSelectionFixture fixture;
        auto& window = fixture.add({40, 60});
        Access::setGeneralOpacity(window, 55);
        {
            const auto copy = Access::viewportExport(window);
            const auto save = Access::fileSave(window);
            ScreenshotExportImageResult copyResult;
            ScreenshotExportImageResult saveResult;
            int completed = 0;
            const bool copyStarted = copy && copy->requestImage(&window, [&](auto result) {
                copyResult = std::move(result);
                ++completed;
            });
            const bool saveStarted = save && save->requestImage(&window, [&](auto result) {
                saveResult = std::move(result);
                ++completed;
            });
            require(copyStarted && saveStarted, "overlapping pinned export requests start");
            QElapsedTimer deadline;
            deadline.start();
            while (completed != 2 && deadline.elapsed() < 10000)
                waitForUi(1);
            require(completed == 2 && copyResult.succeeded() && saveResult.succeeded(),
                    "overlapping pinned export requests finish");
            require(copyResult.image.constBits() == saveResult.image.constBits(),
                    "overlapping commands share one pinned export raster");
            held = std::move(copyResult.image);
        }
        const auto fresh = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        require(fresh.constBits() != held.constBits() && fresh == held,
                "a later command renders again after both command artifacts are released");
        require(Access::crop(window, QRectF(10, 20, 40, 30)), "select a small output crop");
        const auto crop = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        require(crop.size() == QSize(40, 30), "the crop controls the final export dimensions");
    }
    require(!held.isNull(), "the delivered image remains usable after the pin closes");
}

void pinnedCapturedPresentationReplacesDonor() {
    QImage original(60, 40, QImage::Format_ARGB32_Premultiplied);
    original.fill(Qt::red);
    QImage presentation(original.size(), original.format());
    presentation.fill(Qt::transparent);
    {
        QPainter painter(&presentation);
        painter.fillRect(QRect(0, 0, 30, 40), QColor(0, 0, 255, 128));
    }
    ScreenshotPinnedViewportExportSource source{
        {}, original, QRectF(0, 0, 60, 40), original.size(), {}, {}, 0.75};
    source.presentationImage = presentation;
    source.presentationCanvasRect = source.backgroundCanvasRect;
    const auto unannotated = renderScreenshotPinnedViewport(source);
    require(!unannotated.isNull() && unannotated.size() == original.size() &&
                unannotated.pixelColor(45, 20).alpha() == 0,
            "transparent captured presentation pixels replace rather than reveal the donor");
    requireColorNear(unannotated.pixelColor(5, 5), QColor(0, 0, 255, 96), 1,
                     "captured presentation opacity is applied once without blending the donor");

    SnowCanvasRuntime runtime;
    require(
        !runtime
             .applyAnnotationTransaction(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[10,10,12,12],"style":{"stroke":[0,255,0,255],"fill":[0,255,0,255]}}]})")
             .isEmpty(),
        "captured presentation fixture contains a drawing annotation");
    source.documentSession = runtime.serializeDocumentSnapshot();
    const auto annotated = renderScreenshotPinnedViewport(source);
    require(!annotated.isNull() && annotated.pixelColor(45, 20).alpha() == 0,
            "drawing over a captured presentation preserves its transparent regions");
    requireColorNear(annotated.pixelColor(15, 15), QColor(0, 255, 0, 191), 1,
                     "ordinary annotations compose once before final presentation opacity");
    requireColorNear(annotated.pixelColor(5, 5), QColor(0, 0, 255, 96), 1,
                     "annotations do not double the captured presentation alpha");
    source.visibleCanvasRect = QRectF(30, 0, 30, 40);
    const auto cropped = renderScreenshotPinnedViewport(source);
    require(cropped.size() == QSize(30, 40) && cropped.pixelColor(15, 20).alpha() == 0,
            "cropped captured presentations never recover hidden donor pixels");
}

void pinnedAsyncSnapshotsMaterializeAndCancel() {
    using Access = ScreenshotPinnedWindowTestAccess;
    for (const int outcome : {0, 1, 2, 3}) {
        auto config = cachedOcrPinConfig(nullptr);
        config.recognitionResults = {};
        config.recognitionVisible = false;
        config.enableEditing = false;
        ScreenshotImageLoadCallback deliver;
        config.imageLoader = [&](QObject*, ScreenshotImageLoadCallback ready) {
            deliver = std::move(ready);
        };
        auto window = std::make_unique<ScreenshotPinnedWindow>();
        window->setAttribute(Qt::WA_DeleteOnClose, false);
        require(window->present(config), "present a deferred asynchronous snapshot source");
        translation_tests::waitUntil([&] { return bool(deliver); },
                                     "deferred snapshot source begins loading");
        require(Access::originalImage(*window).isNull() &&
                    !window->stitchingSnapshot().source.isValid(),
                "a deferred pin cannot synchronously export its placeholder");
        int completions = 0;
        ScreenshotPinnedImageSnapshot snapshot;
        window->requestRenderedImageSnapshot([&](ScreenshotPinnedImageSnapshot result) {
            snapshot = std::move(result);
            ++completions;
        });
        require(completions == 0, "an asynchronous snapshot waits for real source pixels");
        if (outcome == 1)
            window->close();
        else if (outcome == 2)
            window.reset();
        if (outcome == 1 || outcome == 2) {
            require(completions == 1 && !snapshot.error.isEmpty() && !snapshot.source.isValid(),
                    "closing or destroying a pending source reports one failed snapshot");
        }
        deliver(outcome == 3 ? QImage() : config.imageSource.materializedImage);
        translation_tests::waitUntil([&] { return completions != 0; },
                                     "deferred snapshot completes after source resolution");
        if (outcome == 0) {
            require(snapshot.error.isEmpty() && snapshot.source.isValid() &&
                        snapshot.outputSize == config.imageSource.materializedImage.size(),
                    "materialization returns a snapshot of the final published image");
            requirePinnedExportPixels(
                pinnedExportSnapshotPixels(
                    std::make_shared<ScreenshotExportArtifact>(snapshot.source), *window),
                config.imageSource.materializedImage,
                "asynchronous snapshot renders final pixels rather than placeholder content");
        } else {
            require(!snapshot.error.isEmpty() && !snapshot.source.isValid(),
                    "failed or obsolete materialization cannot publish an image snapshot");
        }
        waitForUi(20);
        require(completions == 1, "late materialization never completes a snapshot twice");
    }
}

void pinnedRecognitionSerializationIsAsynchronousAndCancellable() {
    using Access = ScreenshotPinnedWindowTestAccess;
    QTemporaryDir directory;
    QObject blockerOwner;
    for (const bool closeEarly : {false, true}) {
        auto config = cachedOcrPinConfig(nullptr);
        config.recognitionResults = {};
        config.recognitionVisible = false;
        auto window = std::make_unique<ScreenshotPinnedWindow>();
        window->setAttribute(Qt::WA_DeleteOnClose, false);
        require(window->present(config), "present recognition export lifetime fixture");
        waitForUi(100);
        QSemaphore release;
        std::atomic_bool entered = false;
        bool blockerFinished = false;
        const auto unblock = qScopeGuard([&] { release.release(); });
        const auto blocker = ScreenshotExportCoordinator::shared().submit(
            &blockerOwner, ScreenshotExportCoordinator::Priority::Foreground,
            [&](const ScreenshotExportCancellation&) {
                entered = true;
                release.acquire();
                return ScreenshotExportTaskResult{};
            },
            [&](ScreenshotExportTaskResult) { blockerFinished = true; },
            std::numeric_limits<qint64>::max());
        require(blocker.isValid(), "admit exclusive fixture job");
        translation_tests::waitUntil([&] { return entered.load(); }, "exclusive job begins");
        const QString path = directory.filePath(closeEarly ? QStringLiteral("closed.txt")
                                                           : QStringLiteral("frozen.txt"));
        ScreenshotRecognitionFileSnapshot snapshot{ScreenshotRecognitionFileKind::Qr,
                                                   QStringLiteral("frozen draft")};
        Access::saveRecognition(*window, snapshot, path);
        snapshot.source = QStringLiteral("later edit");
        require(Access::recognitionSavePending(*window) && !QFileInfo::exists(path),
                "recognition save returns before worker admission and publication");
        if (closeEarly)
            window.reset();
        release.release();
        translation_tests::waitUntil(
            [&] {
                return blockerFinished && (!window || !Access::recognitionSavePending(*window));
            },
            "recognition workers finish after admission");
        if (closeEarly)
            require(!QFileInfo::exists(path),
                    "destroying a waiting recognition owner cancels publication");
        else {
            QFile file(path);
            require(!Access::recognitionSavePending(*window) && file.open(QIODevice::ReadOnly) &&
                        file.readAll() == "frozen draft",
                    "recognition export uses request-time draft");
        }
    }
}

void pinnedExportsShareRenderedPixels() {
    using Access = ScreenshotPinnedWindowTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto oldManualName = settings.manualSaveFilenameFormat();
    const auto oldManualFormat = settings.lastManualSaveFormat();
    const auto oldManualDirectory = settings.lastManualSaveDirectory();
    const auto oldAutomaticName = settings.autoSaveFilenameFormat();
    const auto oldFormat = settings.imageFormat();
    const auto oldDirectory = settings.imageSaveDirectory();
    const auto restore = qScopeGuard([&] {
        settings.setManualSaveFilenameFormat(oldManualName);
        settings.setLastManualSaveFormat(oldManualFormat);
        settings.setLastManualSaveDirectory(oldManualDirectory);
        settings.setAutoSaveFilenameFormat(oldAutomaticName);
        settings.setImageFormat(oldFormat);
        settings.setImageSaveDirectory(oldDirectory);
    });
    for (const bool cropped : {false, true}) {
        PinnedSelectionFixture fixture;
        auto& window = fixture.add({40, 60});
        require(
            !Access::applyAnnotationTransaction(
                 window,
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[20,20,40,30],"style":{"stroke":[255,0,255,255],"fill":[255,0,255,255]}}]})")
                 .isEmpty(),
            "shared export fixture contains a persistent annotation");
        Access::transformReplacement(window);
        Access::applyFractionalScale(window, 137.5);
        Access::setGeneralOpacity(window, 55);
        if (cropped)
            require(Access::crop(window, QRectF(10, 20, 40, 60)),
                    "shared export fixture selects a transformed source crop");
        const auto history = Access::drawingHistory(window);
        const auto expected = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
        require(expected.size() == (cropped ? QSize(55, 83) : QSize(110, 165)),
                "shared output applies fractional zoom after transform and crop");
        const auto shared = pinnedRenderedSnapshot(window);
        require(shared.outputSize == expected.size(),
                "the common snapshot predicts its final pixel dimensions");
        for (const auto& artifact :
             {Access::fileSave(window),
              std::make_shared<ScreenshotExportArtifact>(window.stitchingSnapshot().source),
              std::make_shared<ScreenshotExportArtifact>(shared.source)})
            requirePinnedExportPixels(pinnedExportSnapshotPixels(artifact, window), expected,
                                      "save, stitch and asynchronous snapshot match copy");

        const auto split = window.splittingSnapshot();
        const auto splitPixels = pinnedExportSnapshotPixels(
            std::make_shared<ScreenshotExportArtifact>(split.source), window);
        require(split.outputSize == (cropped ? QSize(40, 60) : QSize(80, 120)) &&
                    splitPixels.size() == split.outputSize &&
                    splitPixels.pixelColor(0, 0).alpha() == 255,
                "splitting renders the transformed visible image at source resolution and opacity");

        const auto comparePersisted = [&] {
            const auto record = window.persistenceSnapshot();
            const auto restored = snow_shot::presentation::readScreenshotPinnedImageSnapshot(
                record, captureScreenshotPinnedRenderPreparation(&window));
            if (restored.outputSize != expected.size() || !restored.error.isEmpty())
                qWarning() << "Persisted render mismatch" << "actual" << restored.outputSize
                           << "expected" << expected.size() << "error" << restored.error << "canvas"
                           << record.canvasSourceRect << "content" << record.contentCanvasRect
                           << "surface" << record.surfaceCanvasRect << "initial"
                           << record.initialWindowSize << "exact" << record.exactInitialWindowSize
                           << "geometry" << record.nativeGeometry << "placement"
                           << record.placement.windowSize << "expanded"
                           << record.preThumbnailNativeGeometry << "zoom" << record.scalePercent
                           << "crop" << record.cropRect.value_or(QRectF()) << "turns"
                           << record.quarterTurns << "transform" << record.imageTransform;
            require(restored.error.isEmpty() && restored.source.isValid() &&
                        restored.outputSize == expected.size(),
                    "persisted state predicts the same transformed, cropped and zoomed output");
            requirePinnedExportPixels(
                pinnedExportSnapshotPixels(
                    std::make_shared<ScreenshotExportArtifact>(restored.source), window),
                expected, "persisted rendering matches the live pin clipboard raster exactly");
            const auto source = snow_shot::presentation::renderScreenshotPinnedImageRecord(
                record, captureScreenshotPinnedRenderPreparation(&window), {}, {},
                ScreenshotPinnedRenderMode::SourceResolution);
            require(source.succeeded(), "render the saved pin for an image tool");
            requirePinnedExportPixels(source.image, splitPixels,
                                      "saved and open pin imports use identical pixels");
        };
        comparePersisted();

        Access::thumbnailForHideTest(window, true);
        const auto thumbnailGeometry = window.currentNativeGeometry();
        for (const auto& artifact :
             {Access::viewportExport(window), Access::fileSave(window),
              std::make_shared<ScreenshotExportArtifact>(window.stitchingSnapshot().source)})
            requirePinnedExportPixels(pinnedExportSnapshotPixels(artifact, window), expected,
                                      "thumbnail display resolution never changes export pixels");
        require(window.persistenceSnapshot().thumbnailMode &&
                    window.currentNativeGeometry() == thumbnailGeometry,
                "exporting an expanded-resolution thumbnail leaves its display state intact");
        comparePersisted();
        requirePinnedExportPixels(
            pinnedExportSnapshotPixels(
                std::make_shared<ScreenshotExportArtifact>(window.splittingSnapshot().source),
                window),
            splitPixels, "thumbnail display resolution never changes split pixels");

        snow_shot::presentation::ImageEditingWindow editor;
        bool loaded = false;
        QObject::connect(&editor, &snow_shot::presentation::ImageEditingWindow::loaded, &editor,
                         [&](bool success) {
                             require(success, "shared pin raster opens in the editor");
                             loaded = true;
                         });
        editor.presentSource(shared.source);
        translation_tests::waitUntil([&] { return loaded; }, "shared editor baseline loads");
        requirePinnedExportPixels(editor.document()->image(), expected,
                                  "editing starts with the shared rendered image");
        require(editor.document()->bounds() == QRectF(QPointF(), QSizeF(expected.size())) &&
                    !editor.document()->runtime().hasDocumentContent() &&
                    !editor.document()->runtime().canUndo(),
                "old annotations are baked into a fresh zero-origin editor document");
        require(
            !editor.document()
                 ->runtime()
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[2,2,12,10],"style":{"stroke":[0,255,0,255],"fill":[0,255,0,255]}}]})")
                 .isEmpty(),
            "new annotations remain editable over the imported raster");
        const auto edited = pinnedExportSnapshotPixels(
            std::make_shared<ScreenshotExportArtifact>(editor.document()->exportSource()), window);
        require(edited != expected && edited.pixelColor(6, 6) == QColor(Qt::green) &&
                    editor.document()->undo(),
                "new editing composes once and can be undone independently");
        requirePinnedExportPixels(
            pinnedExportSnapshotPixels(
                std::make_shared<ScreenshotExportArtifact>(editor.document()->exportSource()),
                window),
            expected, "undo restores the exact baked baseline");
        editor.shutdown();

        QTemporaryDir output;
        require(output.isValid() &&
                    settings.setManualSaveFilenameFormat(QStringLiteral("SharedBatch")) &&
                    settings.setLastManualSaveFormat(QStringLiteral("png")) &&
                    settings.setAutoSaveFilenameFormat(QStringLiteral("SharedQuick")) &&
                    settings.setImageFormat(QStringLiteral("png")) &&
                    settings.setImageSaveDirectory(output.path()),
                "shared file routes use deterministic PNG destinations");
        Access::batchSave(window, output.path());
        pinned_batch_test::waitForSave();
        requirePinnedExportPixels(
            QImage(output.filePath(QStringLiteral("SharedBatch_1.png"))), expected,
            "batch file encoding consumes the same expanded-resolution thumbnail raster");
        Access::quickSave(window);
        const auto quickPath = output.filePath(QStringLiteral("SharedQuick.png"));
        translation_tests::waitUntil([&] { return !QImage(quickPath).isNull(); },
                                     "Quick Save produces the shared PNG");
        requirePinnedExportPixels(QImage(quickPath), expected,
                                  "Quick Save encoding consumes the same rendered image");
        require(Access::drawingHistory(window) == history,
                "all shared export consumers preserve the source pin history");
        Access::setGeneralOpacity(window, 100);
        requirePinnedExportPixels(
            pinnedExportSnapshotPixels(std::make_shared<ScreenshotExportArtifact>(shared.source),
                                       window),
            expected, "an owned snapshot remains frozen after the source appearance changes");
    }
}

void pinnedPersistedExportsPreserveTextMarks() {
    using Access = ScreenshotPinnedWindowTestAccess;
    pinned_quick_text_annotation_tests::SettingsGuard settings;
    for (const int kind : {0, 2}) {
        pinned_quick_text_annotation_tests::Fixture fixture(kind);
        fixture.drag();
        fixture.click(ScreenshotTextAnnotationTool::Highlight);
        fixture.click(ScreenshotTextAnnotationTool::Underline);
        fixture.content->clearTextSelection();
        require(!Access::quickTextSnapshot(fixture.window).empty(),
                "persisted rendering fixture has persistent selected-text marks");
        Access::rotateFormattedSelectionOffscreen(fixture.window);
        Access::applyFractionalScale(fixture.window, 83.25);
        Access::setGeneralOpacity(fixture.window, 70);
        const auto full = Access::visibleCrop(fixture.window);
        require(Access::crop(fixture.window, full.adjusted(full.width() / 8, full.height() / 8,
                                                           -full.width() / 8, -full.height() / 8)),
                "persisted rendering fixture crops rotated text marks");
        const auto expected =
            pinnedExportSnapshotPixels(Access::viewportExport(fixture.window), fixture.window);
        for (const bool thumbnail : {false, true}) {
            Access::thumbnailForHideTest(fixture.window, thumbnail);
            const auto stored = snow_shot::presentation::readScreenshotPinnedImageSnapshot(
                fixture.window.persistenceSnapshot(),
                captureScreenshotPinnedRenderPreparation(&fixture.window));
            require(stored.error.isEmpty() && stored.outputSize == expected.size(),
                    "saved text marks retain the expanded crop dimensions");
            const auto restored = pinnedExportSnapshotPixels(
                std::make_shared<ScreenshotExportArtifact>(stored.source), fixture.window);
            if (restored != expected) {
                const auto record = fixture.window.persistenceSnapshot();
                qWarning() << "Saved text marks mismatch" << "kind" << kind << "thumbnail"
                           << thumbnail << "dpi" << record.firstCreationTextDpi << "source"
                           << record.canvasSourceRect << "content" << record.contentCanvasRect
                           << "crop" << record.cropRect.value_or(QRectF()) << "transform"
                           << record.imageTransform << "zoom" << record.scalePercent;
            }
            requirePinnedExportPixels(
                restored, expected,
                "persisted formatted and OCR text marks match their live clipboard rendering");
        }
        const snow_shot::storage::PinToScreenSettings processing;
        const auto previousOptions = processing.ignoredExportImageProcessing();
        const auto restore =
            qScopeGuard([&] { processing.setIgnoredExportImageProcessing(previousOptions); });
        require(processing.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
                "export text marks in the original image orientation");
        const auto untransformed =
            pinnedExportSnapshotPixels(Access::viewportExport(fixture.window), fixture.window);
        const auto stored = snow_shot::presentation::renderScreenshotPinnedImageRecord(
            fixture.window.persistenceSnapshot(),
            captureScreenshotPinnedRenderPreparation(&fixture.window));
        requirePinnedExportPixels(untransformed, stored.image,
                                  "text marks follow the original crop for open and saved pins");
    }
}

void pinnedRecognitionExportsIncludePersistentAnnotations() {
    using Access = ScreenshotPinnedWindowTestAccess;
#if defined(Q_OS_WIN)
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >= 0,
            "load an offscreen font for shared recognition rendering");
    QApplication::setFont(QFont(QStringLiteral("Segoe UI")));
#endif
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto previous = settings.saveRecognitionResultAsImage();
    const auto restore = qScopeGuard([&] { settings.setSaveRecognitionResultAsImage(previous); });
    require(settings.setSaveRecognitionResultAsImage(false),
            "capture-only recognition saving is disabled for the common pin renderer");
    ScreenshotPinnedWindow window;
    auto config = cachedOcrPinConfig(nullptr);
    config.recognitionResults.translatedText =
        std::make_shared<ScreenshotOcrPresentation>(*config.recognitionResults.text->presentation);
    config.recognitionResults.translatedText->setLineText(0, QStringLiteral("Translated result"));
    Access::restoreOffscreen(window, config);
    require(
        !Access::applyAnnotationTransaction(
             window,
             R"({"version":1,"operations":[{"type":"rectangle","bounds":[650,370,20,20],"style":{"stroke":[255,0,255,255],"fill":[255,0,255,255]}}]})")
             .isEmpty(),
        "recognition fixture contains an ordinary drawing annotation");
    auto* session = Access::recognitionOffscreen(window, config);
    Access::setFractionalScale(window, 125);
    Access::setGeneralOpacity(window, 60);
    const auto shared = pinnedRenderedSnapshot(window);
    const auto expected = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(expected.size() == QSize(400, 225), "active recognition uses the common chosen zoom");
    requireColorNear(expected.pixelColor(20, 20), QColor(255, 0, 255, 153), 1,
                     "active recognition retains ordinary annotations and applies opacity once");
    for (const auto& artifact :
         {Access::fileSave(window),
          std::make_shared<ScreenshotExportArtifact>(window.stitchingSnapshot().source)})
        requirePinnedExportPixels(pinnedExportSnapshotPixels(artifact, window), expected,
                                  "save and stitch include recognition and persistent drawings");
    const auto split = window.splittingSnapshot();
    const auto splitPixels = pinnedExportSnapshotPixels(
        std::make_shared<ScreenshotExportArtifact>(split.source), window);
    require(splitPixels.size() == QSize(320, 180) &&
                splitPixels.pixelColor(16, 16) == QColor(Qt::magenta),
            "splitting keeps annotations over recognition at source resolution and opacity");
    require(session->activateCachedTextTranslation(),
            "activate the cached translated presentation");
    const auto translated = pinnedExportSnapshotPixels(Access::viewportExport(window), window);
    require(translated != expected, "translation changes the shared rendered presentation");
    requirePinnedExportPixels(
        pinnedExportSnapshotPixels(std::make_shared<ScreenshotExportArtifact>(shared.source),
                                   window),
        expected, "later recognition changes cannot alter an owned image snapshot");
    requireColorNear(translated.pixelColor(20, 20), QColor(255, 0, 255, 153), 1,
                     "translation retains the same ordinary drawing annotation");
}

void pinnedTranslatedImageExportProcessing() {
    using Access = ScreenshotPinnedWindowTestAccess;
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const bool previousCopyImage = translationSettings.copyTranslationResultsAsImage();
    const snow_shot::storage::PinToScreenSettings processing;
    const auto previousOptions = processing.ignoredExportImageProcessing();
    const auto restoreCopy = qScopeGuard([&] {
        translationSettings.setCopyTranslationResultsAsImage(previousCopyImage);
        processing.setIgnoredExportImageProcessing(previousOptions);
    });
    require(translationSettings.setCopyTranslationResultsAsImage(true),
            "enable image copy for the displayed translation");
    auto config = cachedOcrPinConfig(nullptr);
    config.recognitionResults.translatedText =
        std::make_shared<ScreenshotOcrPresentation>(*config.recognitionResults.text->presentation);
    config.recognitionResults.translatedText->setLineText(0, QStringLiteral("Translated result"));
    config.recognitionResults.translatedTextComplete = true;
    ScreenshotPinnedWindow window;
    window.setAttribute(Qt::WA_DeleteOnClose, false);
    require(window.present(config), "present a pin with cached OCR and translation");
    translation_tests::waitUntil([&] { return Access::recognitionReady(window); },
                                 "the pin loads its cached recognition target");
    Access::applyFractionalScale(window, 125);
    Access::setGeneralOpacity(window, 60);
    Access::transformForHideTest(window, false);
    Access::toggleTextResults(window);
    auto* session = Access::recognition(window);
    require(session && session->activateCachedTextTranslation(),
            "show the saved original-image translation using the pin's clipboard action");
    const auto copyPixels = [session] {
        const auto data = session->recognitionClipboardMimeData();
        require(data && data->hasImage(), "translation copy produces clipboard image data");
        return qvariant_cast<QImage>(data->imageData());
    };
    const auto baseCopy = copyPixels();
    require(baseCopy.size() == QSize(180, 320) && baseCopy.pixelColor(0, 0).alpha() == 153,
            "translation image copy uses source resolution and the current window opacity");
    require(processing.setIgnoredExportImageProcessing({QStringLiteral("opacity")}),
            "ignore opacity on translated image copy");
    const auto opaqueCopy = copyPixels();
    require(opaqueCopy.size() == baseCopy.size() && opaqueCopy.pixelColor(0, 0).alpha() == 255,
            "translation image copy can omit window opacity independently of scale");
    require(processing.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
            "ignore only transform on translated image copy");
    const auto untransformed = copyPixels();
    require(untransformed.size() == QSize(320, 180) &&
                untransformed.pixelColor(0, 0).alpha() == 153,
            "translation image copy can omit orientation while keeping window opacity");
}

void pinnedExportsIgnoreAnnotationHistory() {
    using Access = ScreenshotPinnedWindowTestAccess;
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({40, 60});
    auto& runtime = Access::drawingRuntime(window);
    const auto stroke = pinnedExportHistoryStroke();
    for (int round = 0; round < 24; ++round) {
        require(!runtime.applyAnnotationTransaction(stroke).isEmpty(),
                "create a large historical annotation");
        SnowCanvasRuntimeEditor editor(runtime);
        require(editor.deleteAllElements(), "delete the historical annotation");
    }
    require(runtime.serializeDocumentSession().isEmpty() && !runtime.hasDocumentContent() &&
                runtime.canUndo(),
            "deleted annotations exceed the full-session limit without changing current content");
    require(pinnedStitchingPixels(window.stitchingSnapshot(), window) ==
                Access::displayImage(window),
            "a pin with only historical annotations still stitches its original pixels");

    const QByteArray annotation = QByteArrayLiteral(
        R"({"version":1,"operations":[{"type":"arrow","points":[[20,20],[100,60]],"style":{"stroke":[255,0,255,255],"stroke_width":6}}]})");
    require(!runtime.applyAnnotationTransaction(annotation).isEmpty(),
            "add an arrow after deleting the old annotations");
    const auto revision = runtime.documentRevision();
    const auto document = runtime.documentCheckpoint();
    const QImage expected =
        runtime.renderToImage(QRectF(0, 0, 120, 80), QSize(120, 80),
                              {{Access::displayImage(window), QRectF(0, 0, 120, 80)}});
    require(!expected.isNull() && expected != Access::displayImage(window),
            "the reference image contains the current arrow");
    for (const auto& artifact :
         {std::make_shared<ScreenshotExportArtifact>(window.stitchingSnapshot().source),
          std::make_shared<ScreenshotExportArtifact>(window.splittingSnapshot().source),
          Access::viewportExport(window), Access::fileSave(window)}) {
        require(
            pinnedExportSnapshotPixels(artifact, window) == expected,
            "stitching, splitting, copying and saving retain annotations beyond the history limit");
    }
    require(runtime.documentRevision() == revision && runtime.documentCheckpoint() == document &&
                runtime.canUndo() && runtime.undo() && !runtime.hasDocumentContent() &&
                runtime.redo() && runtime.documentCheckpoint() == document,
            "export leaves the pin and its undo/redo history intact");
}

void pinnedExportsRejectUnavailableDocumentSnapshots() {
    using Access = ScreenshotPinnedWindowTestAccess;
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({40, 60});
    auto& runtime = Access::drawingRuntime(window);
    // Build valid current content beyond the snapshot limit, away from the viewport.
    // Export must reject it rather than interpreting failed serialization as no annotations.
    SnowCanvasRuntime oversized;
    const auto stroke = pinnedExportHistoryStroke({2000, 2000});
    for (int i = 0; i < 64; ++i)
        require(!oversized.applyAnnotationTransaction(stroke).isEmpty(),
                "create valid content beyond the snapshot limit");
    require(oversized.hasDocumentContent() && oversized.serializeDocumentSnapshot().isEmpty() &&
                runtime.cloneDocumentSessionFrom(oversized),
            "the live pin contains annotations that cannot fit in an export snapshot");
    const auto stitching = window.stitchingSnapshot();
    const auto splitting = window.splittingSnapshot();
    require(!stitching.error.isEmpty() && !stitching.source.isValid() &&
                !splitting.error.isEmpty() && !splitting.source.isValid(),
            "stitching and splitting report snapshot failure instead of losing annotations");
    for (const auto& artifact : {Access::viewportExport(window), Access::fileSave(window)}) {
        bool completed = false;
        ScreenshotExportImageResult result;
        const bool started = artifact && artifact->requestImage(&window, [&](auto value) {
            result = std::move(value);
            completed = true;
        });
        QElapsedTimer deadline;
        deadline.start();
        while (started && !completed && deadline.elapsed() < 10000)
            waitForUi(1);
        require(!started || (completed && !result.succeeded() && result.image.isNull()),
                "copy and save cannot publish unannotated pixels after snapshot failure");
    }
    require(runtime.reset(), "replace content after a rejected export");
    require(pinnedExportSnapshotPixels(Access::viewportExport(window), window) ==
                Access::displayImage(window),
            "a failed snapshot does not poison future cached exports");
}
} // namespace
