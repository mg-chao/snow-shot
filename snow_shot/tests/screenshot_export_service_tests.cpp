#include "snow_shot/presentation/screenshotselectionbackground.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotdefaultstyles.h"
#include "snow_shot/presentation/screenshotexportservice.h"
#include "snow_shot/presentation/screenshotresultcompositor.h"
#include "snow_shot/presentation/screenshotselectionpin.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snowimageqtcodec.h"

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"

#include <QApplication>
#include <QPainter>
#include <QBuffer>
#include <QEventLoop>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QObject>
#include <QTimer>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QColorSpace>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

QImage patternedImage(const QSize& size, int seed) {
    QImage image(size, QImage::Format_ARGB32);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            row[x] = qRgba((x * 17 + seed) % 256, (y * 29 + seed * 3) % 256,
                           (x * 7 + y * 11 + seed * 5) % 256, 255);
        }
    }
    return image;
}

bool hasSamePixels(const QImage& actual, const QImage& expected) {
    if (actual.size() != expected.size())
        return false;
    // Compare the same straight-alpha storage representation. Color-space
    // metadata is checked independently by the color regression tests.
    const auto actualPixels = actual.convertToFormat(QImage::Format_ARGB32);
    const auto expectedPixels = expected.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < actual.height(); ++y) {
        for (int x = 0; x < actual.width(); ++x) {
            if (actualPixels.pixel(x, y) != expectedPixels.pixel(x, y))
                return false;
        }
    }
    return true;
}

class ExportFixture final {
  public:
    explicit ExportFixture(bool points = false, QSize pixels = QSize(80, 60), qreal dpr = 0.0)
        : m_runtime(
              SnowCanvasRuntimeConfig{snow_shot::presentation::screenshotCanvasStyleDefaults()}) {
        CapturedDisplayModel display;
        display.stableId = QStringLiteral("display-history-source");
        display.name = QStringLiteral("Display history source");
        display.physicalRect = QRect(QPoint(), pixels);
        display.canvasRect = display.physicalRect;
        display.imageSourceCanvasRect = display.canvasRect;
        display.logicalRect = display.physicalRect;
        display.image = patternedImage(display.physicalRect.size(), 3);
        display.screen = QGuiApplication::primaryScreen();
        display.active = true;
        if (dpr > 0.0) {
            display.logicalRect.setSize(
                QSize(qRound(pixels.width() / dpr), qRound(pixels.height() / dpr)));
            display.logicalToPhysicalScale = dpr;
            display.geometryResolved = true;
        }
        if (points) {
            display.canvasUsesPoints = true;
            display.capturedLogicalRect = QRect(0, 0, 40, 30);
            display.imageSourceCanvasRect = display.capturedLogicalRect;
            display.backingScale = 2;
        }
        m_displays.appendDisplay(std::move(display));
        m_geometry.rebuild(m_displays);
        // Synthetic point displays have no NSScreen identity. Bind their test surface explicitly.
        m_displays.displayAt(0).screen = QGuiApplication::primaryScreen();

        m_service = std::make_unique<ScreenshotExportService>(ScreenshotExportServiceContext{
            m_displays,
            m_runtime,
            m_geometry,
        });
    }

    [[nodiscard]] bool isValid() const {
        return m_runtime.isValid() && m_service != nullptr;
    }

    ScreenshotExportService& service() {
        return *m_service;
    }

    [[nodiscard]] QImage displaySnapshot() const {
        return m_displays.displayAt(0).image;
    }

    SnowCanvasRuntime& runtime() {
        return m_runtime;
    }

  private:
    ScreenshotDisplaySession m_displays;
    SnowCanvasRuntime m_runtime;
    ScreenshotGeometryMapper m_geometry;
    std::unique_ptr<ScreenshotExportService> m_service;
};

template <typename ScheduleRequest, typename ResultImage>
QImage waitForResult(ScheduleRequest scheduleRequest, ResultImage resultImage) {
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(5000);

    QImage image;
    bool timedOut = false;
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });

    const bool scheduled = scheduleRequest(&receiver, [&](auto result) {
        image = resultImage(std::move(result));
        loop.quit();
    });
    require(scheduled, "selection export was not scheduled");
    timeout.start();
    loop.exec();
    timeout.stop();
    require(!timedOut, "selection export timed out");
    return image;
}

QImage
waitForPinnedResult(ScreenshotExportService& service,
                    const ScreenshotPinnedSelectionRequest& request,
                    std::optional<ScreenshotPinnedSelectionRequest>* deliveredRequest = nullptr,
                    bool* deliveredSuccess = nullptr, std::function<void()> afterScheduled = {}) {
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(5000);
    QImage image;
    bool timedOut = false;
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });
    const bool scheduled = service.schedulePinnedSelection(
        request, &receiver,
        [&receiver, &image, &loop, deliveredRequest,
         deliveredSuccess](ScreenshotPinnedSelectionRequest delivered,
                           ScreenshotPinnedSelectionResultHandle result) mutable {
            if (deliveredRequest != nullptr) {
                *deliveredRequest = delivered;
            }
            const bool subscribed = result.subscribe(
                &receiver, [&image, &loop, deliveredSuccess](bool success, QImage value) mutable {
                    if (deliveredSuccess != nullptr) {
                        *deliveredSuccess = success;
                    }
                    image = std::move(value);
                    loop.quit();
                });
            require(subscribed, "pinned result handle could not be subscribed");
        });
    require(scheduled, "pinned export was not scheduled");
    if (afterScheduled)
        afterScheduled();
    timeout.start();
    loop.exec();
    timeout.stop();
    require(!timedOut, "pinned image materialization timed out");
    return image;
}

void styledClipboardResultRetainsPngTransparency() {
    ExportFixture fixture;
    require(fixture.isValid(), "styled export fixture could not initialize the canvas runtime");

    const QRect visibleSelection(12, 8, 37, 29);
    const ScreenshotResultStyle style{8, 0, QColor(0, 0, 0, 180)};

    const QImage resultImage = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionClipboard(visibleSelection, style, receiver,
                                                               std::move(callback));
        },
        [](ScreenshotSelectionClipboardResult result) {
            require(result.isValid(), "styled clipboard export did not produce a valid payload");
            require(result.payload.isValid() && !result.payload.pngBytes().isEmpty(),
                    "clipboard export must prepare PNG and its bitmap fallback");
            return std::move(result.image);
        });
    require(!resultImage.isNull(), "styled clipboard export produced no image");
    require(resultImage.pixelColor(0, 0).alpha() == 0,
            "styled clipboard export did not retain rounded-corner transparency");
}

void screenshotExportsRetainSrgb() {
    const QColorSpace srgb(QColorSpace::SRgb);
    QImage source(40, 30, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(200, 100, 50));
    source.setColorSpace(srgb);
    ScreenshotResultStyle compound;
    compound.region = QRegion(source.rect()).subtracted(QRect(25, 20, 10, 5));
    for (const auto& style :
         {ScreenshotResultStyle{}, ScreenshotResultStyle{4, 3, Qt::black}, compound}) {
        const auto result = ScreenshotResultCompositor::compose(source, style);
        require(result.colorSpace() == srgb, "styled screenshot lost its sRGB working space");
        const auto layout = ScreenshotResultCompositor::layoutForContent(source.size(), style);
        require(result.pixelColor(layout.contentRect.center()) == QColor(200, 100, 50),
                "sRGB composition changed captured pixel values");
        const auto png = snow_shot::image_codec::encodePng(result, 1);
        const auto decoded = QImage::fromData(png, "PNG");
        require(decoded.colorSpace() == srgb, "PNG round-trip lost its sRGB profile");
        require(hasSamePixels(decoded, result), "PNG round-trip changed screenshot pixels");
    }
    QImage p3 = source;
    p3.setColorSpace(QColorSpace::DisplayP3);
    const auto expected = p3.convertedToColorSpace(srgb, QImage::Format_ARGB32_Premultiplied);
    const auto normalized = ScreenshotResultCompositor::normalizeImage(p3);
    require(normalized.colorSpace() == srgb && hasSamePixels(normalized, expected) &&
                normalized.pixelColor(0, 0) != p3.pixelColor(0, 0),
            "profiled pin must convert its pixels into the raster working space");

    QByteArray encodedP3;
    QBuffer fixtureBuffer(&encodedP3);
    require(fixtureBuffer.open(QIODevice::WriteOnly) && p3.save(&fixtureBuffer, "PNG"),
            "Display P3 import fixture must encode");
    const auto imported =
        snow_shot::image_codec::decode(encodedP3, snow::image::Format::png, "image/png");
    const auto importedResult = ScreenshotResultCompositor::compose(imported, {});
    require(importedResult.colorSpace() == srgb && hasSamePixels(importedResult, expected),
            "imported pin must convert the embedded profile before composition");
    const auto importedExport =
        QImage::fromData(snow_shot::image_codec::encodePng(imported), "PNG");
    require(importedExport.colorSpace() == srgb && hasSamePixels(importedExport, expected),
            "imported pin export must retain the correctly converted sRGB colors");

    QImage largeSource(1200, 1000, QImage::Format_ARGB32_Premultiplied);
    largeSource.setColorSpace(srgb);
    largeSource.fill(QColor(200, 100, 50));
    ScreenshotResultStyle sparse;
    sparse.region = QRegion(QRect(0, 0, 20, 20)).united(QRect(1180, 980, 20, 20));
    sparse.shadowWidth = 3;
    ScreenshotResultStyle tiled;
    tiled.region = QRegion(largeSource.rect()).subtracted(QRect(100, 100, 20, 20));
    tiled.shadowWidth = 3;
    for (const auto& style : {sparse, tiled}) {
        const auto result = ScreenshotResultCompositor::compose(largeSource, style, 1.0, 0.5);
        require(result.colorSpace() == srgb && result.pixelColor(13, 13).alpha() == 128,
                "sparse and tiled region exports must retain sRGB through opacity composition");
    }

    ExportFixture fixture(true);
    const auto exported = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionResult(QRect(0, 0, 40, 30), {}, receiver,
                                                            std::move(callback));
        },
        [](QImage image) { return image; });
    require(exported.colorSpace() == srgb && hasSamePixels(exported, fixture.displaySnapshot()),
            "canvas export must retain sRGB without changing Retina capture pixels");
}

void selectionClipboardSnapshotsExportSettings() {
    QTemporaryDir directory;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(directory.isValid() &&
                storage.initialize({directory.filePath(QStringLiteral("bin")), directory.path(), 0})
                    .success,
            "clipboard encoding settings fixture could not initialize");
    const auto cleanup = qScopeGuard([&] { storage.shutdown(); });
    const snow_shot::storage::ScreenshotSettings settings;
    ExportFixture fixture;
    require(fixture.isValid(), "clipboard encoding fixture could not initialize the canvas");
    const QRect selection(12, 8, 37, 29);
    for (auto compression : {ScreenshotCompressionLevel::Low, ScreenshotCompressionLevel::Medium,
                             ScreenshotCompressionLevel::High}) {
        require(settings.setCompressionLevel(
                    ScreenshotImageFileService::compressionLevelKey(compression)),
                "clipboard compression setup failed");
        require(settings.setImageQuality(35), "clipboard image quality setup failed");
        const int level = ScreenshotImageFileService::encodeOptions(ScreenshotImageFileFormat::Png,
                                                                    {35, compression})
                              .compression_level;
        const QImage result = waitForResult(
            [&](QObject* receiver, auto callback) {
                const bool scheduled = fixture.service().requestSelectionClipboard(
                    selection, {}, receiver, std::move(callback));
                // The worker must use the value captured by the request, even when settings
                // change before its callback is delivered.
                require(
                    settings.setCompressionLevel(ScreenshotImageFileService::compressionLevelKey(
                        compression == ScreenshotCompressionLevel::High
                            ? ScreenshotCompressionLevel::Low
                            : ScreenshotCompressionLevel::High)),
                    "clipboard settings mutation failed");
                return scheduled;
            },
            [&](ScreenshotSelectionClipboardResult value) {
                require(value.isValid() &&
                            value.payload.pngBytes() ==
                                snow_shot::image_codec::encodePng(
                                    snow_shot::image_codec::srgbRowSource(value.image), level),
                        "selection clipboard ignored its export settings snapshot");
                return std::move(value.image);
            });
        require(hasSamePixels(result, fixture.displaySnapshot().copy(selection)),
                "selection clipboard encoding changed the captured pixels");
    }
}

void selectionClipboardPreservesEffects() {
    ExportFixture fixture;
    require(fixture.isValid(), "clipboard export fixture could not initialize the canvas runtime");
    const QRect selection(12, 8, 37, 29);
    for (int radius : {0, 8}) {
        for (int shadow : {0, 6}) {
            const ScreenshotResultStyle style{radius, shadow, QColor(0, 0, 0, 180)};
            const QImage image = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionClipboard(selection, style, receiver,
                                                                       std::move(callback));
                },
                [&](ScreenshotSelectionClipboardResult result) {
                    require(result.isValid(), "selection clipboard export has no payload");
                    require(result.payload.isValid() && !result.payload.pngBytes().isEmpty(),
                            "clipboard export must prepare PNG and its bitmap fallback");
                    const auto appearance =
                        decodeScreenshotClipboardAppearance(result.payload.appearanceBytes());
                    require(
                        appearance && appearance->rasterSize == result.image.size() &&
                            appearance->borderAppearance ==
                                screenshotSelectionBorderAppearance(selection.size(), style) &&
                            appearance->checkerboardEnabled ==
                                screenshotSelectionNeedsCheckerboard(appearance->borderAppearance),
                        "clipboard appearance differs from a direct selection pin");
                    const auto direct = fixture.service().preparePinnedSelection(selection, style);
                    const auto placement =
                        decodeScreenshotClipboardPlacement(result.payload.placementBytes());
                    require(direct && placement &&
                                placement->windowRect == direct->geometry.nativeGeometry &&
                                placement->rasterSize == result.image.size(),
                            "plain or styled clipboard geometry differs from direct pinning");
                    return std::move(result.image);
                });
            require(image.size() == selection.size() + QSize(shadow * 2, shadow * 2),
                    "clipboard export changed result dimensions");
            if (radius != 0 || shadow != 0) {
                require(image.pixelColor(0, 0).alpha() < 255,
                        "styled clipboard export lost transparency");
            } else {
                require(hasSamePixels(image, fixture.displaySnapshot().copy(selection)),
                        "plain clipboard export changed capture pixels");
            }
        }
    }
}

void fractionalDpiExportsPreserveCapturePixels() {
    for (const auto& [pixels, dpr] :
         {std::pair{QSize(2560, 1440), 1.5}, std::pair{QSize(2560, 1600), 1.5},
          std::pair{QSize(3840, 2160), 2.25}}) {
        ExportFixture fixture(false, pixels, dpr);
        require(fixture.isValid(), "fractional-DPI export fixture could not initialize");
        // Check the complete capture and a crop touching the last physical row/column.
        for (const QRect selection : {QRect(QPoint(), pixels),
                                      QRect(pixels.width() - 101, pixels.height() - 79, 101, 79)}) {
            const QImage expected = fixture.displaySnapshot().copy(selection);
            const QImage result = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionClipboard(selection, {}, receiver,
                                                                       std::move(callback));
                },
                [&](ScreenshotSelectionClipboardResult value) {
                    require(value.isValid(), "fractional-DPI clipboard export failed");
                    require(hasSamePixels(QImage::fromData(value.payload.pngBytes()), expected),
                            "fractional-DPI PNG must preserve every captured pixel and dimension");
                    return std::move(value.image);
                });
            require(hasSamePixels(result, expected),
                    "fractional-DPI export must not stretch or crop the captured image");
        }
    }
}

void selectionWorkerPreservesAngleTypography() {
    const QSize size(600, 360);
    const QRect frame(QPoint(), size);
    ExportFixture fixture(false, size);
    require(fixture.isValid(), "angle export fixture could not initialize");
    SnowCanvasWidget canvas(fixture.runtime());
    canvas.resize(size);
    canvas.show();
    QCoreApplication::processEvents();
    require(canvas.setViewportCamera(300.0, 180.0, 1.0), "angle camera setup failed");
    const auto annotation = QByteArrayLiteral(
        R"({"version":1,"operations":[{"type":"angle","points":[[500,180],[300,180],[300,60]],"style":{"stroke_width":8}}]})");
    require(!fixture.runtime().applyAnnotationTransaction(annotation).isEmpty(),
            "create an angle with a large label");
    const QList<CanvasExportSource> sources{{fixture.displaySnapshot(), frame}};
    const auto original = fixture.runtime().renderToImage(frame, size, sources);
    const QFont font = canvas.font();
    QFont spaced = font;
    spaced.setLetterSpacing(QFont::AbsoluteSpacing, 5.0);
    canvas.setFont(spaced);
    const auto preview = fixture.runtime().renderToImage(frame, size, sources);
    require(!preview.isNull() && !hasSamePixels(original, preview),
            "the preview font must affect the angle label");
    const auto saved = waitForResult(
        [&](QObject* receiver, auto callback) {
            const bool scheduled =
                fixture.service().requestSelectionResult(frame, {}, receiver, std::move(callback));
            canvas.setFont(font);
            return scheduled;
        },
        [](QImage image) { return image; });
    require(hasSamePixels(saved, preview),
            "the worker must use the angle label font captured with the selection");
}

void pinnedSelectionPreservesFiltersAfterUndoRedo() {
    for (const auto tool : {SnowCanvasTool::RectangleFilter, SnowCanvasTool::PenFilter}) {
        for (const auto type : {SnowCanvasFilterType::Mosaic, SnowCanvasFilterType::GaussianBlur,
                                SnowCanvasFilterType::Grayscale, SnowCanvasFilterType::Inversion,
                                SnowCanvasFilterType::Emboss, SnowCanvasFilterType::SmartErase,
                                SnowCanvasFilterType::Brightness}) {
            ExportFixture fixture;
            require(fixture.isValid(), "filter export fixture could not initialize");
            SnowCanvasWidget canvas(fixture.runtime());
            canvas.resize(fixture.displaySnapshot().size());
            canvas.show();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            require(canvas.setViewportCamera(40.0, 30.0, 1.0), "filter camera setup failed");
            require(canvas.setCanvasTool(tool), "filter tool setup failed");
            SnowCanvasFilterStyle filter;
            filter.type = type;
            filter.strength = 0.7;
            require(canvas.setCanvasFilterStyle(filter, SnowCanvasFilterStylePropertyType |
                                                            SnowCanvasFilterStylePropertyStrength),
                    "filter style setup failed");
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(15, 10),
                              canvas.mapToGlobal(QPoint(15, 10)), Qt::LeftButton, Qt::LeftButton,
                              Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, QPointF(65, 45), canvas.mapToGlobal(QPoint(65, 45)),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(65, 45),
                                canvas.mapToGlobal(QPoint(65, 45)), Qt::LeftButton, Qt::NoButton,
                                Qt::NoModifier);
            QCoreApplication::sendEvent(&canvas, &press);
            QCoreApplication::sendEvent(&canvas, &move);
            QCoreApplication::sendEvent(&canvas, &release);
            require(canvas.canvasHistoryState().canUndo, "filter drawing did not commit");
            require(canvas.undo() && canvas.redo(), "filter undo/redo failed");

            const QRect selection(10, 5, 60, 45);
            const QList<CanvasExportSource> sources{
                {fixture.displaySnapshot(), QRectF(0, 0, 80, 60)}};
            const QImage expected =
                fixture.runtime().renderToImage(selection, selection.size(), sources);
            require(!expected.isNull(), "filter reference image is unavailable");
            const auto request = fixture.service().preparePinnedSelection(selection, {});
            require(request.has_value(), "filter pin request was not prepared");
            bool success = false;
            const QImage pinned =
                waitForPinnedResult(fixture.service(), *request, nullptr, &success);
            require(success && hasSamePixels(pinned, expected),
                    "filter pin worker did not preserve the live document pixels");
        }
    }
}

void pinnedSelectionMaterializesCompositedImage() {
    ExportFixture fixture;
    require(fixture.isValid(), "export fixture could not initialize the canvas runtime");

    const QRect selection(12, 8, 37, 29);
    const ScreenshotResultStyle style{5, 4, QColor(0, 0, 0, 160)};
    SnowCanvasWidget canvas(fixture.runtime());
    canvas.resize(fixture.displaySnapshot().size());
    canvas.show();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    require(canvas.setViewportCamera(40.0, 30.0, 1.0), "pinned export canvas camera setup failed");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "pinned export canvas should activate the shape tool");
    SnowCanvasShapeStyle shapeStyle;
    shapeStyle.stroke = QColor(240, 24, 24);
    shapeStyle.strokeWidth = 4.0;
    require(canvas.setCanvasShapeStylePatch(shapeStyle,
                                            SnowCanvasShapeStylePropertyStrokeColor |
                                                SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "pinned export canvas should configure a detectable rectangle stroke");
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(15.0, 10.0),
                      canvas.mapToGlobal(QPoint(15, 10)), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, QPointF(68.0, 48.0), canvas.mapToGlobal(QPoint(68, 48)),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(68.0, 48.0),
                        canvas.mapToGlobal(QPoint(68, 48)), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&canvas, &press);
    QCoreApplication::sendEvent(&canvas, &move);
    QCoreApplication::sendEvent(&canvas, &release);
    require(canvas.canvasHistoryState().canUndo,
            "pinned export canvas should commit a drawing before pinning");

    const QImage annotatedCopy = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionClipboard(selection, {}, receiver,
                                                               std::move(callback));
        },
        [&](ScreenshotSelectionClipboardResult result) {
            require(result.isValid(), "annotated selection did not prepare a clipboard payload");
            require(result.payload.isValid() && !result.payload.pngBytes().isEmpty(),
                    "clipboard export must prepare PNG and its bitmap fallback");
            const auto direct = fixture.service().preparePinnedSelection(selection, {});
            const auto placement =
                decodeScreenshotClipboardPlacement(result.payload.placementBytes());
            require(direct && placement && placement->windowRect == direct->geometry.nativeGeometry,
                    "annotation must not alter clipboard placement");
            return std::move(result.image);
        });
    require(annotatedCopy.size() == selection.size() &&
                !hasSamePixels(annotatedCopy, fixture.displaySnapshot().copy(selection)),
            "clipboard fixture did not export its annotation");

    const std::optional<ScreenshotPinnedSelectionRequest> prepared =
        fixture.service().preparePinnedSelection(selection, style);
    require(prepared.has_value() && prepared->isPrepared(),
            "pinned selection should be prepared before its image is rendered");

    std::optional<ScreenshotPinnedSelectionRequest> materialized;
    bool pinnedSuccess = false;
    const QImage pinnedImage =
        waitForPinnedResult(fixture.service(), *prepared, &materialized, &pinnedSuccess);
    require(materialized.has_value() && materialized->isPrepared(),
            "pinned selection callback did not receive a valid prepared request");
    require(pinnedSuccess && !pinnedImage.isNull(),
            "pinned selection result handle did not publish a rendered image");

    const QImage expected = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionResult(selection, style, receiver,
                                                            std::move(callback));
        },
        [](QImage image) { return image; });
    require(hasSamePixels(pinnedImage, expected),
            "pinned selection image differed from the clipboard/result render");
    require(materialized->resultStyle.cornerRadius == style.cornerRadius &&
                materialized->resultStyle.shadowWidth == style.shadowWidth,
            "pinned selection request lost its result style metadata");
}
void pointSelectionRetainsBackingPixelsAndScalesEffects() {
    ExportFixture fixture(true);
    const QRect selection(0, 0, 40, 30);
    const auto copied = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionClipboard(selection, {}, receiver,
                                                               std::move(callback));
        },
        [](ScreenshotSelectionClipboardResult result) {
            require(QImage::fromData(result.payload.pngBytes()).size() == QSize(80, 60),
                    "PNG lost backing resolution");
            return result.image;
        });
    require(hasSamePixels(copied, fixture.displaySnapshot()),
            "point-space clipboard resampled native Retina pixels");
    for (const QRect bounds : {QRect(0, 0, 40, 30), QRect(3, 5, 21, 13)}) {
        for (const int padding : {0, 3}) {
            const ScreenshotResultStyle style{0, padding, Qt::black};
            const auto request = fixture.service().preparePinnedSelection(bounds, style);
            require(request.has_value(), "point-space pin preparation failed");
            const auto layout = ScreenshotResultCompositor::layoutForContent(bounds.size(), style);
            const int inset = layout.effectInsets.left();
            require(
                request->geometry.nativeGeometry == bounds.adjusted(-inset, -inset, inset, inset) &&
                    request->initialWindowSize == layout.outputRect.size(),
                "pin bounds and 100 percent size must remain logical, including shadow padding");
            const QImage result = waitForPinnedResult(fixture.service(), *request);
            const QImage content = fixture.displaySnapshot().copy(
                bounds.x() * 2, bounds.y() * 2, bounds.width() * 2, bounds.height() * 2);
            require(hasSamePixels(result, ScreenshotResultCompositor::compose(
                                              content, {0, padding * 2, Qt::black})),
                    "pin export must preserve Retina pixels and scale the shadow exactly once");
        }
    }
    SnowCanvasWidget canvas(fixture.runtime());
    canvas.resize(40, 30);
    canvas.show();
    QCoreApplication::processEvents();
    require(canvas.setViewportCamera(20, 15, 1), "point annotation viewport");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "point annotation tool");
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(3, 3), canvas.mapToGlobal(QPoint(3, 3)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, QPointF(12, 12), canvas.mapToGlobal(QPoint(12, 12)),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(12, 12),
                        canvas.mapToGlobal(QPoint(12, 12)), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&canvas, &press);
    QCoreApplication::sendEvent(&canvas, &move);
    QCoreApplication::sendEvent(&canvas, &release);
    const auto annotated = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionResult(selection, {}, receiver,
                                                            std::move(callback));
        },
        [](QImage image) { return image; });
    require(annotated.size() == copied.size() && !hasSamePixels(annotated, copied),
            "annotation not rendered");
    require(hasSamePixels(annotated.copy(60, 40, 16, 16), copied.copy(60, 40, 16, 16)),
            "annotations downsampled the screenshot background");
    const auto styled = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionResult(selection, {3, 2, Qt::black}, receiver,
                                                            std::move(callback));
        },
        [](QImage image) { return image; });
    require(
        hasSamePixels(styled, ScreenshotResultCompositor::compose(annotated, {6, 4, Qt::black})),
        "effects did not follow output scale");
}
} // namespace

void compoundExportsPreserveAnnotationsInGaps() {
    for (bool points : {false, true}) {
        ExportFixture fixture(points);
        require(
            !fixture.runtime()
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[0,12,40,6],"style":{"fill":[230,30,70,128],"stroke":[0,0,0,0]}}]})")
                 .isEmpty(),
            "gap annotation fixture");
        const QRect selection(5, 5, 30, 20);
        const int scale = points ? 2 : 1;
        const auto ink = fixture.runtime().renderToImage(selection, selection.size() * scale, {});
        for (bool hole : {false, true}) {
            ScreenshotResultStyle style;
            style.region = hole ? QRegion(QRect(0, 0, 30, 20)).subtracted(QRect(8, 4, 14, 12))
                                : QRegion(QRect(0, 0, 8, 20)) + QRect(22, 0, 8, 20);
            const auto result = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                    std::move(callback));
                },
                [](QImage image) { return image; });
            const QPoint gap(15 * scale, 10 * scale);
            require(ink.pixelColor(gap).alpha() > 0 && ink.pixelColor(gap).alpha() < 255,
                    "fixture must draw translucent ink across the gap");
            require(result.pixelColor(gap) == ink.pixelColor(gap),
                    "compound export must retain translucent annotations within overall bounds");
            require(result.pixelColor(15 * scale, 5 * scale).alpha() == 0,
                    "unannotated gaps must remain transparent");
            require(result.size() == selection.size() * scale,
                    "crossing annotations must remain clipped to overall selection bounds");
            const auto clipboard = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionClipboard(selection, style, receiver,
                                                                       std::move(callback));
                },
                [](ScreenshotSelectionClipboardResult value) { return value.image; });
            const auto pin = fixture.service().preparePinnedSelection(selection, style);
            require(pin && hasSamePixels(clipboard, result) &&
                        hasSamePixels(waitForPinnedResult(fixture.service(), *pin), result),
                    "copy and pin must preserve the same gap annotations");
            if (hole) {
                style.backgroundOpacityPercent = 100;
                style.backgroundBlurPercent = 65;
                const auto masked = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                        std::move(callback));
                    },
                    [](QImage image) { return image; });
                require(hasSamePixels(masked, result),
                        "a single region keeps its annotations and transparent hole");
            }
            for (const auto& [opacity, blur] :
                 {std::pair{0, 0}, std::pair{50, 0}, std::pair{100, 0}, std::pair{0, 65},
                  std::pair{50, 65}, std::pair{100, 65}}) {
                style.backgroundOpacityPercent = opacity;
                style.backgroundBlurPercent = blur;
                style.shadowWidth = 2;
                style.cornerRadius = 3;
                require(fixture.runtime().undo(), "hide annotations for capture reference");
                auto expected = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                        std::move(callback));
                    },
                    [](QImage image) { return image; });
                require(fixture.runtime().redo(), "restore gap annotations");
                QPainter painter(&expected);
                painter.drawImage(QPoint(2 * scale, 2 * scale), ink);
                painter.end();
                const auto actual = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                        std::move(callback));
                    },
                    [](QImage image) { return image; });
                require(
                    hasSamePixels(actual, expected),
                    "annotations must blend once over styled captures and stop at their bounds");
                if (opacity == 50 && blur != 0) {
                    const auto blurredClipboard = waitForResult(
                        [&](QObject* receiver, auto callback) {
                            return fixture.service().requestSelectionClipboard(
                                selection, style, receiver, std::move(callback));
                        },
                        [](ScreenshotSelectionClipboardResult value) { return value.image; });
                    const auto blurredPin =
                        fixture.service().preparePinnedSelection(selection, style);
                    require(blurredPin && hasSamePixels(blurredClipboard, actual) &&
                                hasSamePixels(waitForPinnedResult(fixture.service(), *blurredPin),
                                              actual),
                            "copy, pin and export must preserve the same blurred background");
                }
            }
        }
    }
}

void compoundExportsSnapshotTheirGeometry() {
    for (bool points : {false, true}) {
        ExportFixture fixture(points);
        require(fixture.isValid(), "compound export fixture");
        const QRect selection(0, 0, 40, 30);
        ScreenshotResultStyle style;
        const QRegion shape = QRegion(selection).subtracted(QRect(10, 10, 10, 10));
        style.region = shape;
        const auto result = waitForResult(
            [&](QObject* receiver, auto callback) {
                const bool scheduled = fixture.service().requestSelectionResult(
                    selection, style, receiver, std::move(callback));
                style.region = QRegion(selection);
                return scheduled;
            },
            [](QImage image) { return image; });
        const int scale = points ? 2 : 1;
        require(result.size() == selection.size() * scale &&
                    result.pixelColor(15 * scale, 15 * scale).alpha() == 0 &&
                    result.pixelColor(5 * scale, 5 * scale).alpha() == 255,
                "asynchronous export must retain its shape snapshot at backing scale");
        style.region = shape;
        const auto clipboardPlacement =
            fixture.service().prepareClipboardPlacement(selection, style);
        const auto clipboard = waitForResult(
            [&](QObject* receiver, auto callback) {
                const bool scheduled = fixture.service().requestSelectionClipboard(
                    selection, style, receiver, std::move(callback));
                style.shadowWidth = 8;
                style.region = QRegion(selection);
                return scheduled;
            },
            [&](ScreenshotSelectionClipboardResult value) {
                const auto metadata =
                    decodeScreenshotClipboardPlacement(value.payload.placementBytes());
                require(metadata && clipboardPlacement &&
                            metadata->windowRect == clipboardPlacement->windowRect,
                        "asynchronous clipboard export observes later geometry edits");
                return value.image;
            });
        require(hasSamePixels(clipboard, result), "clipboard must use the same compound mask");
        style.shadowWidth = 0;
        style.region = shape;
        const auto request = fixture.service().preparePinnedSelection(selection, style);
        require(request && request->resultStyle.region == style.region,
                "pin request carries region snapshot");
        require(hasSamePixels(waitForPinnedResult(fixture.service(), *request), result),
                "pin output must use the same compound mask");
    }
}

void exportWorkerReleasesSharedDerivedContours(bool points) {
    ExportFixture fixture(points);
    QPainterPath ellipse;
    ellipse.addEllipse(QRectF(0, 0, 40, 30));
    ScreenshotResultStyle style;
    style.region = ScreenshotRegionGeometry::fromPath(ellipse, ScreenshotRegionType::Curve)
                       .subtracted(QRect(10, 10, 10, 10));
    style.shadowWidth = 3;
    const int scale = points ? 2 : 1;
    const auto layout = ScreenshotResultCompositor::layoutForContent(
        QSize(40, 30) * scale, ScreenshotResultCompositor::scaledStyle(style, scale));
    style.region->clearDerivedCache();
    const auto coldBytes = style.region->retainedBytesEstimate();
    for (const bool clipboard : {false, true}) {
        require(!style.region->path(1.5).isEmpty(), "warm export contour");
        require(style.region->retainedBytesEstimate() > coldBytes, "warm contour has storage");
        const auto result =
            clipboard ? waitForResult(
                            [&](QObject* receiver, auto callback) {
                                return fixture.service().requestSelectionClipboard(
                                    QRect(0, 0, 40, 30), style, receiver, std::move(callback));
                            },
                            [](ScreenshotSelectionClipboardResult value) { return value.image; })
                      : waitForResult(
                            [&](QObject* receiver, auto callback) {
                                return fixture.service().requestSelectionResult(
                                    QRect(0, 0, 40, 30), style, receiver, std::move(callback));
                            },
                            [](QImage value) { return value; });
        require(result.size() == layout.outputRect.size(),
                "export uses the fixture's backing scale");
        require(style.region->retainedBytesEstimate() == coldBytes,
                "worker releases shared derived contours before publishing its result");
    }
}

void flattenedExportsIgnoreOversizedHistory() {
    ExportFixture fixture;
    require(fixture.isValid(), "oversized history export fixture must initialize");
    auto& runtime = fixture.runtime();
    auto& service = fixture.service();
    QJsonArray points;
    for (int i = 0; i < 8192; ++i)
        points.append(QJsonArray{10.0 + double(i) / 8192 * 50.0, 30.0 + std::sin(i * 0.07) * 20.0});
    const auto stroke =
        QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                  {QStringLiteral("operations"),
                                   QJsonArray{QJsonObject{
                                       {QStringLiteral("type"), QStringLiteral("freehand")},
                                       {QStringLiteral("points"), points}}}}})
            .toJson(QJsonDocument::Compact);
    // The deleted strokes remain in the undo history and exceed the full-session limit.
    for (int round = 0; round < 24; ++round) {
        require(!runtime.applyAnnotationTransaction(stroke).isEmpty(),
                "create a historical stroke");
        SnowCanvasRuntimeEditor editor(runtime);
        require(editor.deleteAllElements(), "delete the historical stroke");
    }
    const auto annotation = QByteArrayLiteral(
        R"({"version":1,"operations":[{"type":"rectangle","bounds":[12,14,16,10],"style":{"fill":[255,0,255,255],"stroke":[0,0,0,0]}}]})");
    require(!runtime.applyAnnotationTransaction(annotation).isEmpty(),
            "commit a visible annotation");
    require(runtime.serializeDocumentSession().isEmpty() &&
                !runtime.serializeDocumentSnapshot().isEmpty(),
            "fixture exceeds the full-session limit with a small current document");

    const QRect selection(5, 6, 40, 30);
    const auto capture = fixture.displaySnapshot();
    const auto expected =
        runtime.renderToImage(selection, selection.size(), {{capture, QRectF(capture.rect())}});
    require(!expected.isNull() && !hasSamePixels(expected, capture.copy(selection)),
            "reference image must include the current annotation");

    const auto saved = waitForResult(
        [&](QObject* receiver, auto callback) {
            return service.requestSelectionResult(selection, {}, receiver, std::move(callback));
        },
        [](QImage image) { return image; });
    require(hasSamePixels(saved, expected),
            "image export preserves annotations with large history");

    const auto copied = waitForResult(
        [&](QObject* receiver, auto callback) {
            return service.requestSelectionClipboard(selection, {}, receiver, std::move(callback));
        },
        [](ScreenshotSelectionClipboardResult result) {
            require(result.isValid(),
                    "clipboard export prepares a valid payload with large history");
            return std::move(result.image);
        });
    require(hasSamePixels(copied, expected),
            "clipboard export preserves annotations with large history");

    const auto pin = service.preparePinnedSelection(selection, {});
    require(pin.has_value(), "prepare the flattened pin request");
    require(hasSamePixels(waitForPinnedResult(service, *pin), expected),
            "flattened pin preserves annotations with large history");
}

void exportWorkerReleasesDocumentSnapshotsBeforeCompletion() {
    ExportFixture fixture;
    const QRect selection(0, 0, 40, 30);
    const auto expected = fixture.displaySnapshot().copy(selection);
    const auto placement = fixture.service().prepareClipboardPlacement(selection, {});
    require(placement.has_value(), "prepare snapshot lifetime clipboard placement");
    for (int mode = 0; mode < 3; ++mode) {
        const auto baseline =
            snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount;
        auto snapshot = fixture.runtime().smartEraseSnapshot();
        const std::weak_ptr<const SnowCanvasSmartEraseSnapshot::Data> lifetime = snapshot.data;
        fixture.runtime().restoreSmartEraseSnapshot(snapshot);
        snapshot = {};
        const auto result = waitForResult(
            [&](QObject* receiver, auto callback) {
                bool scheduled = false;
                if (mode == 0) {
                    scheduled = fixture.service().requestSelectionResult(selection, {}, receiver,
                                                                         std::move(callback));
                } else if (mode == 1) {
                    scheduled = fixture.service().requestSelectionClipboard(
                        selection, {}, receiver,
                        [placement,
                         callback = std::move(callback)](ScreenshotSelectionClipboardResult value) {
                            const auto metadata =
                                decodeScreenshotClipboardPlacement(value.payload.placementBytes());
                            require(metadata && metadata->windowRect == placement->windowRect &&
                                        metadata->rasterSize == value.image.size(),
                                    "releasing export snapshots must preserve clipboard placement");
                            callback(std::move(value.image));
                        });
                } else {
                    const auto request = fixture.service().preparePinnedSelection(selection, {});
                    require(request.has_value(), "prepare snapshot lifetime pin request");
                    scheduled = fixture.service().schedulePinnedSelection(
                        *request, receiver,
                        [receiver, callback = std::move(callback)](
                            ScreenshotPinnedSelectionRequest,
                            ScreenshotPinnedSelectionResultHandle value) {
                            require(value.subscribe(
                                        receiver,
                                        [callback](bool success, QImage image) {
                                            require(success,
                                                    "snapshot lifetime pin export must succeed");
                                            callback(std::move(image));
                                        }),
                                    "subscribe snapshot lifetime pin result");
                        });
                }
                require(
                    snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount >
                        baseline,
                    "accepted exports reserve activity before worker submission completes");
                require(fixture.runtime().clearDocumentPreservingViewports(),
                        "retire the capture document while its export is queued");
                return scheduled;
            },
            [&](QImage image) {
                require(
                    snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount > 0,
                    "export completion retains activity through result consumption");
                require(lifetime.expired(),
                        "completed exports must release worker and request snapshot ownership");
                return image;
            });
        require(hasSamePixels(result, expected), "released export state must leave output intact");
    }
}

void clipboardPlacementMatchesDirectPin() {
    for (const bool points : {false, true}) {
        ExportFixture fixture(points);
        for (const auto& [type, width] : {std::pair{ScreenshotSelectionBorderType::Shadow, 0},
                                          std::pair{ScreenshotSelectionBorderType::Shadow, 4},
                                          std::pair{ScreenshotSelectionBorderType::Border, 4}}) {
            ScreenshotResultStyle style;
            style.borderType = type;
            style.shadowWidth = style.borderWidth = width;
            style.shadowOffset = QPoint(-12, 7);
            style.borderOffset = QPoint(11, -8);
            style.cornerRadius = 6;
            QPainterPath ellipse;
            ellipse.addEllipse(QRectF(0, 0, 20, 15));
            style.region = ScreenshotRegionGeometry::fromPath(ellipse, ScreenshotRegionType::Curve);
            const QRect selection(10, 10, 20, 15);
            const auto direct = fixture.service().preparePinnedSelection(selection, style);
            require(direct.has_value(), "direct placement must be prepared");
            const auto snapshot = fixture.service().prepareClipboardPlacement(selection, style);
            require(snapshot && snapshot->windowRect == direct->geometry.nativeGeometry &&
                        snapshot->placement.windowSize == direct->initialWindowSize,
                    "clipboard snapshot differs from direct pin geometry");
            bool received = false;
            const auto result = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionClipboard(selection, style, receiver,
                                                                       std::move(callback));
                },
                [&](ScreenshotSelectionClipboardResult value) {
                    const auto metadata =
                        decodeScreenshotClipboardPlacement(value.payload.placementBytes());
                    require(metadata && metadata->windowRect == direct->geometry.nativeGeometry &&
                                metadata->rasterSize == value.image.size(),
                            "composited clipboard raster loses the direct pin's platform geometry");
                    const auto appearance =
                        decodeScreenshotClipboardAppearance(value.payload.appearanceBytes());
                    require(appearance && appearance->rasterSize == value.image.size() &&
                                appearance->borderAppearance ==
                                    ScreenshotSelectionRasterPlan::make(
                                        selection.size() * (points ? 2 : 1), points ? 2.0 : 1.0,
                                        style, {})
                                        .frame(),
                            "scaled clipboard raster loses its reference outline");
                    received = true;
                    return value.image;
                });
            require(received && !result.isNull(), "clipboard placement export must complete");
            const auto saved = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                    std::move(callback));
                },
                [](QImage image) { return image; });
            const auto pinned = waitForPinnedResult(fixture.service(), *direct);
            require(hasSamePixels(saved, result) && hasSamePixels(saved, pinned),
                    "copy, save and pin must share a shifted effect's placement and pixels");
        }
    }
}

QImage compactedReference(SnowCanvasRuntime& runtime, const QRect& selection, const QSize& pixels,
                          const QList<CanvasExportSource>& sources,
                          const ScreenshotResultStyle& style, qreal scale,
                          ScreenshotLayoutCompaction options) {
    const auto full = runtime.renderToImage(selection, pixels, sources);
    auto outputStyle = ScreenshotResultCompositor::scaledStyle(style, scale);
    const auto plan =
        makeScreenshotLayoutCompactionPlan(*style.region, pixels, scale, options,
                                           outputStyle.effectWidth(), outputStyle.effectOffset());
    require(plan.isValid(), "reference plan");
    QImage content(plan.outputSize, QImage::Format_ARGB32_Premultiplied);
    content.fill(Qt::transparent);
    QPainter painter(&content);
    if (!plan.changed)
        painter.drawImage(QPoint(), full);
    else
        for (const auto& tile : plan.tiles)
            painter.drawImage(tile.destination, full, tile.source);
    painter.end();
    outputStyle = compactedScreenshotResultStyle(outputStyle, plan);
    const auto background =
        renderScreenshotSelectionBackground(sources, selection, pixels, outputStyle, &plan);
    return ScreenshotResultCompositor::compose(content, outputStyle, 1.0, 1.0, background);
}

void fractionalCompactionUsesRenderedBands() {
    ExportFixture fixture(true);
    const QRect selection(0, 0, 40, 30);
    QPainterPath path;
    path.addRect(0, 0, 10.25, 30);
    path.addRect(11.75, 0, 28.25, 30);
    ScreenshotResultStyle style;
    style.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
    const ScreenshotLayoutCompaction options{true, 10};
    const auto frozen = fixture.service().freezeSelectionResult(selection, style, options);
    const auto image =
        waitForResult([&](QObject* receiver,
                          auto callback) { return frozen.load(receiver, std::move(callback)); },
                      [](QImage result) { return result; });
    // At 1x the bands touch. At 2x a two-pixel gap becomes 20 pixels.
    require(image.size() == QSize(98, 60) && frozen.frame.sourceSize == image.size() &&
                frozen.frame.region && !frozen.frame.region->path().contains(QPointF(30, 20)) &&
                !qAlpha(image.pixel(30, 20)),
            "capture geometry uses the physical render grid");
    const auto pin = fixture.service().preparePinnedSelection(selection, style, options);
    std::optional<ScreenshotPinnedSelectionRequest> delivered;
    require(pin && hasSamePixels(waitForPinnedResult(fixture.service(), *pin, &delivered), image) &&
                delivered && delivered->rasterFrame == frozen.frame,
            "pinning uses the same two islands as the physical render");
    const auto copied = waitForResult(
        [&](QObject* receiver, auto callback) {
            return fixture.service().requestSelectionClipboard(selection, style, receiver,
                                                               std::move(callback), options);
        },
        [&](ScreenshotSelectionClipboardResult result) {
            auto metadata = decodeScreenshotClipboardAppearance(result.payload.appearanceBytes());
            require(metadata && metadata->borderAppearance == frozen.frame,
                    "clipboard geometry agrees with the rendered islands");
            return result.image;
        });
    require(hasSamePixels(image, copied), "clipboard and capture pixels agree");
}

void compactionOutputsAgree() {
    fractionalCompactionUsesRenderedBands();
    for (bool points : {false, true}) {
        ExportFixture fixture(points);
        const QRect selection(5, 5, 30, 20);
        const qreal backing = points ? 2.0 : 1.0;
        const QList<CanvasExportSource> sources{
            {fixture.displaySnapshot(), points ? QRectF(0, 0, 40, 30) : QRectF(0, 0, 80, 60)}};
        QRegion geometry(QRect(0, 0, 8, 20));
        geometry += QRect(20, 0, 10, 20);
        ScreenshotResultStyle style{3, 2, QColor(0, 0, 0, 160), ScreenshotRegionGeometry(geometry)};
        for (const auto& [percent, offset] :
             {std::pair{0, QPoint()}, std::pair{50, QPoint()}, std::pair{100, QPoint()},
              std::pair{50, QPoint(5, -6)}}) {
            style.backgroundOpacityPercent = percent;
            style.shadowOffset = offset;
            // Each 2-pixel shadow adds 4x4 when centered, or 7x8 at (+5, -6).
            const QSize logicalPadding = offset.isNull() ? QSize(4, 4) : QSize(7, 8);
            for (int spacing : {0, 4, 20}) {
                const ScreenshotLayoutCompaction options{true, spacing};
                const auto expected = compactedReference(
                    fixture.runtime(), selection,
                    screenshotSelectionRenderedPixelSize(selection.size(), backing), sources, style,
                    backing, options);
                const QSize windowSize(18 + spacing + 2 * logicalPadding.width(),
                                       20 + logicalPadding.height());
                require(expected.size() == windowSize * backing,
                        "export spacing must separate the full rendered shadow footprints");
                const auto saved = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionResult(
                            selection, style, receiver, std::move(callback), options);
                    },
                    [](QImage image) { return image; });
                require(hasSamePixels(saved, expected),
                        "compacted saved output must match reference");
                const auto request =
                    fixture.service().preparePinnedSelection(selection, style, options);
                require(request && request->layoutPlan && request->layoutPlan->changed &&
                            request->initialWindowSize == windowSize &&
                            request->contentCanvasRect.topLeft() == selection.topLeft(),
                        "pin metadata must use compacted bounds at the original selection origin");
                const auto pinned = waitForPinnedResult(fixture.service(), *request);
                require(hasSamePixels(pinned, saved),
                        "pin and save must use identical compacted rasters");
                const auto copied = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionClipboard(
                            selection, style, receiver, std::move(callback), options);
                    },
                    [&](ScreenshotSelectionClipboardResult result) {
                        require(result.isValid(), "compacted clipboard payload");
                        const auto placement =
                            decodeScreenshotClipboardPlacement(result.payload.placementBytes());
                        const auto appearance =
                            decodeScreenshotClipboardAppearance(result.payload.appearanceBytes());
                        require(placement && appearance &&
                                    placement->windowRect == request->geometry.nativeGeometry &&
                                    appearance->borderAppearance ==
                                        ScreenshotSelectionRasterPlan::make(
                                            screenshotSelectionRenderedPixelSize(selection.size(),
                                                                                 backing),
                                            backing, style, options)
                                            .frame(),
                                "clipboard and pin metadata must agree");
                        return result.image;
                    });
                require(hasSamePixels(copied, saved),
                        "clipboard and save must use identical compacted rasters");
                const qreal scale = backing * 1.25;
                const auto scaled = waitForResult(
                    [&](QObject* receiver, auto callback) {
                        return fixture.service().requestSelectionResultAtScale(
                            selection, style, 1.25, receiver, std::move(callback), options);
                    },
                    [](QImage image) { return image; });
                const auto scaledExpected = compactedReference(
                    fixture.runtime(), selection,
                    screenshotSelectionRenderedPixelSize(selection.size(), scale), sources, style,
                    scale, options);
                require(hasSamePixels(scaled, scaledExpected),
                        "scaled compaction must preserve pixel rounding");
            }
        }
    }
}

void compactionAcrossMixedDpiSources() {
    ScreenshotDisplaySession displays;
    QList<CanvasExportSource> sources;
    for (int i = 0; i < 2; ++i) {
        CapturedDisplayModel display;
        display.active = true;
        display.canvasUsesPoints = true;
        display.backingScale = i + 1;
        display.physicalRect = QRect(40 * i, 0, 40, 30);
        display.capturedLogicalRect = display.physicalRect;
        display.canvasRect = display.physicalRect;
        display.imageSourceCanvasRect = display.physicalRect;
        display.image = patternedImage(QSize(40, 30) * (i + 1), 7 + i);
        display.screen = QGuiApplication::primaryScreen();
        QImage expected = display.image;
        if (i == 0) {
            display.cursorPixelRect = QRect(12, 12, 4, 4);
            display.cursorPatch = display.image.copy(display.cursorPixelRect);
            display.cursorPatch.setPixelColor(1, 1, Qt::black);
            display.image.setPixelColor(13, 13, Qt::white);
            expected.setPixelColor(13, 13, Qt::black);
            displays.cursorVisible = true;
        }
        sources.append({expected, display.imageSourceCanvasRect});
        displays.appendDisplay(std::move(display));
    }
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    SnowCanvasRuntime runtime;
    ScreenshotExportService service({displays, runtime, geometry});
    const QRect selection(10, 5, 60, 20);
    const ScreenshotResultStyle style{
        2, 2, Qt::black,
        ScreenshotRegionGeometry(QRegion(0, 0, 10, 20).united(QRegion(40, 0, 20, 20)))};
    const auto spec = screenshotSelectionRenderSpec(displays, selection);
    const auto expected = compactedReference(runtime, selection, spec.pixelSize, sources, style,
                                             spec.scale, {true, 3});
    const auto actual = waitForResult(
        [&](QObject* receiver, auto callback) {
            return service.requestSelectionResult(selection, style, receiver, std::move(callback),
                                                  {true, 3});
        },
        [](QImage image) { return image; });
    require(hasSamePixels(actual, expected),
            "mixed-DPI layers must retain their original sampling scale");
}

void compactionPreservesSamplingEffects() {
    for (const auto type : {SnowCanvasFilterType::Mosaic, SnowCanvasFilterType::GaussianBlur,
                            SnowCanvasFilterType::Emboss, SnowCanvasFilterType::Brightness}) {
        ExportFixture fixture;
        SnowCanvasWidget canvas(fixture.runtime());
        canvas.resize(80, 60);
        canvas.show();
        QCoreApplication::processEvents();
        require(canvas.setViewportCamera(40, 30, 1), "compaction camera");
        require(canvas.setCanvasTool(SnowCanvasTool::RectangleFilter), "compaction filter tool");
        SnowCanvasFilterStyle filter;
        filter.type = type;
        filter.strength = 0.7;
        require(canvas.setCanvasFilterStyle(filter, SnowCanvasFilterStylePropertyType |
                                                        SnowCanvasFilterStylePropertyStrength),
                "compaction filter style");
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(5, 5), canvas.mapToGlobal(QPoint(5, 5)),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent move(QEvent::MouseMove, QPointF(75, 55), canvas.mapToGlobal(QPoint(75, 55)),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(75, 55),
                            canvas.mapToGlobal(QPoint(75, 55)), Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QCoreApplication::sendEvent(&canvas, &press);
        QCoreApplication::sendEvent(&canvas, &move);
        QCoreApplication::sendEvent(&canvas, &release);
        require(canvas.canvasHistoryState().canUndo, "compaction filter must commit");
        const QRect selection(10, 5, 60, 45);
        QRegion region(QRect(0, 0, 20, 45));
        region += QRect(40, 0, 20, 45);
        const ScreenshotResultStyle style{0, 0, Qt::black, ScreenshotRegionGeometry(region)};
        const QList<CanvasExportSource> sources{{fixture.displaySnapshot(), QRectF(0, 0, 80, 60)}};
        // Regions clip the capture before document rendering. Compare tiled
        // filtering against a full scene using that same transparent backdrop,
        // preserving the original source frame and filter phase before compaction.
        const auto backdrop =
            ScreenshotResultCompositor::compose(fixture.displaySnapshot().copy(selection), style);
        const auto full =
            fixture.runtime().renderToImage(selection, selection.size(), sources, backdrop);
        const auto plan =
            makeScreenshotLayoutCompactionPlan(*style.region, selection.size(), 1, {true, 3});
        QImage expected(plan.outputSize, QImage::Format_ARGB32_Premultiplied);
        expected.fill(Qt::transparent);
        QPainter painter(&expected);
        for (const auto& tile : plan.tiles)
            painter.drawImage(tile.destination, full, tile.source);
        painter.end();
        const auto actual = waitForResult(
            [&](QObject* receiver, auto callback) {
                return fixture.service().requestSelectionResult(selection, style, receiver,
                                                                std::move(callback), {true, 3});
            },
            [](QImage image) { return image; });
        if (!hasSamePixels(actual, expected)) {
            std::cerr << "Filter mismatch: " << int(type) << '\n';
        }
        require(hasSamePixels(actual, expected),
                "compaction must retain the original filter sampling frame");
    }
}

void editablePinSnapshotsRetainCoordinatesAndHistory() {
    for (const qreal scale : {1.0, 1.25, 2.0}) {
        for (const QPoint origin : {QPoint(120, 75), QPoint(-90, -60)}) {
            ScreenshotDisplaySession displays;
            CapturedDisplayModel display;
            display.active = true;
            display.canvasUsesPoints = true;
            display.backingScale = scale;
            display.physicalRect = QRect(origin, QSize(80, 60));
            display.capturedLogicalRect = display.physicalRect;
            display.canvasRect = display.physicalRect;
            display.imageSourceCanvasRect = display.physicalRect;
            display.image = patternedImage(QSize(qRound(80 * scale), qRound(60 * scale)), 6);
            display.screen = QGuiApplication::primaryScreen();
            const auto image = display.image;
            displays.appendDisplay(std::move(display));
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            displays.displayAt(0).screen = QGuiApplication::primaryScreen();
            SnowCanvasRuntime runtime;
            const auto operation =
                QStringLiteral(
                    R"({"version":1,"operations":[{"type":"rectangle","bounds":[%1,%2,30,15],"style":{"fill":[255,0,0,255]}}]})")
                    .arg(origin.x() + 12)
                    .arg(origin.y() + 12)
                    .toUtf8();
            require(!runtime.applyAnnotationTransaction(operation).isEmpty() &&
                        !runtime.applyAnnotationTransaction(operation).isEmpty() && runtime.undo(),
                    "editable source has committed content and a redo branch");
            ScreenshotExportService service({displays, runtime, geometry});
            const QRect selection(origin + QPoint(10, 5), QSize(60, 45));
            ScreenshotResultStyle style{3, 4, Qt::black};
            style.shadowOffset = QPoint(11, -5);
            style.borderOffset = QPoint(-9, 6);
            style.region = ScreenshotRegionGeometry(QRegion(0, 0, 20, 45) + QRect(40, 0, 20, 45));
            if (origin.x() > 0) {
                style.borderType = ScreenshotSelectionBorderType::Border;
                style.borderWidth = 3;
                style.borderColor = Qt::cyan;
                style.backgroundOpacityPercent = 25;
            }
            const auto annotated = waitForResult(
                [&](QObject* receiver, auto callback) {
                    return service.requestSelectionResult(selection, style, receiver,
                                                          std::move(callback));
                },
                [](QImage result) { return result; });
            SnowCanvasRuntime clean;
            ScreenshotExportService cleanService({displays, clean, geometry});
            const auto cleanRequest = cleanService.preparePinnedSelection(selection, style);
            require(cleanRequest.has_value(), "prepare a styled background reference");
            const auto expected = waitForPinnedResult(cleanService, *cleanRequest);
            require(!hasSamePixels(expected, annotated),
                    "the reference background excludes visible annotations");
            const auto request = service.prepareEditablePinnedSelection(selection, style);
            require(request && !request->canvasSession.isEmpty() &&
                        !request->layoutCompaction.enabled &&
                        request->contentCanvasRect == QRectF(selection) &&
                        request->surfaceCanvasRect == cleanRequest->surfaceCanvasRect,
                    "editable pin uses original coordinates and correct backing resolution");
            SnowCanvasRuntime imported;
            require(imported.restoreDocumentSession(request->canvasSession) &&
                        imported.documentCheckpoint() == runtime.documentCheckpoint() &&
                        imported.canUndo() && imported.canRedo(),
                    "editable request contains full document history");
            const auto actual = waitForPinnedResult(service, *request, nullptr, nullptr, [&] {
                require(runtime.clearDocumentPreservingViewports(),
                        "tear down the source document after scheduling the pin");
                displays.displayAt(0).image = {};
            });
            require(hasSamePixels(actual, expected),
                    "editable pins use the same styled background rendering without annotations");
            require(image.isDetached(), "completed pin rendering releases the full capture");
            require(imported.redo() && imported.undo() && imported.undo() &&
                        !imported.hasDocumentContent(),
                    "imported history supports redo and undo to an empty canvas");
        }
    }
    ExportFixture fixture;
    require(!fixture.service().prepareEditablePinnedSelection({}, {}).has_value(),
            "invalid editable selections are rejected");
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--editable-pin-only"))) {
        editablePinSnapshotsRetainCoordinatesAndHistory();
        return EXIT_SUCCESS;
    }
    if (app.arguments().contains(QStringLiteral("--gap-annotations-only"))) {
        compoundExportsPreserveAnnotationsInGaps();
        return EXIT_SUCCESS;
    }
    if (app.arguments().contains(QStringLiteral("--compaction-only"))) {
        compactionOutputsAgree();
        compactionAcrossMixedDpiSources();
        compactionPreservesSamplingEffects();
        return EXIT_SUCCESS;
    }
    if (app.arguments().contains(QStringLiteral("--fractional-dpi"))) {
        fractionalDpiExportsPreserveCapturePixels();
        return EXIT_SUCCESS;
    }
    screenshotExportsRetainSrgb();
    clipboardPlacementMatchesDirectPin();
    selectionClipboardSnapshotsExportSettings();
    fractionalDpiExportsPreserveCapturePixels();
    exportWorkerReleasesSharedDerivedContours(false);
    exportWorkerReleasesSharedDerivedContours(true);
    flattenedExportsIgnoreOversizedHistory();
    exportWorkerReleasesDocumentSnapshotsBeforeCompletion();
    compoundExportsSnapshotTheirGeometry();
    compoundExportsPreserveAnnotationsInGaps();
    pointSelectionRetainsBackingPixelsAndScalesEffects();
    styledClipboardResultRetainsPngTransparency();
    selectionClipboardPreservesEffects();
    pinnedSelectionMaterializesCompositedImage();
    selectionWorkerPreservesAngleTypography();
    pinnedSelectionPreservesFiltersAfterUndoRedo();
    std::cout << "All screenshot export service tests passed\n";
    return EXIT_SUCCESS;
}
