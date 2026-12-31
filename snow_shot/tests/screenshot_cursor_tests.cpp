#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotselectionbackground.h"
#include "snow_shot/presentation/screenshotsourceimagecomposer.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QPainter>
#include <QMouseEvent>
#include <QThread>

#include <cstdlib>
#include <iostream>
#include <memory>

namespace {
void requireCursor(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

CapturedDisplayModel cursorDisplay(const QSize& size) {
    CapturedDisplayModel display;
    display.active = true;
    display.physicalRect = QRect(QPoint(), size);
    display.canvasRect = display.physicalRect;
    display.image = QImage(size, QImage::Format_RGBA8888);
    display.image.fill(QColor(20, 40, 60));
    display.cursorPixelRect = QRect(size.width() / 2, size.height() / 2, 16, 24);
    display.cursorPatch = QImage(display.cursorPixelRect.size(), QImage::Format_RGBA8888);
    display.cursorPatch.fill(QColor(200, 100, 50));
    return display;
}

void clippedCursorKeepsFractionalPreviewValid() {
    auto display = cursorDisplay({1000, 706});
    display.imageSourceCanvasRect = QRect(0, 0, 750, 530);
    display.cursorPixelRect = QRect(200, 701, 32, 5);
    display.cursorPatch = QImage(display.cursorPixelRect.size(), QImage::Format_RGBA8888);
    display.cursorPatch.fill(QColor(0, 0, 255, 128));
    const auto source = screenshotDisplayImageSource(display, true);
    requireCursor(source.isLayered(), "a bottom-clipped cursor must keep the preview valid");
    const QRectF bounds(display.imageSourceCanvasRect);
    for (const auto& layer : source.layers)
        requireCursor(bounds.contains(layer.destinationCanvasRect),
                      "fractional cursor layers must stay inside the capture");
    requireCursor(source.layers.last().destinationCanvasRect.bottom() == bounds.bottom(),
                  "a clipped cursor must end exactly at the canvas edge");
}

void scaledDocumentsKeepNativeCursorEdges() {
    // A 32x24 document may refer to a higher resolution capture. Every output
    // should filter the visible native pixels, including at clipped window edges.
    SnowCanvasRuntime runtime;
    const QRect canvas(0, 0, 32, 24);
    for (auto format : {QImage::Format_ARGB32, QImage::Format_ARGB32_Premultiplied}) {
        for (auto origin : {QPoint(0, 0), QPoint(20, 20), QPoint(62, 46)}) {
            QImage base(64, 48, format);
            base.fill(QColor(43, 82, 132, 169));
            base.setPixelColor(origin, Qt::white);
            QImage flat = base;
            flat.setPixelColor(origin, Qt::black);
            flat.setPixelColor(origin + QPoint(1, 1), QColor(32, 75, 90, 184));
            const QRect rect(origin, QSize(2, 2));
            const ScreenshotCursorPatch cursor{flat.copy(rect), rect};
            const QList<CanvasExportSource> reference{{flat, canvas}};
            for (auto size : {QSize(16, 12), canvas.size(), QSize(49, 37), base.size(),
                              QSize(96, 72), QSize(128, 96)}) {
                QList<CanvasExportSource> sources;
                for (const auto& layer :
                     screenshotImageLayers(base, canvas, cursor, true, canvas, size)) {
                    requireCursor(layer.isValid(), "cursor rows must stay inside the canvas");
                    sources.append({layer.image, layer.imageCanvasRect, layer.coverage()});
                }
                const auto actual = runtime.renderToImage(canvas, size, sources);
                const auto expected = runtime.renderToImage(canvas, size, reference);
                requireCursor(!actual.isNull() && actual == expected,
                              "resizing a document must preserve occlusion and window alpha");
            }
        }
    }
}

void scaledExportsPreserveCursorOcclusion() {
    SnowCanvasRuntime runtime;
    for (const auto format : {QImage::Format_RGB32, QImage::Format_ARGB32_Premultiplied}) {
        QImage base(64, 48, format);
        base.fill(QColor(0, 0, 0, 128));
        base.setPixelColor(21, 21, Qt::white);
        QImage pointer = base.copy(20, 20, 4, 4);
        pointer.setPixelColor(1, 1, Qt::black);
        pointer.setPixelColor(3, 3, QColor(170, 0, 0, 192));
        const ScreenshotCursorPatch cursor{pointer, QRect(20, 20, 4, 4)};
        const QRect bounds(-12, -8, 64, 48);
        const QRect selection(-8, -4, 48, 40);
        const auto flattened = cursor.composited(base);
        const QList<CanvasExportSource> reference{{flattened, bounds}};
        for (const auto size :
             {QSize(24, 20), QSize(36, 30), QSize(37, 31), QSize(72, 60), QSize(96, 80)}) {
            QList<CanvasExportSource> sources;
            for (const auto& layer :
                 screenshotImageLayers(base, bounds, cursor, true, selection, size)) {
                requireCursor(layer.image.constBits() == base.constBits() ||
                                  layer.image.height() < base.height(),
                              "cursor filtering must keep unaffected rows shared");
                sources.append({layer.image, layer.imageCanvasRect, layer.coverage()});
            }
            const auto actual = runtime.renderToImage(selection, size, sources);
            const auto expected = runtime.renderToImage(selection, size, reference);
            requireCursor(
                !actual.isNull() && actual == expected,
                "scaled exports must filter visible cursor pixels together with the base");
            ScreenshotResultStyle style;
            style.shadowWidth = 1;
            style.backgroundOpacityPercent = 100;
            const auto background =
                renderScreenshotSelectionBackground(sources, selection, size, style);
            requireCursor(!background.isNull() &&
                              background == renderScreenshotSelectionBackground(
                                                reference, selection, size, style),
                          "selection backgrounds must paint translucent cursor rows only once");
        }
        requireCursor(base.pixelColor(21, 21) == QColor(Qt::white),
                      "scaled export must leave the clean source available for cursor toggles");
    }
}

void rendererDetachesOnDestruction() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    {
        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
    }
    requireCursor(canvas.customRenderer() == nullptr,
                  "renderer destruction must remove the borrowed canvas callback");
    {
        ScreenshotCanvasRenderer replacement(canvas);
        {
            ScreenshotCanvasRenderer previous(canvas);
            canvas.setCustomRenderer(&replacement);
        }
        requireCursor(canvas.customRenderer() == &replacement,
                      "old renderer destruction must preserve its replacement");
    }
    SnowCanvasRuntime destroyedCanvasRuntime;
    auto destroyedCanvas = std::make_unique<SnowCanvasWidget>(destroyedCanvasRuntime);
    auto renderer = std::make_unique<ScreenshotCanvasRenderer>(*destroyedCanvas);
    destroyedCanvas->setCustomRenderer(renderer.get());
    destroyedCanvas.reset();
    renderer.reset();
}
} // namespace

void cursorTogglesPreserveAnnotationsAndSmartEraseHistory();

void runScreenshotCursorTests() {
    rendererDetachesOnDestruction();
    cursorTogglesPreserveAnnotationsAndSmartEraseHistory();
    scaledExportsPreserveCursorOcclusion();
    clippedCursorKeepsFractionalPreviewValid();
    scaledDocumentsKeepNativeCursorEdges();
    {
        auto display = cursorDisplay({120, 90});
        display.cursorPatch.fill(QColor(0, 0, 255, 128));
        const auto shown = screenshotDisplayImageSource(display, true);
        const auto hidden = screenshotDisplayImageSource(display, false);
        const auto point = display.cursorPixelRect.center();
        QList<CanvasExportSource> sources;
        for (const auto& layer : shown.layers) {
            if (layer.image.size() == display.image.size())
                requireCursor(layer.image.constBits() == display.image.constBits() &&
                                  !layer.coverage().isEmpty(),
                              "clipped layers must share the clean raster");
            sources.push_back({layer.image, layer.imageCanvasRect, layer.coverage()});
        }
        SnowCanvasRuntime runtime;
        const auto exported =
            runtime.renderToImage(display.canvasRect, display.image.size(), sources);
        ScreenshotDisplaySession session;
        session.appendDisplay(display);
        session.cursorVisible = true;
        const auto recognized = composeScreenshotSourceSelection(session, display.canvasRect);
        requireCursor(
            exported.pixelColor(point) == QColor(0, 0, 255, 128) &&
                recognized.pixelColor(point) == exported.pixelColor(point) &&
                recognized.pixelColor(1, 1) == display.image.pixelColor(1, 1),
            "export and recognition must preserve the replacement and surrounding pixels");
        requireCursor(
            materializeScreenshotImageSource(shown, display.canvasRect, display.image.size())
                        .pixelColor(point) == QColor(0, 0, 255, 128) &&
                shown.layers.size() == 5 &&
                shown.layers.back().cleanImage.constBits() == display.image.constBits() &&
                shown.layers.back().cleanCanvasRect == display.canvasRect &&
                shown.layers.back().image.constBits() == display.cursorPatch.constBits() &&
                hidden.materializedImage.constBits() == display.image.constBits(),
            "a filtered window patch must preserve alpha and the clean smart erase donor");
    }
    for (const qreal scale : {1.0, 1.5, 2.0}) {
        auto display = cursorDisplay({120, 90});
        display.cursorPatch =
            display.cursorPatch.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        display.cursorPatch.setPixelColor(3, 4, QColor(10, 20, 158));
        display.cursorPatch.setPixelColor(4, 4, display.image.pixelColor(64, 49));
        display.cursorPatch.setPixelColor(5, 4, QColor(0, 0, 42, 192));
        display.canvasUsesPoints = scale != 1.0;
        display.backingScale = scale;
        display.canvasRect = QRect(-40, -20, qRound(120 / scale), qRound(90 / scale));
        display.imageSourceCanvasRect = display.canvasRect;
        ScreenshotDisplaySession session;
        session.appendDisplay(display);
        session.cursorAvailable = true;
        const auto cleanPointer = display.image.constBits();
        const auto patchPointer = display.cursorPatch.constBits();
        const auto rect = screenshotCursorCanvasRect(display);
        requireCursor(rect == QRectF(-40 + 60 / scale, -20 + 45 / scale, 16 / scale, 24 / scale),
                      "cursor patch must map through image pixels into desktop canvas points");
        const auto queued = screenshotDisplayImageSource(display, true);
        for (bool visible : {false, true, false, true}) {
            session.cursorVisible = visible;
            const auto source = screenshotDisplayImageSource(display, visible);
            const auto preview = materializeScreenshotImageSource(
                source, QRectF(display.canvasRect), display.image.size());
            requireCursor(
                !preview.isNull() && preview.pixelColor(62, 47) ==
                                         (visible ? QColor(200, 100, 50) : QColor(20, 40, 60)),
                "preview must show the captured patch and reversibly restore clean pixels");
            requireCursor(
                preview.pixelColor(63, 49) ==
                        (visible ? QColor(10, 20, 158) : QColor(20, 40, 60)) &&
                    preview.pixelColor(64, 49) == QColor(20, 40, 60),
                "filtered edges blend once and transparent cursor pixels reveal the base");
            const auto sample = screenshotCapturePixelAt(display.image, display.cursorPatch,
                                                         display.cursorPixelRect, QPoint(65, 49));
            requireCursor(!visible ||
                              preview.pixelColor(65, 49).rgba() ==
                                  qRgba(sample.red, sample.green, sample.blue, sample.alpha),
                          "color sampling and presentation must agree at premultiplied edges");
            QList<CanvasExportSource> sources;
            for (const auto& layer : screenshotDisplayImageLayers(display, visible))
                sources.push_back({layer.image, layer.imageCanvasRect, layer.coverage()});
            SnowCanvasRuntime runtime;
            const QImage exported =
                runtime.renderToImage(display.canvasRect, display.image.size(), sources);
            requireCursor(exported == preview,
                          "preview and export must use identical cursor pixels");
            const QImage recognized = composeScreenshotSourceSelection(session, display.canvasRect);
            requireCursor(!recognized.isNull() &&
                              recognized.pixelColor(62, 47) == preview.pixelColor(62, 47),
                          "recognition and color sampling sources must share cursor visibility");
            const auto frozenOutput = materializeScreenshotImageSource(
                queued, QRectF(display.canvasRect), display.image.size());
            requireCursor(frozenOutput.pixelColor(62, 47) == QColor(200, 100, 50),
                          "queued output must retain its captured visibility after later toggles");
            requireCursor(display.image.constBits() == cleanPointer &&
                              display.cursorPatch.constBits() == patchPointer,
                          "visibility toggles must not detach retained desktop or cursor images");
        }
    }
}

void cursorTogglesPreserveAnnotationsAndSmartEraseHistory() {
    const auto display = cursorDisplay({120, 90});
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(display.image.size());
    canvas.show();
    QApplication::processEvents();
    static_cast<void>(canvas.setViewportCamera(60, 45, 1));
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    renderer.setImageSource(screenshotDisplayImageSource(display, false));
    const auto drag = [&](QPointF start, QPointF end) {
        QMouseEvent press(QEvent::MouseButtonPress, start, start, start, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QMouseEvent move(QEvent::MouseMove, end, end, end, Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, end, end, end, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QCoreApplication::sendEvent(&canvas, &press);
        QCoreApplication::sendEvent(&canvas, &move);
        QCoreApplication::sendEvent(&canvas, &release);
    };
    requireCursor(canvas.setCanvasTool(SnowCanvasTool::Shape),
                  "activate cursor annotation fixture");
    SnowCanvasShapeStyle shape;
    shape.fill = QColor(Qt::green);
    shape.stroke = QColor(Qt::green);
    shape.strokeWidth = 1;
    requireCursor(canvas.setCanvasShapeStylePatch(shape,
                                                  SnowCanvasShapeStylePropertyFillColor |
                                                      SnowCanvasShapeStylePropertyStrokeColor |
                                                      SnowCanvasShapeStylePropertyStrokeWidth,
                                                  SnowCanvasShapeKind::Rectangle),
                  "configure cursor annotation fixture");
    drag(QPointF(62, 47), QPointF(73, 60));
    requireCursor(canvas.setCanvasTool(SnowCanvasTool::RectangleFilter), "activate eraser fixture");
    SnowCanvasFilterStyle filter;
    filter.type = SnowCanvasFilterType::SmartErase;
    requireCursor(canvas.setCanvasFilterStyle(filter, SnowCanvasFilterStylePropertyType),
                  "configure eraser fixture");
    drag(QPointF(10, 10), QPointF(20, 20));
    const auto exportImage = [&](bool visible) {
        QList<CanvasExportSource> sources;
        for (const auto& layer : screenshotDisplayImageLayers(display, visible))
            sources.push_back({layer.image, layer.imageCanvasRect, layer.coverage()});
        return runtime.renderToImage(display.canvasRect, display.image.size(), sources);
    };
    QElapsedTimer eraseTimer;
    eraseTimer.start();
    while (eraseTimer.elapsed() < 10000 &&
           exportImage(false).pixelColor(15, 15) != QColor(20, 40, 60)) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    requireCursor(exportImage(false).pixelColor(15, 15) == QColor(20, 40, 60),
                  "smart erase fixture must finish reconstruction before cursor toggles");
    const auto history = runtime.serializeDocumentHistory();
    const auto revision = runtime.documentRevision();
    requireCursor(runtime.canUndo() && !history.isEmpty(), "fixture must retain editable history");
    for (bool visible : {true, false, true, false}) {
        renderer.setImageSource(screenshotDisplayImageSource(display, visible),
                                screenshotCursorCanvasRect(display));
        requireCursor(
            runtime.serializeDocumentHistory() == history &&
                runtime.documentRevision() == revision && runtime.canUndo(),
            "cursor toggles must preserve annotations, eraser commands, and undo history");
        const auto exported = exportImage(visible);
        requireCursor(exported.pixelColor(66, 53) == QColor(Qt::green),
                      "cursor patches must remain below annotations");
        requireCursor(exported.pixelColor(15, 15) == QColor(20, 40, 60),
                      "cursor toggles must keep completed smart erase results ready for export");
    }
    canvas.setCustomRenderer(nullptr);
}
