// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/image/imagecontentgeometry.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "canvas_preferences_test_support.h"
#include "physical_key_test_support.h"

#include <QApplication>
#include <QEnterEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPointingDevice>
#include <QTabletEvent>
#include <QWheelEvent>
#include <QtMath>
#include <array>
#include <cmath>
#include <stdexcept>

namespace {
using namespace snow_shot::presentation;
using snow_shot::ImageCropEffect;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

QImage renderWidget(QWidget& widget, qreal dpr) {
    QImage image(QSize(qCeil(widget.width() * dpr), qCeil(widget.height() * dpr)),
                 QImage::Format_RGB32);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::magenta);
    QPainter painter(&image);
    widget.render(&painter);
    return image;
}

void drawExportedPreview(QPainter& painter, const QRectF& imageRect, const QImage& exported) {
    painter.save();
    // The editor composites its complete scene over the host background. Source and
    // SourceOver can round differently during resampling, even for opaque source pixels.
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    const auto deviceRect = painter.deviceTransform().mapRect(imageRect);
    const QSize deviceSize(qRound(deviceRect.width()), qRound(deviceRect.height()));
    painter.setRenderHint(QPainter::SmoothPixmapTransform, deviceSize != exported.size());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(imageRect, Qt::IntersectClip);
    painter.drawImage(imageRect, exported);
    painter.restore();
}

void mouse(SnowCanvasWidget& canvas, QEvent::Type type, QPointF point,
           Qt::MouseButton button = Qt::NoButton, Qt::MouseButtons buttons = Qt::NoButton,
           Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(type, point, point, canvas.mapToGlobal(point), button, buttons, modifiers);
    QApplication::sendEvent(&canvas, &event);
    QApplication::processEvents();
}

void drag(SnowCanvasWidget& canvas, QPointF start, QPointF end,
          QEvent::Type press = QEvent::MouseButtonPress) {
    mouse(canvas, press, start, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
}

QJsonArray records(const SnowCanvasRuntime& runtime, const QString& kind) {
    const auto elementSlots = QJsonDocument::fromJson(runtime.serializeDocumentSession())
                                  .object()
                                  .value(QStringLiteral("document"))
                                  .toObject()
                                  .value(QStringLiteral("slots"))
                                  .toArray();
    QJsonArray result;
    for (const auto& slot : elementSlots) {
        if (slot.toObject().value(QStringLiteral("data")).toObject().contains(kind))
            result.append(slot);
    }
    return result;
}

QJsonObject rectangle(const SnowCanvasRuntime& runtime) {
    const auto shapes = records(runtime, QStringLiteral("Rectangle"));
    require(shapes.size() == 1, "canvas fixture retains exactly one rectangle");
    return shapes.first()
        .toObject()
        .value(QStringLiteral("data"))
        .toObject()
        .value(QStringLiteral("Rectangle"))
        .toObject();
}

struct Fixture {
    ImageEditingDocument document;
    ImageEditingCanvas canvas;

    explicit Fixture(QWidget* parent = nullptr) : canvas(document, parent) {
        canvas.resize(480, 400);
        canvas.show();
        QApplication::processEvents();
        ImageEditingSource source;
        source.image = QImage(240, 160, QImage::Format_ARGB32_Premultiplied);
        source.image.fill(QColor(40, 50, 60));
        source.canvasRect = QRectF(0, 0, 240, 160);
        require(document.load(source), "load canvas fixture image");
        canvas.setMode(ImageEditingCanvas::Mode::Draw);
        require(canvas.setViewportCamera(120, 80, 1), "use a deterministic image camera");
        require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate canvas shape tool");
    }

    QPointF view(QPointF canvasPoint) const {
        return canvas.canvasToViewTransform().map(canvasPoint);
    }

    void addRectangle(const QRectF& bounds) {
        const QJsonObject operation{
            {QStringLiteral("type"), QStringLiteral("rectangle")},
            {QStringLiteral("bounds"),
             QJsonArray{bounds.x(), bounds.y(), bounds.width(), bounds.height()}},
            {QStringLiteral("style"),
             QJsonObject{{QStringLiteral("fill"), QJsonArray{255, 0, 0, 255}},
                         {QStringLiteral("stroke"), QJsonArray{0, 0, 0, 0}}}}};
        require(!document.runtime()
                     .applyAnnotationTransaction(
                         QJsonDocument(
                             QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("operations"), QJsonArray{operation}}})
                             .toJson(QJsonDocument::Compact))
                     .isEmpty(),
                "add canvas fixture rectangle");
        require(canvas.resetEditingState(), "clear fixture selection");
        require(canvas.setCanvasTool(SnowCanvasTool::Shape), "restore shape tool");
    }

    void selectRectangle() {
        const auto id = records(document.runtime(), QStringLiteral("Rectangle"))
                            .first()
                            .toObject()
                            .value(QStringLiteral("id"))
                            .toObject();
        SnowCanvasRuntimeEditor editor(document.runtime());
        require(editor.select(static_cast<quint32>(id.value(QStringLiteral("index")).toInt()),
                              static_cast<quint32>(id.value(QStringLiteral("generation")).toInt())),
                "select canvas fixture rectangle");
        QApplication::processEvents();
    }

    QImage exported() {
        return document.runtime().renderToImage(document.bounds(), document.image().size(),
                                                {{document.image(), document.bounds()}});
    }
};

ImageEditingSource patternedSource() {
    ImageEditingSource source;
    source.image = QImage(640, 400, QImage::Format_ARGB32_Premultiplied);
    source.canvasRect = QRectF(-25.5, 17.25, 320, 200);
    for (int y = 0; y < source.image.height(); ++y) {
        for (int x = 0; x < source.image.width(); ++x) {
            source.image.setPixelColor(
                x, y,
                QColor((x * 17 + y * 3) % 256, (x * 5 + y * 19) % 256, (x * 11 + y * 7) % 256));
        }
    }
    return source;
}

class PaintRegions final : public QObject {
  public:
    QRegion painted;
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Paint)
            painted += static_cast<QPaintEvent*>(event)->region();
        return false;
    }
};

void firstAndLastFilterRepaintTheImageNearActualSize() {
    Fixture fixture;
    auto source = patternedSource();
    source.image = source.image.copy(0, 0, 448, 320);
    source.canvasRect = source.image.rect();
    require(fixture.document.load(source), "load the patterned image");
    auto& canvas = fixture.canvas;
    // At 100.1% both device dimensions still round to the native pixel counts.
    require(canvas.setViewportCamera(224, 160, 1.001), "use a nearly pixel-aligned zoom");
    QApplication::processEvents();
    auto before = renderWidget(canvas, 1);
    PaintRegions events;
    canvas.installEventFilter(&events);
    const auto check = [&] {
        QApplication::processEvents();
        const auto damage = events.painted;
        const auto cached = renderWidget(canvas, 1);
        canvas.SnowCanvasWidget::clearRenderState();
        const auto fresh = renderWidget(canvas, 1);
        events.painted = {};
        require(cached == fresh, "the retained scene must match a fresh render");
        require(before != fresh, "the filter transition must change the image");
        require(!damage.contains(canvas.rect().topLeft()) &&
                    !damage.contains(canvas.rect().bottomRight()),
                "changing the image sampling grid must leave the editor margins alone");
        for (int y = 0; y < fresh.height(); ++y)
            for (int x = 0; x < fresh.width(); ++x)
                if (before.pixel(x, y) != fresh.pixel(x, y))
                    require(damage.contains(QPoint(x, y)),
                            "a presentation change must repaint the resampled background");
        before = fresh;
    };
    require(
        !fixture.document.runtime()
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[210,120,30,20],"style":{"filter":"inversion"}}]})"))
             .isEmpty(),
        "create the first filter");
    check();
    require(canvas.undo(), "remove the last filter");
    check();
    require(canvas.redo(), "restore the first filter");
    check();
}

void backgroundCallbacksPreserveTileProjection() {
    Fixture fixture;
    auto source = patternedSource();
    for (int y = 0; y < source.image.height(); ++y)
        for (int x = 0; x < source.image.width(); ++x) {
            auto color = source.image.pixelColor(x, y);
            color.setAlpha((x * 11 + y * 17) % 256);
            source.image.setPixelColor(x, y, color);
        }
    require(fixture.document.load(source), "load translucent tile projection fixture");
    for (const qreal dpr : {1.0, 1.25, 2.0}) {
        const SnowCanvasRenderContext context{QRect(0, 0, 480, 320),
                                              QRegion(QRect(111, 73, 97, 81)),
                                              QTransform(1.25, 0, 0, 1.25, 90.25, 31.5), dpr};
        for (const bool original : {false, true}) {
            QImage expected(QSize(qCeil(97 * dpr), qCeil(81 * dpr)),
                            QImage::Format_ARGB32_Premultiplied);
            expected.setDevicePixelRatio(dpr);
            expected.fill(Qt::transparent);
            auto actual = expected;
            QPainter reference(&expected);
            reference.translate(-111, -73);
            reference.setRenderHint(QPainter::SmoothPixmapTransform, true);
            reference.drawImage(context.canvasToViewTransform.mapRect(source.canvasRect),
                                source.image);
            reference.end();
            QPainter painter(&actual);
            painter.translate(-111, -73);
            if (original)
                fixture.canvas.customRenderer()->renderOriginalBackground(painter, context);
            else
                fixture.canvas.customRenderer()->renderBeforeCanvas(painter, context);
            painter.end();
            require(actual == expected,
                    "image backgrounds retain tile offsets, camera projection, DPR and alpha");
        }
    }
}

void filtersAndErasersMatchExportedImage() {
    const auto source = patternedSource();
    for (const auto type : {SnowCanvasFilterType::Inversion, SnowCanvasFilterType::GaussianBlur,
                            SnowCanvasFilterType::RestoreBackground}) {
        for (const bool pen : {false, true}) {
            Fixture fixture;
            require(fixture.document.load(source), "load patterned effect fixture");
            const auto center = source.canvasRect.center();
            require(fixture.canvas.setViewportCamera(center.x(), center.y(), 1),
                    "position effect fixture camera");
            if (type == SnowCanvasFilterType::RestoreBackground)
                fixture.addRectangle(source.canvasRect.adjusted(20, 20, -20, -20));
            const auto tool =
                type == SnowCanvasFilterType::RestoreBackground
                    ? (pen ? SnowCanvasTool::BrushEraser : SnowCanvasTool::RectangleEraser)
                    : (pen ? SnowCanvasTool::PenFilter : SnowCanvasTool::RectangleFilter);
            require(fixture.document.runtime().setQuickSelectionDisabledTools({tool}),
                    "effect gestures create new elements over existing annotations");
            if (type != SnowCanvasFilterType::RestoreBackground)
                require(fixture.canvas.setCanvasFilterStyle(
                            {type, 0.65, 1.0, 24}, SnowCanvasFilterStylePropertyType |
                                                       SnowCanvasFilterStylePropertyStrength |
                                                       SnowCanvasFilterStylePropertyOpacity |
                                                       SnowCanvasFilterStylePropertyStrokeWidth),
                        "configure effect fixture");
            require(fixture.canvas.setCanvasBrushEraserCreationStyle({24}),
                    "configure brush eraser fixture");
            for (int stroke = 0; stroke < 2; ++stroke) {
                require(fixture.canvas.setCanvasTool(tool), "activate effect fixture tool");
                drag(fixture.canvas,
                     fixture.view(source.canvasRect.topLeft() + QPointF(70 + stroke * 35, 45)),
                     fixture.view(source.canvasRect.topLeft() + QPointF(250, 155 - stroke * 25)));
                require(fixture.canvas.resetEditingState() &&
                            fixture.canvas.setCanvasTool(SnowCanvasTool::Select),
                        "hide effect selection and cursor overlays");
                // Warm the retained source raster before the next edit damages a subregion.
                static_cast<void>(fixture.canvas.grab());
            }
            const auto exported = fixture.exported();
            require(exported != source.image, "effect fixture changes document pixels");
            for (const qreal zoom : {1.0, 1.5}) {
                require(fixture.canvas.setViewportCamera(center.x() + 5.25, center.y() - 3.5, zoom),
                        "pan and zoom effect fixture");
                const auto imageRect =
                    fixture.canvas.canvasToViewTransform().mapRect(source.canvasRect);
                const auto verifyPreview = [&](const QImage& actual) {
                    const qreal dpr = actual.devicePixelRatio();
                    QImage expected(actual.size(), actual.format());
                    expected.setDevicePixelRatio(dpr);
                    expected.fill(Qt::transparent);
                    QPainter reference(&expected);
                    drawExportedPreview(reference, imageRect, exported);
                    reference.end();
                    // Exclude widget chrome and image-edge clipping; compare every document
                    // pixel across the effect boundary and the untouched surrounding image.
                    const auto interior = QTransform::fromScale(dpr, dpr)
                                              .mapRect(imageRect.adjusted(2, 2, -2, -2))
                                              .toAlignedRect()
                                              .intersected(actual.rect());
                    require(actual.copy(interior) == expected.copy(interior),
                            qPrintable(QStringLiteral("effect preview matches export (type %1, "
                                                      "pen %2, zoom %3, DPR %4)")
                                           .arg(static_cast<int>(type))
                                           .arg(pen)
                                           .arg(zoom)
                                           .arg(dpr)));
                };
                verifyPreview(fixture.canvas.grab().toImage());
                // Exercise fractional sampling on every run, regardless of the display DPR.
                for (const qreal dpr : {1.0, 1.25, 1.5, 2.0})
                    verifyPreview(renderWidget(fixture.canvas, dpr));
            }
        }
    }
}

void effectsCompositeOverTheHostBackground() {
    class Checkerboard final : public QWidget {
      public:
        static void paint(QPainter& painter, const QRect& bounds) {
            painter.fillRect(bounds, Qt::white);
            constexpr int tile = 10;
            for (int y = 0; y < bounds.height(); y += tile)
                for (int x = 0; x < bounds.width(); x += tile)
                    if ((x / tile + y / tile) % 2)
                        painter.fillRect(QRect(x, y, tile, tile), QColor(240, 240, 240));
        }
        void paintEvent(QPaintEvent*) override {
            QPainter painter(this);
            paint(painter, rect());
        }
    };
    for (const auto tool : {SnowCanvasTool::RectangleFilter, SnowCanvasTool::PenFilter,
                            SnowCanvasTool::RectangleEraser, SnowCanvasTool::BrushEraser}) {
        for (const int alpha : {255, 96}) {
            for (const bool spotlight : {false, true}) {
                Checkerboard host;
                host.resize(480, 400);
                Fixture fixture;
                fixture.canvas.setParent(&host);
                fixture.canvas.setGeometry(host.rect());
                fixture.canvas.show();
                host.show();
                QApplication::processEvents();
                ImageEditingSource source;
                source.image = QImage(240, 160, QImage::Format_ARGB32_Premultiplied);
                source.image.fill(QColor(245, 245, 245, alpha));
                // Transparent pixels touch an image edge and the eraser's path.
                QPainter sourcePainter(&source.image);
                sourcePainter.setCompositionMode(QPainter::CompositionMode_Source);
                sourcePainter.fillRect(QRect(0, 60, 100, 50), Qt::transparent);
                sourcePainter.end();
                source.canvasRect = QRectF(-25.5, 17.25, 240, 160);
                require(fixture.document.load(source), "load host composition fixture");
                const auto center = source.canvasRect.center();
                require(fixture.canvas.setViewportCamera(center.x(), center.y(), 1),
                        "position host composition fixture");
                const bool eraser =
                    tool == SnowCanvasTool::RectangleEraser || tool == SnowCanvasTool::BrushEraser;
                if (eraser)
                    fixture.addRectangle(source.canvasRect.adjusted(20, 20, -20, -20));
                if (spotlight) {
                    require(
                        !fixture.document.runtime()
                             .applyAnnotationTransaction(QByteArrayLiteral(
                                 R"({"version":1,"operations":[{"type":"spotlight","bounds":[90,70,30,20]}]})"))
                             .isEmpty(),
                        "add a source-grid spotlight backdrop");
                    require(fixture.canvas.setCanvasSpotlightConfig({QColor(20, 40, 60), 0.4}),
                            "configure translucent spotlight backdrop");
                }
                require(fixture.document.runtime().setQuickSelectionDisabledTools({tool}),
                        "effect gestures create new elements");
                require(fixture.canvas.setCanvasFilterStyle(
                            {SnowCanvasFilterType::Inversion, 1, 1, 24},
                            SnowCanvasFilterStylePropertyType |
                                SnowCanvasFilterStylePropertyStrength |
                                SnowCanvasFilterStylePropertyOpacity |
                                SnowCanvasFilterStylePropertyStrokeWidth),
                        "configure host composition filter");
                require(fixture.canvas.setCanvasBrushEraserCreationStyle({24}),
                        "configure host composition eraser");
                require(fixture.canvas.setCanvasTool(tool), "activate host composition effect");
                drag(fixture.canvas, fixture.view(source.canvasRect.topLeft() + QPointF(35, 35)),
                     fixture.view(source.canvasRect.topLeft() + QPointF(150, 95)));
                require(fixture.canvas.resetEditingState() &&
                            fixture.canvas.setCanvasTool(SnowCanvasTool::Select),
                        "hide effect controls");
                const auto exported = fixture.exported();
                require(!exported.isNull() && exported != source.image,
                        "host composition fixture applies its effect");
                for (const qreal zoom : {0.65, 1.2}) {
                    require(fixture.canvas.setViewportCamera(center.x() + 0.25, center.y() - 0.35,
                                                             zoom),
                            "place image edges between physical pixels");
                    const auto imageRect =
                        fixture.canvas.canvasToViewTransform().mapRect(source.canvasRect);
                    for (const qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                        QImage expected(
                            QSize(qCeil(host.width() * dpr), qCeil(host.height() * dpr)),
                            QImage::Format_RGB32);
                        expected.setDevicePixelRatio(dpr);
                        QPainter reference(&expected);
                        Checkerboard::paint(reference, host.rect());
                        drawExportedPreview(reference, imageRect, exported);
                        reference.end();
                        auto actual = renderWidget(host, dpr);
                        require(actual == expected,
                                qPrintable(QStringLiteral("complete preview composites over host "
                                                          "(tool %1, alpha %2, spotlight %3, "
                                                          "zoom %4, DPR %5)")
                                               .arg(static_cast<int>(tool))
                                               .arg(alpha)
                                               .arg(spotlight)
                                               .arg(zoom)
                                               .arg(dpr)));
                        // Repainting disjoint edge strips must restore the parent before
                        // compositing alpha again, while retaining the unexposed center.
                        const QRegion damage =
                            QRegion(host.rect()) - QRegion(QRect(180, 150, 120, 100));
                        // Qt's clipped bilinear spans can round differently from full spans;
                        // independently compose the export with the same damage region.
                        reference.begin(&expected);
                        reference.setClipRegion(damage);
                        Checkerboard::paint(reference, host.rect());
                        drawExportedPreview(reference, imageRect, exported);
                        reference.end();
                        QPainter painter(&actual);
                        host.render(&painter, damage.boundingRect().topLeft(), damage);
                        painter.end();
                        require(actual == expected,
                                "partial edge repaints preserve alpha and the untouched center");
                    }
                }
            }
        }
    }
}

void resizeControlsRemainVisibleAndUsableAtEveryImageEdge() {
    struct Edge {
        QRectF shape;
        QPointF handle;
        QPointF dragOffset;
        QRectF externalArea;
    };
    // Selection frames sit four view pixels outside the shape. Each sampled
    // area lies wholly beyond the image, where clipping used to hide the handle.
    const std::array edges{
        Edge{{1, 50, 50, 40}, {-3, 46}, {-16, -10}, {-7, 41, 7, 11}},
        Edge{{189, 50, 50, 40}, {243, 46}, {16, -10}, {241, 41, 7, 11}},
        Edge{{90, 1, 50, 40}, {86, -3}, {-10, -16}, {81, -7, 11, 7}},
        Edge{{90, 119, 50, 40}, {144, 163}, {10, 16}, {139, 161, 11, 7}},
    };
    for (const auto& edge : edges) {
        Fixture fixture;
        fixture.addRectangle(edge.shape);
        const auto area =
            fixture.canvas.canvasToViewTransform().mapRect(edge.externalArea).toAlignedRect();
        const auto withoutControl = fixture.canvas.grab(area).toImage();
        const auto exported = fixture.exported();
        fixture.selectRectangle();
        require(fixture.canvas.grab(area).toImage() != withoutControl,
                "selection resize controls remain visible beyond every image edge");
        require(fixture.exported() == exported, "editor controls do not enter exported pixels");
        const auto before = rectangle(fixture.document.runtime());
        drag(fixture.canvas, fixture.view(edge.handle),
             fixture.view(edge.handle + edge.dragOffset));
        require(rectangle(fixture.document.runtime()) != before &&
                    records(fixture.document.runtime(), QStringLiteral("Rectangle")).size() == 1,
                "an outside-image resize control modifies the existing shape");
    }
}

void rotationAndTextControlsRemainUsableOutsideImage() {
    Fixture rotation;
    rotation.addRectangle({90, 1, 50, 40});
    const auto rotationPoint = rotation.view({115, -23});
    const QRect rotationArea(rotationPoint.toPoint() - QPoint(6, 6), QSize(13, 13));
    const auto withoutRotation = rotation.canvas.grab(rotationArea).toImage();
    rotation.selectRectangle();
    require(rotation.canvas.grab(rotationArea).toImage() != withoutRotation,
            "the rotation control remains visible above the image");
    drag(rotation.canvas, rotationPoint, rotationPoint + QPointF(25, 10));
    require(
        std::abs(
            rectangle(rotation.document.runtime()).value(QStringLiteral("rotation")).toDouble()) >
            0.1,
        "the outside-image rotation control rotates the existing shape");

    for (const auto press : {QEvent::MouseButtonPress, QEvent::MouseButtonDblClick}) {
        Fixture text;
        text.addRectangle({90, 119, 50, 40});
        const auto textPoint = text.view({115, 183});
        const QRect textArea(textPoint.toPoint() - QPoint(6, 6), QSize(13, 13));
        const auto withoutText = text.canvas.grab(textArea).toImage();
        text.selectRectangle();
        require(text.canvas.grab(textArea).toImage() != withoutText,
                "the attached-text control remains visible below the image");
        drag(text.canvas, textPoint, textPoint, press);
        require(text.canvas.hasActiveTextEditing(),
                "single and double clicks on external controls open attached text editing");
        QKeyEvent input(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("A"));
        QApplication::sendEvent(&text.canvas, &input);
        mouse(text.canvas, QEvent::MouseButtonPress, textPoint, Qt::LeftButton, Qt::LeftButton);
        mouse(text.canvas, QEvent::MouseButtonRelease, textPoint, Qt::LeftButton, Qt::NoButton);
        require(text.canvas.hasActiveTextEditing(),
                "an active inline editor remains interactive outside the image");
        QKeyEvent commit(QEvent::KeyPress, Qt::Key_Return, Qt::ControlModifier);
        QApplication::sendEvent(&text.canvas, &commit);
        require(!text.canvas.hasActiveTextEditing() &&
                    records(text.document.runtime(), QStringLiteral("Text")).size() == 1,
                "attached text commits as a single existing-shape editing operation");
    }
}

void documentPixelsRemainClippedWhileControlsAreVisible() {
    Fixture fixture;
    const QRect external =
        fixture.canvas.canvasToViewTransform().mapRect(QRectF(-12, 56, 8, 28)).toAlignedRect();
    const auto emptyPixels = fixture.canvas.grab(external).toImage();
    fixture.addRectangle({-15, 50, 30, 40});
    require(fixture.canvas.grab(external).toImage() == emptyPixels,
            "document pixels extending past the image remain clipped in the editor");
    const auto exported = fixture.exported();
    require(exported.size() == fixture.document.image().size() &&
                exported.pixelColor(0, 70) == QColor(Qt::red),
            "export keeps image dimensions and includes the visible part of the annotation");
    fixture.selectRectangle();
    require(fixture.exported() == exported,
            "export excludes selection overlays beyond image edges");
}

void blankOutsideGesturesCannotCreateAnnotations() {
    for (const auto tool :
         {SnowCanvasTool::Shape, SnowCanvasTool::Arrow, SnowCanvasTool::Text,
          SnowCanvasTool::FreeDraw, SnowCanvasTool::PenFilter, SnowCanvasTool::BrushEraser}) {
        for (const auto press : {QEvent::MouseButtonPress, QEvent::MouseButtonDblClick}) {
            Fixture fixture;
            require(fixture.canvas.setCanvasTool(tool), "activate outside-gesture fixture tool");
            const auto before = fixture.document.checkpoint();
            drag(fixture.canvas, fixture.view({-30, 80}), fixture.view({100, 80}), press);
            require(fixture.document.checkpoint() == before &&
                        !fixture.canvas.hasActiveTextEditing(),
                    "blank outside-image mouse gestures cannot create annotations or drafts");
        }
    }
    Fixture fixture;
    require(fixture.canvas.setCanvasTool(SnowCanvasTool::FreeDraw), "activate native tablet tool");
    const auto before = fixture.document.checkpoint();
    const QPointingDevice pen(
        QStringLiteral("image editor test pen"), 54, QInputDevice::DeviceType::Stylus,
        QPointingDevice::PointerType::Pen,
        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 3);
    const auto tablet = [&](QEvent::Type type, QPointF position, quint64 timestamp) {
        QTabletEvent event(type, &pen, position, fixture.canvas.mapToGlobal(position), 0.5, 0, 0, 0,
                           0, 0, Qt::NoModifier,
                           type == QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton,
                           type == QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton);
        event.setTimestamp(timestamp);
        QApplication::sendEvent(&fixture.canvas, &event);
    };
    tablet(QEvent::TabletPress, fixture.view({-30, 80}), 100);
    tablet(QEvent::TabletMove, fixture.view({100, 80}), 110);
    tablet(QEvent::TabletRelease, fixture.view({100, 80}), 120);
    require(fixture.document.checkpoint() == before,
            "blank outside-image native tablet gestures cannot create annotations");

    fixture.canvas.setMode(ImageEditingCanvas::Mode::CropRows);
    int crops = 0;
    fixture.canvas.stripRequested = [&](ImageEditingStrip, QPoint) { ++crops; };
    drag(fixture.canvas, fixture.view({-30, 80}), fixture.view({100, 120}));
    require(crops == 0, "crop gestures still require an image starting point");
    drag(fixture.canvas, fixture.view({100, 80}), fixture.view({100, 120}));
    require(crops == 1, "inside-image crop gestures remain functional");
}

QRect changedPixels(const QImage& before, const QImage& after) {
    QRect changed;
    for (int y = 0; y < before.height(); ++y)
        for (int x = 0; x < before.width(); ++x)
            if (before.pixel(x, y) != after.pixel(x, y))
                changed |= QRect(x, y, 1, 1);
    return changed;
}

void requireBlueStripGuide(const QImage& image, QRectF guide) {
    const qreal dpr = image.devicePixelRatio();
    const auto pixels = QTransform::fromScale(dpr, dpr)
                            .mapRect(guide.adjusted(-2, -2, 2, 2))
                            .toAlignedRect()
                            .intersected(image.rect());
    int blue = 0;
    for (int y = pixels.top(); y <= pixels.bottom(); ++y)
        for (int x = pixels.left(); x <= pixels.right(); ++x) {
            const auto color = image.pixelColor(x, y);
            blue += color.blue() > color.green() + 25 && color.green() > color.red() + 10;
        }
    const auto minimum = std::max(guide.width(), guide.height()) * dpr / 8;
    require(blue > minimum, "strip boundaries have the shared blue dashed guides");
}

void cropGuidesTrackRoundedImagePixels() {
    for (const auto mode :
         {ImageEditingCanvas::Mode::CropRows, ImageEditingCanvas::Mode::CropColumns}) {
        Fixture fixture;
        auto source = patternedSource();
        source.image.fill(QColor(40, 50, 60));
        require(fixture.document.load(source), "load crop guide image with offset scaled bounds");
        fixture.canvas.setMode(mode);
        const bool rows = mode == ImageEditingCanvas::Mode::CropRows;
        const auto bounds = fixture.document.bounds();
        // Both image axes use two source pixels per canvas unit.
        const auto hover = bounds.topLeft() + QPointF(63.2, 52.7);
        const auto snapped = bounds.topLeft() + QPointF(63, 52.5);
        for (const qreal zoom : {0.75, 1.0, 1.25}) {
            require(fixture.canvas.setViewportCamera(bounds.center().x() + 8,
                                                     bounds.center().y() - 7, zoom),
                    "zoom and pan the crop guide fixture");
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(&fixture.canvas, &leave);
            std::array<QImage, 3> before;
            const std::array<qreal, 3> dprs{1.0, 1.25, 2.0};
            for (size_t i = 0; i < dprs.size(); ++i)
                before[i] = renderWidget(fixture.canvas, dprs[i]);
            mouse(fixture.canvas, QEvent::MouseMove, fixture.view(hover));
            const QRectF guide = fixture.canvas.canvasToViewTransform().mapRect(
                rows ? QRectF(bounds.x(), snapped.y(), bounds.width(), 0)
                     : QRectF(snapped.x(), bounds.y(), 0, bounds.height()));
            for (size_t i = 0; i < dprs.size(); ++i) {
                const auto after = renderWidget(fixture.canvas, dprs[i]);
                requireBlueStripGuide(after, guide);
                const auto expected = QTransform::fromScale(dprs[i], dprs[i])
                                          .mapRect(guide.adjusted(-2, -2, 2, 2))
                                          .toAlignedRect();
                const auto changed = changedPixels(before[i], after);
                require(!changed.isEmpty() && expected.contains(changed),
                        "hover paints only the guide at the rounded source-pixel boundary");
                const auto imageRect =
                    QTransform::fromScale(dprs[i], dprs[i])
                        .mapRect(fixture.canvas.canvasToViewTransform().mapRect(bounds))
                        .toAlignedRect();
                require(imageRect.contains(changed), "crop guides stay within the image");
            }
            mouse(fixture.canvas, QEvent::MouseMove,
                  fixture.view(bounds.topLeft() - QPointF(5, 5)));
            require(renderWidget(fixture.canvas, 1) == before[0],
                    "moving outside the image removes the crop guide");
        }
        require(fixture.document.image() == source.image && !fixture.document.dirty() &&
                    fixture.exported() == source.image,
                "hover guides leave document pixels, history, and exported images unchanged");
    }
}

void cropGuidesRemainVisibleAtImageEdges() {
    for (const auto mode :
         {ImageEditingCanvas::Mode::CropRows, ImageEditingCanvas::Mode::CropColumns}) {
        for (const auto color : {Qt::black, Qt::white}) {
            Fixture fixture;
            ImageEditingSource source;
            source.image = QImage(240, 160, QImage::Format_ARGB32_Premultiplied);
            source.image.fill(color);
            source.canvasRect = QRectF(0, 0, 240, 160);
            require(fixture.document.load(source), "load crop edge contrast fixture");
            require(fixture.canvas.setViewportCamera(120, 80, 1), "set crop edge camera");
            const auto before = renderWidget(fixture.canvas, 1);
            fixture.canvas.setMode(mode);
            for (const auto point : {QPointF(0.1, 0.1), QPointF(239.9, 159.9)}) {
                mouse(fixture.canvas, QEvent::MouseMove, fixture.view(point));
                const auto changed = changedPixels(before, renderWidget(fixture.canvas, 1));
                require(!changed.isEmpty(),
                        "crop guides remain visible at either image edge on light and dark images");
            }
        }
    }
}

void cropGuidesFollowPointerAndModeChanges() {
    Fixture fixture;
    fixture.canvas.actualSize();
    const auto before = renderWidget(fixture.canvas, 1);
    const auto point = fixture.view({83.3, 68.2});
    mouse(fixture.canvas, QEvent::MouseMove, point);
    fixture.canvas.setMode(ImageEditingCanvas::Mode::CropRows);
    require(renderWidget(fixture.canvas, 1) != before,
            "activating crop shows a guide at the existing pointer position");
    fixture.canvas.setMode(ImageEditingCanvas::Mode::Pan);
    require(renderWidget(fixture.canvas, 1) == before, "pan mode removes the crop guide");
    fixture.canvas.setMode(ImageEditingCanvas::Mode::CropColumns);
    const auto columns = renderWidget(fixture.canvas, 1);
    fixture.canvas.setMode(ImageEditingCanvas::Mode::Draw);
    require(renderWidget(fixture.canvas, 1) == before, "draw mode removes the crop guide");
    fixture.canvas.setMode(ImageEditingCanvas::Mode::CropColumns);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&fixture.canvas, &leave);
    require(renderWidget(fixture.canvas, 1) == before, "leaving the canvas removes the crop guide");
    QEnterEvent enter(point, point, fixture.canvas.mapToGlobal(point));
    QApplication::sendEvent(&fixture.canvas, &enter);
    require(renderWidget(fixture.canvas, 1) == columns,
            "entering the canvas restores the guide without requiring mouse motion");

    mouse(fixture.canvas, QEvent::MouseButtonPress, point, Qt::MiddleButton, Qt::MiddleButton);
    require(renderWidget(fixture.canvas, 1) == before, "panning hides the hover guide");
    const auto moved = point + QPointF(21, 13);
    mouse(fixture.canvas, QEvent::MouseMove, moved, Qt::NoButton, Qt::MiddleButton);
    mouse(fixture.canvas, QEvent::MouseButtonRelease, moved, Qt::MiddleButton);
    const auto verifyAtPointer = [&] {
        const auto bounds = fixture.document.bounds();
        const auto canvasPoint = fixture.canvas.canvasToViewTransform().inverted().map(moved);
        const auto pixel = fixture.document.imagePixelAt(canvasPoint);
        const qreal x =
            bounds.x() + qRound(pixel.x()) * bounds.width() / fixture.document.image().width();
        requireBlueStripGuide(renderWidget(fixture.canvas, 1),
                              fixture.canvas.canvasToViewTransform().mapRect(
                                  QRectF(x, bounds.y(), 0, bounds.height())));
    };
    verifyAtPointer();
    QWheelEvent wheel(moved, fixture.canvas.mapToGlobal(moved), {}, {0, 120}, Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&fixture.canvas, &wheel);
    verifyAtPointer();
    fixture.canvas.fit();
    verifyAtPointer();
}

void panReleasesTheCursorWhenMouseCaptureEnds() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    const auto point = fixture.view({120, 80});
    mouse(canvas, QEvent::MouseButtonPress, point, Qt::MiddleButton, Qt::MiddleButton);
    canvas.setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, Qt::IBeamCursor);
    require(canvas.cursor().shape() == Qt::ClosedHandCursor,
            "tool cursor updates cannot displace the active pan cursor");
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(&canvas, &ungrab);
    require(canvas.cursor().shape() == Qt::IBeamCursor,
            "losing mouse capture returns cursor control to the active drawing tool");
    const auto center = canvas.center();
    mouse(canvas, QEvent::MouseMove, point + QPointF(30, 16));
    require(canvas.center() == center, "hovering after a lost mouse grab cannot pan the image");
}

void cropPreviewsRepaintOnlyTheirDamageAndCancelCleanly() {
    for (const auto mode :
         {ImageEditingCanvas::Mode::CropRows, ImageEditingCanvas::Mode::CropColumns}) {
        Fixture fixture;
        fixture.canvas.setMode(mode);
        mouse(fixture.canvas, QEvent::MouseMove, fixture.view({26, 26}));
        QApplication::processEvents();
        const auto before = fixture.canvas.grab().toImage();
        PaintRegions events;
        fixture.canvas.installEventFilter(&events);
        mouse(fixture.canvas, QEvent::MouseButtonPress, fixture.view({20, 20}), Qt::LeftButton,
              Qt::LeftButton);
        const bool rows = mode == ImageEditingCanvas::Mode::CropRows;
        const auto guideAt = [&](qreal position) {
            const auto bounds = fixture.document.bounds();
            return fixture.canvas.canvasToViewTransform().mapRect(
                rows ? QRectF(bounds.x(), position, bounds.width(), 0)
                     : QRectF(position, bounds.y(), 0, bounds.height()));
        };
        requireBlueStripGuide(renderWidget(fixture.canvas, 1), guideAt(20));
        events.painted = {};
        mouse(fixture.canvas, QEvent::MouseMove, fixture.view({26, 26}), Qt::NoButton,
              Qt::LeftButton);
        const auto damage = events.painted.boundingRect();
        require(!damage.isEmpty() && (mode == ImageEditingCanvas::Mode::CropRows
                                          ? damage.height() < fixture.canvas.height() / 2
                                          : damage.width() < fixture.canvas.width() / 2),
                "crop motion repaints the preview strip without repainting the full canvas");
        const auto dragging = renderWidget(fixture.canvas, 1);
        requireBlueStripGuide(dragging, guideAt(20));
        requireBlueStripGuide(dragging, guideAt(26));
        PhysicalKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&fixture.canvas, &escape);
        QApplication::processEvents();
        require(fixture.canvas.grab().toImage() == before && !fixture.document.dirty(),
                "cancelling the preview restores the hover guide without editing the document");
        int crops = 0;
        fixture.canvas.stripRequested = [&](ImageEditingStrip strip, QPoint sample) {
            require(strip.axis == stripAxis(mode) && strip.start == 26 && strip.length() == 54 &&
                        sample == QPoint(80, 80),
                    "guides preserve the reverse drag's requested crop pixels");
            ++crops;
        };
        mouse(fixture.canvas, QEvent::MouseButtonPress, fixture.view({80, 80}), Qt::LeftButton,
              Qt::LeftButton);
        mouse(fixture.canvas, QEvent::MouseMove, fixture.view({26, 26}), Qt::NoButton,
              Qt::LeftButton);
        requireBlueStripGuide(renderWidget(fixture.canvas, 1), guideAt(80));
        requireBlueStripGuide(renderWidget(fixture.canvas, 1), guideAt(26));
        mouse(fixture.canvas, QEvent::MouseButtonRelease, fixture.view({26, 26}), Qt::LeftButton);
        require(
            crops == 1 && fixture.canvas.grab().toImage() == before,
            "releasing a reverse crop drag removes both boundaries and restores the hover guide");
    }
}

void stripMotionRepaintsOnlyChangedPixels() {
    for (const auto mode : {ImageEditingMode::CropRows, ImageEditingMode::CropColumns,
                            ImageEditingMode::ExpandRows, ImageEditingMode::ExpandColumns}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        const bool filtered = mode == ImageEditingMode::CropColumns;
        if (filtered)
            require(
                !fixture.document.runtime()
                     .applyAnnotationTransaction(QByteArrayLiteral(
                         R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[85,30,65,83],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
                     .isEmpty(),
                "blur the path of the moving crop edge");
        canvas.setMode(mode);
        canvas.setCropEffect({ImageCropEffect::Style::Wave, 8, Qt::transparent});
        require(canvas.setViewportCamera(120.25, 80.5, 1.375), "use a fractional strip camera");
        const bool rows = stripAxis(mode) == ImageStripAxis::Rows;
        const auto view = [&](double coordinate) {
            return fixture.view(rows ? QPointF(60, coordinate) : QPointF(coordinate, 60));
        };
        mouse(canvas, QEvent::MouseMove, view(30));
        PaintRegions events;
        canvas.installEventFilter(&events);
        mouse(canvas, QEvent::MouseMove, view(30.2));
        require(events.painted.isEmpty(), "hovering within a snapped boundary needs no paint");
        mouse(canvas, QEvent::MouseButtonPress, view(30.2), Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, view(130), Qt::NoButton, Qt::LeftButton);
        events.painted = {};
        mouse(canvas, QEvent::MouseMove, view(130.2), Qt::NoButton, Qt::LeftButton);
        require(events.painted.isEmpty(), "dragging within a snapped boundary needs no paint");

        auto before = renderWidget(canvas, 1);
        for (int end : {129, 97, 29, 2, 30, 75}) {
            events.painted = {};
            mouse(canvas, QEvent::MouseMove, view(end), Qt::NoButton, Qt::LeftButton);
            const auto damage = events.painted;
            const auto after = renderWidget(canvas, 1);
            require(before != after, "moving across a boundary changes the preview");
            if (filtered) {
                canvas.SnowCanvasWidget::clearRenderState();
                require(renderWidget(canvas, 1) == after,
                        "incremental blur replay matches a fresh render during the drag");
            }
            if (end == 129)
                require(!damage.contains(view(45).toPoint()),
                        "a short move leaves the stable fill and fixed edge alone");
            for (int y = 0; y < before.height(); ++y)
                for (int x = 0; x < before.width(); ++x)
                    if (before.pixel(x, y) != after.pixel(x, y))
                        require(
                            damage.contains(QPoint(x, y)),
                            "motion covers old and new labels, guides and effects across reversal");
            before = after;
        }
        require(canvas.cancelDrag(), "cancel the moving strip");
    }
}

void alignedCropPreviewMatchesClippedSource() {
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        for (const auto format :
             {QImage::Format_RGB32, QImage::Format_ARGB32_Premultiplied, QImage::Format_RGB888,
              QImage::Format_BGR888, QImage::Format_Grayscale8, QImage::Format_Grayscale16}) {
            QImage source(142, 153, format);
            for (int y = 0; y < source.height(); ++y)
                for (int x = 0; x < source.width(); ++x)
                    source.setPixelColor(x, y, QColor(x, y, x / 2 + y, (x + y) % 256));
            ImageCropPreview preview;
            const ImageEditingStrip strip{
                axis,
                47,
                -24,
                {ImageCropEffect::Style::TornPaper, 19, QColor(71, 104, 206, 123)},
                291};
            const auto plan = ImageStripPlan::make(strip, source);
            ImageCropHistory history;
            if (format == QImage::Format_ARGB32_Premultiplied) {
                QPainterPath path;
                path.addRoundedRect(QRectF(20, 21, 90, 105), 35, 35);
                history = ImageCropHistory::prepare({path, {}}).value();
                require(!preview.update(source, strip, {}).isEmpty(), "prepare unframed preview");
            }
            auto whole = source.convertToFormat(plan.resultFormat);
            for (const auto& edge : plan.edges)
                require(ImageCropRenderer(history).paintEdge(whole, {}, edge),
                        "paint whole source for aligned preview");
            require(!preview.update(source, strip, history).isEmpty(),
                    "changing only the outline invalidates the preview");
            require(preview.update(source, strip, history).isEmpty(),
                    "an unchanged outline shares its preview bands");
            // The native reference image can have disjoint damage. A filter
            // scratch surface also translates and clips the painter to its tile.
            for (const QPoint origin : {QPoint(), QPoint(12, 15)}) {
                QImage actual(112, 121, QImage::Format_ARGB32_Premultiplied);
                actual.fill(Qt::white);
                auto expected = actual;
                for (const QRegion& region :
                     {QRegion(QRect(22, 30, 35, 67)) | QRect(51, 86, 70, 42),
                      QRegion(QRect(origin, actual.size()))}) {
                    {
                        QPainter painter(&actual);
                        painter.translate(-origin);
                        painter.setClipRegion(region);
                        preview.draw(painter, {}, region);
                    }
                    {
                        QPainter painter(&expected);
                        painter.translate(-origin);
                        painter.setClipRegion(region);
                        painter.drawImage(QPoint(), whole);
                    }
                    require(actual == expected,
                            "aligned replay draws only exposed source and edge pixels");
                }
            }
            // Repeated moves refill the same allocation. Narrowing the cut
            // merges both edges, then separates them again on the next move.
            for (const int length : {27, 25, 1, 25}) {
                auto moved = strip;
                moved.offset = -length;
                require(!preview.update(source, moved, history).isEmpty(), "move preview edge");
                auto reference = source.convertToFormat(plan.resultFormat);
                for (const auto& edge : ImageStripPlan::make(moved, source).edges)
                    require(ImageCropRenderer(history).paintEdge(reference, {}, edge),
                            "rebuild the moving edge independently");
                QImage actual(source.size(), QImage::Format_ARGB32_Premultiplied);
                actual.fill(Qt::transparent);
                QPainter painter(&actual);
                preview.draw(painter, {}, actual.rect());
                painter.end();
                require(actual == reference.convertToFormat(actual.format()),
                        "moving and merged tiles discard all previous pixels");
            }
        }
    }
}

void cropEffectsPreviewTheCommittedPixels() {
    for (const auto mode : {ImageEditingMode::CropRows, ImageEditingMode::CropColumns}) {
        Fixture fixture;
        const bool rows = mode == ImageEditingMode::CropRows;
        if (!rows) {
            require(
                !fixture.document.runtime()
                     .applyAnnotationTransaction(QByteArrayLiteral(
                         R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[5,5,12,15],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
                     .isEmpty(),
                "include the filtered reference scene in preview coverage");
        }
        auto& canvas = fixture.canvas;
        canvas.setMode(mode);
        const auto point = [rows](int i, int j) { return rows ? QPoint(i, j) : QPoint(j, i); };
        const auto view = [&](int j) { return fixture.view(point(60, j)); };
        const auto original = fixture.document.image();
        const auto checkpoint = fixture.document.checkpoint();
        const auto before = renderWidget(canvas, 1);
        const auto snapshot = canvas.renderContentToImage(canvas.size());
        // Applying a strip can refit the camera. Sample both previews in the original view.
        const auto previewView = canvas.canvasToViewTransform();
        const auto pixel = [&](const QImage& image, int i, int j) {
            return image.pixel(previewView.map(point(i, j)));
        };
        const QColor gap(7, 145, 99);
        canvas.setCropEffect({ImageCropEffect::Style::Wave, 10});
        mouse(canvas, QEvent::MouseButtonPress, view(66), Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, view(-20), Qt::NoButton, Qt::LeftButton);
        const auto overdraw = renderWidget(canvas, 1);
        require(pixel(overdraw, 48, 69) == before.pixel(0, 0) &&
                    pixel(overdraw, 48, 78) == pixel(before, 48, 78) && canvas.cancelDrag(),
                "a transparent reverse overdrag exposes the background at the retained edge");
        canvas.setCropEffect({ImageCropEffect::Style::Sawtooth, 10, gap});
        mouse(canvas, QEvent::MouseButtonPress, view(55), Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, view(90), Qt::NoButton, Qt::LeftButton);
        const auto preview = renderWidget(canvas, 1);
        require(pixel(preview, 41, 50) == gap.rgb() && pixel(preview, 49, 94) == gap.rgb(),
                "both retained edges show the selected gap color while dragging");
        mouse(canvas, QEvent::MouseMove, view(105), Qt::NoButton, Qt::LeftButton);
        require(pixel(renderWidget(canvas, 1), 49, 109) == gap.rgb() &&
                    canvas.renderContentToImage(canvas.size()) == snapshot &&
                    fixture.document.checkpoint() == checkpoint,
                "moving the preview refreshes the background but leaves snapshots intact");
        require(canvas.cancelDrag() &&
                    pixel(renderWidget(canvas, 1), 41, 50) == pixel(before, 41, 50),
                "cancel clears preview pixels even in the filtered scene");
        canvas.setCropEffect({ImageCropEffect::Style::TornPaper, 16, gap});
        mouse(canvas, QEvent::MouseButtonPress, view(55), Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, view(90), Qt::NoButton, Qt::LeftButton);
        const auto tear = renderWidget(canvas, 1);
        mouse(canvas, QEvent::MouseMove, view(105), Qt::NoButton, Qt::LeftButton);
        const auto moved = renderWidget(canvas, 1);
        ImageEditingStrip request;
        canvas.stripRequested = [&](ImageEditingStrip strip, QPoint) { request = strip; };
        canvas.setCropEffect({});
        mouse(canvas, QEvent::MouseButtonRelease, view(105), Qt::LeftButton);
        require(request.effect.style == ImageCropEffect::Style::TornPaper &&
                    fixture.document.image() == original,
                "release uses the options at press time");
        require(fixture.document.applyEdit(ImageEditingDocument::prepareEdit(
                    fixture.document.stripRequest(request))) == SnowCanvasImageEditResult::Applied,
                "commit previewed strip");
        for (int i = 30; i < 149; ++i) {
            for (int j = 2; j < 16; ++j) {
                const auto left = pixel(tear, i, 54 - j);
                const auto right = pixel(tear, i, 90 + j);
                require(left == pixel(moved, i, 54 - j) && right == pixel(moved, i, 105 + j) &&
                            left == fixture.document.image().pixel(point(i, 54 - j)) &&
                            right == fixture.document.image().pixel(point(i, 55 + j)),
                        "the same torn contours survive motion and match the committed pixels");
            }
        }
    }
}

void cropPreviewInvalidatesOnlyChangedBands() {
    QImage image(240, 160, QImage::Format_RGB32);
    image.fill(Qt::white);
    ImageCropPreview preview;
    ImageEditingStrip strip{ImageStripAxis::Rows, 55, -35, {ImageCropEffect::Style::Sawtooth, 10}};
    const QRegion fixed(QRect(0, 44, 240, 12));
    const QRegion moving(QRect(0, 89, 240, 12));
    require(preview.update(image, strip, {}) == (fixed | moving) &&
                preview.update(image, strip, {}).isEmpty(),
            "the initial preview invalidates both bands and their interpolation margins once");
    strip.offset -= 20;
    const auto moved = moving.translated(0, 20);
    require(preview.update(image, strip, {}) == (moving | moved),
            "a drag reuses the stationary band and invalidates both moving positions");
    require(preview.update(image, {}, {}) == (fixed | moved) && preview.isEmpty(),
            "cancellation restores all preview pixels including the interpolation margins");
}

void cropPreviewRestoresErasedPixels() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    fixture.addRectangle({25, 25, 50, 29});
    constexpr auto eraser = SnowCanvasTool::RectangleEraser;
    require(fixture.document.runtime().setQuickSelectionDisabledTools({eraser}) &&
                canvas.setCanvasTool(eraser),
            "enable the rectangle eraser");
    drag(canvas, fixture.view({30, 35}), fixture.view({65, 54}));
    require(canvas.resetEditingState() && canvas.setCanvasTool(SnowCanvasTool::Select),
            "finish erasing the rectangle");
    canvas.setMode(ImageEditingMode::CropRows);
    const QColor gap(7, 145, 99);
    canvas.setCropEffect({ImageCropEffect::Style::Sawtooth, 10, gap});
    const auto point = fixture.view({41, 50}).toPoint();
    const auto before = renderWidget(canvas, 1).pixel(point);
    const auto snapshot = canvas.renderContentToImage(canvas.size());
    require(before == fixture.document.image().pixel(41, 50),
            "eraser exposes the underlying image");
    ImageEditingStrip request;
    canvas.stripRequested = [&](ImageEditingStrip strip, QPoint) { request = strip; };
    for (bool cancel : {true, false}) {
        mouse(canvas, QEvent::MouseButtonPress, fixture.view({100, 55}), Qt::LeftButton,
              Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, fixture.view({100, 90}), Qt::NoButton, Qt::LeftButton);
        require(renderWidget(canvas, 1).pixel(point) == gap.rgb() &&
                    canvas.renderContentToImage(canvas.size()) == snapshot &&
                    renderWidget(canvas, 1).pixel(point) == gap.rgb(),
                "eraser restores preview pixels only for the live widget");
        if (cancel) {
            require(canvas.cancelDrag() && renderWidget(canvas, 1).pixel(point) == before,
                    "cancel restores the original background beneath the eraser");
        } else {
            mouse(canvas, QEvent::MouseButtonRelease, fixture.view({100, 90}), Qt::LeftButton);
            require(fixture.document.applyEdit(ImageEditingDocument::prepareEdit(
                        fixture.document.stripRequest(request))) ==
                            SnowCanvasImageEditResult::Applied &&
                        fixture.exported().pixel(41, 50) == gap.rgb(),
                    "the exported gap under the eraser matches the preview");
        }
    }
}

void cropPreviewUsesContinuousSampling() {
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        const bool rows = axis == ImageStripAxis::Rows;
        canvas.setMode(rows ? ImageEditingMode::CropRows : ImageEditingMode::CropColumns);
        const ImageCropEffect effect{ImageCropEffect::Style::Sawtooth, 10, Qt::transparent};
        canvas.setCropEffect(effect);
        const auto view = [&](int i) {
            return fixture.view(rows ? QPointF(100, i) : QPointF(i, 100));
        };
        mouse(canvas, QEvent::MouseButtonPress, view(55), Qt::LeftButton, Qt::LeftButton);
        for (int length : {35, 1, 2}) {
            mouse(canvas, QEvent::MouseMove, view(55 + length), Qt::NoButton, Qt::LeftButton);
            // Compare the clipped preview with one smooth draw of the entire painted source.
            auto base = fixture.document.image();
            const auto plan = ImageStripPlan::make({axis, 55, -length, effect}, base);
            for (const auto& edge : plan.edges)
                require(ImageCropRenderer().paintEdge(base, {}, edge), "paint reference band");
            for (const double zoom : {0.375, 0.75, 1.0, 1.25, 1.5, 2.0, 4.0}) {
                const QTransform scale(zoom, 0, 0, zoom, 0.25, 0.75);
                QImage actual(scale.mapRect(base.rect()).size(),
                              QImage::Format_ARGB32_Premultiplied);
                actual.fill(Qt::white);
                auto expected = actual;
                const SnowCanvasRenderContext context{actual.rect(), QRegion(actual.rect()), scale,
                                                      1.0};
                {
                    QPainter painter(&actual);
                    painter.setRenderHint(QPainter::Antialiasing, true);
                    canvas.customRenderer()->renderBeforeCanvas(painter, context);
                }
                {
                    QPainter painter(&expected);
                    painter.setRenderHint(QPainter::Antialiasing, true);
                    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    painter.setTransform(scale);
                    painter.drawImage(QPoint(), base);
                }
                // Qt can round interpolated color channels differently for cropped tiles.
                for (int y = 0; y < actual.height(); ++y) {
                    for (int x = 0; x < actual.width(); ++x) {
                        const auto pixel = actual.pixel(x, y);
                        const auto reference = expected.pixel(x, y);
                        require(std::abs(qRed(pixel) - qRed(reference)) <= 2 &&
                                    std::abs(qGreen(pixel) - qGreen(reference)) <= 2 &&
                                    std::abs(qBlue(pixel) - qBlue(reference)) <= 2,
                                "smooth sampling remains continuous across the whole preview");
                    }
                }
            }
        }
        require(canvas.cancelDrag(), "end zoom preview test");
    }
}

void tiltedCropPreviewMatchesPaintedSource() {
    // Exceed the small downsample cache so the two edges use separate tiles.
    QImage source(600, 400, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        ImageCropPreview preview;
        for (const int length : {70, 3}) {
            const ImageEditingStrip strip{
                axis, 160, -length, {ImageCropEffect::Style::Sawtooth, 20, Qt::transparent}};
            require(!preview.update(source, strip, {}).isEmpty(), "prepare tilted crop bands");
            auto whole = source;
            for (const auto& edge : ImageStripPlan::make(strip, source).edges)
                require(ImageCropRenderer().paintEdge(whole, {}, edge),
                        "paint the reference edges");
            for (const auto angle : {30, -45}) {
                for (const auto zoom : {0.55, 1.25}) {
                    QImage actual(960, 900, source.format());
                    actual.fill(Qt::black);
                    auto expected = actual;
                    const auto scale = QTransform::fromScale(zoom, zoom);
                    const auto view = QTransform()
                                          .translate(480.25, 450.75)
                                          .rotate(angle)
                                          .translate(-300 * zoom, -200 * zoom);
                    {
                        QPainter painter(&actual);
                        painter.setRenderHint(QPainter::Antialiasing);
                        painter.setTransform(view);
                        preview.draw(painter, scale, scale.mapRect(source.rect()));
                    }
                    {
                        QPainter painter(&expected);
                        painter.setRenderHints(QPainter::Antialiasing |
                                               QPainter::SmoothPixmapTransform);
                        painter.setTransform(scale * view);
                        painter.drawImage(QPoint(), whole);
                    }
                    // Short spans and full scanlines can use different Qt bilinear
                    // kernels. Allow one 4-bit interpolation step at a contour.
                    for (int y = 0; y < actual.height(); ++y) {
                        const auto* row = reinterpret_cast<const QRgb*>(actual.constScanLine(y));
                        const auto* reference =
                            reinterpret_cast<const QRgb*>(expected.constScanLine(y));
                        for (int x = 0; x < actual.width(); ++x)
                            require(std::abs(qRed(row[x]) - qRed(reference[x])) <= 16,
                                    "tilted crop bands match both edges without seams or overdraw");
                    }
                }
            }
        }
    }
}

void selectElbowTool(ImageEditingCanvas& canvas) {
    require(canvas.setCanvasTool(SnowCanvasTool::Arrow), "select elbow tool");
    SnowCanvasShapeStyle style;
    style.arrowType = SnowCanvasArrowType::Elbow;
    require(canvas.setCanvasShapeStylePatch(style, SnowCanvasShapeStylePropertyArrowType,
                                            SnowCanvasShapeKind::Arrow),
            "select elbow routing");
}

void tiltedElbowGroupResize() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    auto& document = fixture.document;
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(30))) ==
                    SnowCanvasImageEditResult::Applied &&
                canvas.setViewportCamera(120, 80, 1),
            "tilt the group resize fixture");
    selectElbowTool(canvas);
    const auto center = fixture.view(document.bounds().center());
    drag(canvas, center - QPointF(40, 20), center + QPointF(40, 20));
    fixture.addRectangle({35, 15, 170, 130});
    require(canvas.setCanvasTool(SnowCanvasTool::Select), "select the group resize tool");
    drag(canvas, center - QPointF(92, 55), center + QPointF(92, 55));
    require(document.runtime().selectedElementIds().size() == 2, "select the rectangle and elbow");
    const auto before = document.checkpoint();
    drag(canvas, fixture.view({205, 80}), fixture.view({230, 80}));
    const auto resized = rectangle(document.runtime());
    require(qFuzzyCompare(resized.value(QStringLiteral("width")).toDouble(), 195.) &&
                qFuzzyCompare(resized.value(QStringLiteral("height")).toDouble(), 130. * 195 / 170),
            "the whole group follows the handle while preserving the tilted elbow");
    const auto after = document.checkpoint();
    require(document.undo() && document.checkpoint() == before && document.redo() &&
                document.checkpoint() == after,
            "the group resize is one reversible edit");
}

void tiltedElbowsCommitAndRoundTrip() {
    for (const int angle : {0, 30, 60, 90}) {
        Fixture fixture;
        auto& document = fixture.document;
        auto& canvas = fixture.canvas;
        if (angle)
            require(document.applyEdit(ImageEditingDocument::prepareEdit(
                        document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied,
                    "rotate the elbow fixture");
        selectElbowTool(canvas);
        const auto center = fixture.view(document.bounds().center());
        drag(canvas, center - QPointF(61, 35), center + QPointF(66, 35));
        const auto arrows = records(document.runtime(), QStringLiteral("Arrow"));
        require(arrows.size() == 1, "a tilted elbow survives pointer release and validation");
        ImageEditingDocument restored;
        require(restored.load(document.snapshot()) &&
                    records(restored.runtime(), QStringLiteral("Arrow")) == arrows,
                "a tilted elbow survives document serialization and validation");
        require(document.undo() && !document.runtime().hasDocumentContent() && document.redo() &&
                    records(document.runtime(), QStringLiteral("Arrow")) == arrows,
                "undo and redo restore the complete tilted elbow");
    }
}

void tiltedShapeInteractionsUseVisibleGeometry() {
    for (const int angle : {30, -30}) {
        Fixture fixture;
        auto& document = fixture.document;
        auto& canvas = fixture.canvas;
        canvas.fit();
        canvas.actualSize();
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied,
                "rotate the interaction fixture");
        const auto center = fixture.view(document.bounds().center());
        const auto halfSize = QPointF(50, 30) * canvas.zoom();
        drag(canvas, center - halfSize, center + halfSize);
        require(canvas.setCanvasTool(SnowCanvasTool::Select), "select the drawn shape");
        fixture.selectRectangle();
        mouse(canvas, QEvent::MouseMove, center + QPointF(halfSize.x(), 0));
        require(canvas.cursor().shape() == Qt::SizeHorCursor, "right handle resizes horizontally");
        mouse(canvas, QEvent::MouseMove, center + QPointF(0, halfSize.y()));
        require(canvas.cursor().shape() == Qt::SizeVerCursor, "bottom handle resizes vertically");
        const auto payload = canvas.serializeSelectedDrawTemplate();
        require(!payload.isEmpty() &&
                    canvas.insertDrawTemplate(payload, document.bounds().center()),
                "insert a template captured from the same view");
        const auto shapes = records(document.runtime(), QStringLiteral("Rectangle"));
        require(shapes.size() == 2, "both shapes are present");
        for (const auto& shape : shapes) {
            const auto rect = shape.toObject()
                                  .value(QStringLiteral("data"))
                                  .toObject()
                                  .value(QStringLiteral("Rectangle"))
                                  .toObject();
            require(std::abs(rect.value(QStringLiteral("rotation")).toDouble() +
                             qDegreesToRadians(angle)) < .0001,
                    "template insertion preserves visible orientation");
        }
    }
}

void tiltedSnappingUsesOriginalEdges() {
    for (const auto offset : {3, 19}) {
        Fixture fixture;
        auto& document = fixture.document;
        auto& canvas = fixture.canvas;
        canvas.fit();
        canvas.actualSize();
        require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(30))) ==
                    SnowCanvasImageEditResult::Applied,
                "rotate the snapping fixture");
        const auto center = fixture.view(document.bounds().center());
        // Geometry scales with the camera. Snap distances are in view pixels.
        const auto zoom = canvas.zoom();
        const auto halfSize = QPointF(40, 22) * zoom;
        drag(canvas, center - halfSize, center + halfSize);
        require(canvas.resetEditingState() && canvas.setCanvasTool(SnowCanvasTool::Shape),
                "prepare the second rectangle");
        const auto end = center + QPointF(halfSize.x() + offset, 52 * zoom);
        mouse(canvas, QEvent::MouseButtonPress, center + QPointF(-22, 33) * zoom, Qt::LeftButton,
              Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton, Qt::ControlModifier);
        mouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton,
              Qt::ControlModifier);
        const auto shapes = records(document.runtime(), QStringLiteral("Rectangle"));
        require(shapes.size() == 2, "both snapping shapes commit");
        const auto rect = shapes.last()
                              .toObject()
                              .value(QStringLiteral("data"))
                              .toObject()
                              .value(QStringLiteral("Rectangle"))
                              .toObject();
        const auto pos = rect.value(QStringLiteral("center")).toObject();
        const auto screen = fixture.view(
            {pos.value(QStringLiteral("x")).toDouble(), pos.value(QStringLiteral("y")).toDouble()});
        const auto right =
            screen.x() - center.x() + rect.value(QStringLiteral("width")).toDouble() * zoom / 2;
        require(std::abs(right - halfSize.x() - (offset == 3 ? 0 : offset)) < .01,
                "only the visible edge attracts nearby rectangles");
    }
}

void tiltedRecognitionRepaintsBothBackgroundPatches() {
    Fixture fixture;
    auto& canvas = fixture.canvas;
    auto& document = fixture.document;
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(30))) ==
                SnowCanvasImageEditResult::Applied,
            "tilt the recognition fixture");
    canvas.setMode(ImageEditingCanvas::Mode::Pan);
    canvas.setRecognitionDisplay(document.image().transformed(QTransform().rotate(30)), true, true);
    QApplication::processEvents();
    PaintRegions events;
    canvas.installEventFilter(&events);
    QImage patch(22, 14, QImage::Format_ARGB32_Premultiplied);
    patch.fill(Qt::red);
    const QRectF first(60, 110, patch.width(), patch.height());
    const QRectF second(196, 148, patch.width(), patch.height());
    const auto view = canvas.recognitionToView();
    const auto check = [&](const QRectF& previous, const QRectF& next) {
        events.painted = {};
        canvas.setRecognitionBackground(next.isEmpty() ? QImage{} : patch, next);
        QApplication::processEvents();
        QRegion expected;
        for (const auto& bounds : {previous, next})
            if (!bounds.isEmpty())
                expected += view.mapRect(bounds).toAlignedRect();
        require(expected.subtracted(events.painted).isEmpty() &&
                    !events.painted.contains(canvas.rect().topLeft()),
                "only the affected output patches need repainting after an OCR update");
        const auto frame = renderWidget(canvas, 1);
        for (const auto& bounds : {first, second}) {
            const auto color =
                bounds == next ? patch.pixelColor(0, 0) : document.image().pixelColor(0, 0);
            require(frame.pixelColor(view.map(bounds.center()).toPoint()) == color,
                    "the filtered background covers the current output patch");
        }
    };
    check({}, first);
    check(first, second);
    check(second, {});
    const auto corner = view.map(canvas.outputBounds().topLeft() + QPointF(8, 8)).toPoint();
    const auto before = renderWidget(canvas, 1);
    canvas.setRecognitionBackground(patch, canvas.outputBounds());
    const auto after = renderWidget(canvas, 1);
    require(before.rect().contains(corner) && before.pixel(corner) == after.pixel(corner) &&
                after.pixelColor(view.map(first.center()).toPoint()) == QColor(Qt::red),
            "a full OCR patch leaves the transparent corners outside the tilted image intact");
}

void diagonalMarqueeMatchesVisibleSelection() {
    for (int angle : {-45, 45}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        auto& document = fixture.document;
        // The first rectangle is off the drag diagonal. The second lies
        // inside the canvas bounding box but outside the visible square.
        fixture.addRectangle({132, 92, 8, 8});
        const auto inside = records(document.runtime(), QStringLiteral("Rectangle"))
                                .first()
                                .toObject()
                                .value(QStringLiteral("id"));
        fixture.addRectangle({153, 43, 4, 4});
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied &&
                    canvas.setViewportCamera(120, 80, 1) &&
                    canvas.setCanvasTool(SnowCanvasTool::Select),
                "activate selection on a diagonally rotated canvas");
        const auto center = fixture.view(document.bounds().center());
        const auto start = center - QPointF(40, 40);
        const auto end = center + QPointF(40, 40);
        const auto before = renderWidget(canvas, 1);
        mouse(canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        const auto preview = renderWidget(canvas, 1);
        const auto covered = (center + QPointF(-32, 30)).toPoint();
        const auto clear = (center - QPointF(50, 0)).toPoint();
        require(preview.pixel(covered) != before.pixel(covered) &&
                    preview.pixel(clear) == before.pixel(clear),
                "the marquee fills a screen square and leaves the area outside it unchanged");
        mouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton);
        require(document.runtime().selectedElementIds() == QJsonArray{inside},
                "release selects exactly the rectangle inside the visible marquee");
    }
}

void tiltedCanvasUsesScreenAxes() {
    for (int angle : {30, -60}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        auto& document = fixture.document;
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied,
                "rotate drawing fixture");
        const auto center = fixture.view(document.bounds().center());
        const auto tilt = qDegreesToRadians(document.transform().tilt());
        const auto scale = canvas.zoom();
        require(QLineF(center, QPointF(canvas.width() / 2., canvas.height() / 2.)).length() < .01,
                "rotated image stays centered");
        drag(canvas, center - QPointF(40, 22), center + QPointF(40, 22));
        const auto shape = rectangle(document.runtime());
        require(std::abs(shape.value(QStringLiteral("rotation")).toDouble() + tilt) < .0001 &&
                    std::abs(shape.value(QStringLiteral("width")).toDouble() * scale - 80) < .1 &&
                    std::abs(shape.value(QStringLiteral("height")).toDouble() * scale - 44) < .1,
                "new rectangles start with screen-aligned edges and dimensions");
        require(canvas.setCanvasTool(SnowCanvasTool::Text), "select text on a rotated image");
        const auto point = center + QPointF(0, 50);
        drag(canvas, point, point);
        require(canvas.hasActiveTextEditing(), "open the rotated text draft");
        QKeyEvent input(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("A"));
        QApplication::sendEvent(&canvas, &input);
        QKeyEvent commit(QEvent::KeyPress, Qt::Key_Return, Qt::ControlModifier);
        QApplication::sendEvent(&canvas, &commit);
        const auto texts = records(document.runtime(), QStringLiteral("Text"));
        require(texts.size() == 1 && std::abs(texts.first()
                                                  .toObject()
                                                  .value(QStringLiteral("data"))
                                                  .toObject()
                                                  .value(QStringLiteral("Text"))
                                                  .toObject()
                                                  .value(QStringLiteral("rotation"))
                                                  .toDouble() +
                                              tilt) < .0001,
                "new text keeps the upright draft angle through commit");
        const auto output = canvas.recognitionToView();
        require(std::abs(output.m12()) < .001 && std::abs(output.m21()) < .001,
                "recognition and sampling refer to the upright output raster");
        canvas.setMode(ImageEditingMode::Pan);
        const auto delta = QPointF(11, 22);
        drag(canvas, center, center + delta);
        require(QLineF(fixture.view(document.bounds().center()), center + delta).length() < .01,
                "pan follows the mouse in screen space");
        const auto cursor = center + QPointF(74, -51);
        const auto anchor = canvas.canvasToViewTransform().inverted().map(cursor);
        QWheelEvent zoom(cursor, canvas.mapToGlobal(cursor), {}, QPoint(0, 120), Qt::NoButton,
                         Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&canvas, &zoom);
        require(QLineF(fixture.view(anchor), cursor).length() < .01,
                "a tilted view zooms around the pixel under the cursor");
        const QRect changed(cursor.toPoint(), QSize(4, 4));
        const auto damage = canvas.repaintRegionForBackdropChange(changed);
        require(damage.contains(changed) && !damage.contains(canvas.rect().topLeft()),
                "projected backdrop damage stays in the visible widget coordinate system");
    }
}

void rotationPreservesPannedImageCenter() {
    for (bool manualZoom : {false, true}) {
        Fixture fixture;
        auto& document = fixture.document;
        auto& canvas = fixture.canvas;
        ImageEditingSource source;
        source.image = QImage(240, 160, QImage::Format_ARGB32_Premultiplied);
        source.image.fill(Qt::transparent);
        {
            QPainter painter(&source.image);
            painter.fillRect(QRect(10, 20, 130, 120), Qt::blue);
        }
        source.canvasRect = QRectF(-15.5, 8, 240, 160);
        require(document.load(source), "load an image with uneven transparent margins");
        const QPointF markerOffset(-35, 14);
        fixture.addRectangle(
            QRectF(document.bounds().center() + markerOffset - QPointF(10, 8), QSizeF(20, 16)));
        canvas.setMode(ImageEditingMode::Pan);
        canvas.fit();
        canvas.actualSize();
        const QPointF middle(canvas.width() / 2., canvas.height() / 2.);
        drag(canvas, middle, middle + QPointF(48, 27));
        if (manualZoom) {
            const QPointF anchor(140, 100);
            QWheelEvent zoom(anchor, canvas.mapToGlobal(anchor), {}, {0, 120}, Qt::NoButton,
                             Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(&canvas, &zoom);
        }
        const auto center = fixture.view(document.bounds().center());
        const auto scale = canvas.zoom();
        require(QLineF(center, middle).length() > 40, "the image is away from the viewport center");
        const auto verify = [&](qreal degrees) {
            require(QLineF(fixture.view(document.bounds().center()), center).length() < .01 &&
                        qFuzzyCompare(canvas.zoom(), scale),
                    "rotation keeps the full image center and zoom fixed on screen");
            const auto point = center + QTransform().rotate(degrees).map(markerOffset) * scale;
            const auto color = renderWidget(canvas, 1).pixelColor(point.toPoint());
            require(color.red() > 240 && color.green() < 10,
                    "the off-center annotation turns about the same point as the image");
        };
        const auto apply = [&](ImageEditingDocument::Edit edit) {
            require(document.applyEdit(ImageEditingDocument::prepareEdit(std::move(edit))) ==
                        SnowCanvasImageEditResult::Applied,
                    "apply the panned image transform");
        };
        verify(0);
        canvas.previewAngle(18);
        verify(18);
        canvas.previewAngle(55);
        verify(55);
        canvas.previewAngle(std::nullopt);
        verify(0);
        canvas.previewAngle(55);
        apply(document.angleRequest(55));
        verify(55);
        apply(document.transformRequest(ImageEditingDocument::Transform::RotateClockwise));
        verify(90);
        apply(document.transformRequest(ImageEditingDocument::Transform::RotateCounterclockwise));
        verify(0);
        require(document.undo(), "undo the snapped turn");
        verify(90);
        require(document.undo(), "restore the 55 degree angle");
        verify(55);
        require(document.redo() && document.redo(), "redo both turns");
        verify(0);
    }
}

void tiltedAnnotationsRespectUnequalPixelScales() {
    for (const int angle : {30, 60, -35}) {
        Fixture fixture;
        auto& canvas = fixture.canvas;
        auto& document = fixture.document;
        ImageEditingSource source;
        source.image = QImage(700, 500, QImage::Format_ARGB32_Premultiplied);
        source.image.fill(Qt::white);
        source.canvasRect = QRectF(-8.5, 12.25, 1400, 750);
        require(document.load(source) &&
                    document.applyEdit(ImageEditingDocument::prepareEdit(
                        document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied,
                "tilt an image with unequal canvas units per pixel");
        canvas.actualSize();
        SnowCanvasShapeStyle style;
        style.stroke = Qt::red;
        style.strokeWidth = 12;
        require(canvas.setCanvasTool(SnowCanvasTool::Shape) &&
                    canvas.setCanvasShapeStylePatch(style,
                                                    SnowCanvasShapeStylePropertyStrokeColor |
                                                        SnowCanvasShapeStylePropertyStrokeWidth,
                                                    SnowCanvasShapeKind::Rectangle),
                "draw a visible red border");
        const auto center = fixture.view(document.bounds().center());
        const auto halfSize = QPointF(210, 80) * canvas.zoom();
        drag(canvas, center - halfSize, center + halfSize);
        require(canvas.resetEditingState(), "remove selection handles");
        const auto preview = renderWidget(canvas, 1);
        const auto left = center + QPointF(-160, -80) * canvas.zoom();
        const auto right = center + QPointF(160, -80) * canvas.zoom();
        const auto a = canvas.outputPixelAt(left);
        const auto b = canvas.outputPixelAt(right);
        require(std::abs(a.y() - b.y()) < 1e-6, "the projected top edge stays level");
        const auto recognition = document.pixelsToCanvas() * canvas.recognitionToView();
        require(QLineF(recognition.map(a), left).length() < .01 &&
                    QLineF(recognition.map(b), right).length() < .01,
                "recognition and editing use the same view coordinates");
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.rasterizeRequest())) == SnowCanvasImageEditResult::Applied,
                "rasterize the tilted rectangle");
        for (const auto& point : {a, b}) {
            const auto view = recognition.map(point);
            require(preview.pixelColor(view.toPoint()).green() < 60 &&
                        document.image().pixelColor(point.toPoint()).green() < 60 &&
                        QLineF(fixture.view(document.pixelsToCanvas().map(point)), view).length() <
                            .01,
                    "both ends of the painted border retain their position after rasterization");
        }
    }
}

void rotatedPreviewAndRasterShareGeometry() {
    Fixture fixture;
    auto& document = fixture.document;
    auto& canvas = fixture.canvas;
    fixture.addRectangle({50, 26, 34, 22});
    canvas.fit();
    const auto before = document.checkpoint();
    const QPointF marker(67, 37);
    const auto verifyMarker = [&] {
        const auto view = renderWidget(canvas, 1);
        const auto point = fixture.view(marker).toPoint();
        require(view.rect().contains(point) && view.pixelColor(point).red() > 240 &&
                    view.pixelColor(point).green() < 10,
                "painted marker matches the inverse pointer transform");
    };
    canvas.previewAngle(18);
    canvas.cacheNextRotationFrameForTesting();
    verifyMarker();
    canvas.previewAngle(-55);
    verifyMarker();
    canvas.previewAngle(std::nullopt);
    verifyMarker();
    require(document.checkpoint() == before && document.baseState() == 0,
            "cancelling a cached preview leaves no image edits");
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(30))) ==
                SnowCanvasImageEditResult::Applied,
            "rotate the annotated image");
    verifyMarker();
    const auto projected = document.projection().pixelsToOutput.map(marker);
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.rasterizeRequest())) ==
                    SnowCanvasImageEditResult::Applied &&
                document.image().pixelColor(projected.toPoint()).red() > 240,
            "flattening includes the same projected marker at source resolution");
    require(document.undo(), "restore marker after flattening");
    verifyMarker();
    fixture.selectRectangle();
    const auto oldShape = rectangle(document.runtime());
    drag(canvas, fixture.view(marker), fixture.view(marker + QPointF(16, 10)));
    require(rectangle(document.runtime()) != oldShape && !document.runtime().canRedo(),
            "the restored drawing is editable and a new edit drops the flattened redo branch");
}

void expansionUsesNearestRotatedAxis() {
    for (int angle : {-136, -90, -44, 45, 46, 135}) {
        for (const auto mode : {ImageEditingMode::ExpandRows, ImageEditingMode::ExpandColumns}) {
            Fixture fixture;
            auto& canvas = fixture.canvas;
            auto& document = fixture.document;
            require(document.applyEdit(ImageEditingDocument::prepareEdit(
                        document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied,
                    "rotate strip fixture");
            const auto size = document.image().size();
            canvas.setMode(mode);
            const bool rows = mode == ImageEditingMode::ExpandRows;
            const auto start = QPointF(61.1, 74.1);
            const auto end = start + (rows ? QPointF(-9, 23) : QPointF(23, -9));
            int requests = 0;
            canvas.stripRequested = [&](ImageEditingStrip strip, QPoint sample) {
                ++requests;
                require(strip.rows() == rows && strip.start == (rows ? 74 : 61) &&
                            strip.offset == 23 && sample == QPoint(61, 74),
                        "expansion projects the drag and samples the starting pixel");
                require(document.applyEdit(ImageEditingDocument::prepareEdit(document.stripRequest(
                            strip, sample))) == SnowCanvasImageEditResult::Applied,
                        "apply rotated expansion");
            };
            drag(canvas, fixture.view({-2, 65}), fixture.view(end));
            require(!requests, "a press in a transparent corner cannot start expansion");
            drag(canvas, fixture.view(start), fixture.view(end));
            require(requests == 1 && document.transform().angle() == angle &&
                        document.image().size() == size + (rows ? QSize(0, 23) : QSize(23, 0)) &&
                        document.undo() && document.image().size() == size &&
                        document.transform().angle() == angle,
                    "both expansion tools retain the current transform through undo");
        }
    }
}

void expansionPreviewFollowsTheDrag() {
    for (const auto mode : {ImageEditingMode::ExpandRows, ImageEditingMode::ExpandColumns}) {
        Fixture fixture;
        fixture.canvas.setMode(mode);
        const bool rows = mode == ImageEditingMode::ExpandRows;
        const auto bounds = fixture.document.bounds();
        const int extent =
            rows ? fixture.document.image().height() : fixture.document.image().width();
        const int start = extent - 20;
        constexpr int length = 50;
        const auto position = [rows](qreal along, qreal across) {
            return rows ? QPointF(across, along) : QPointF(along, across);
        };
        const auto viewPoint = [&](qreal coordinate) {
            return fixture.view(position(coordinate - 0.3, 80.7));
        };
        const auto previewPixel = [&](int coordinate) {
            return fixture.view(position(coordinate, 12)).toPoint();
        };
        const auto before = renderWidget(fixture.canvas, 1);
        const auto requireFillAt = [&](const QImage& picture, QPoint point) {
            QImage color(QSize(1, 1), QImage::Format_RGB32);
            color.fill(before.pixelColor(point));
            {
                QPainter painter(&color);
                painter.fillRect(color.rect(), QColor(0x52, 0xc4, 0x1a, 0x33));
            }
            require(picture.pixel(point) == color.pixel(0, 0),
                    "the selected strip uses the exact translucent Auto Filter green");
        };
        const auto requireGuide = [&](const QImage& picture, int coordinate) {
            const QRectF guide = rows ? QRectF(bounds.left(), coordinate, bounds.width(), 0)
                                      : QRectF(coordinate, bounds.top(), 0, bounds.height());
            requireBlueStripGuide(picture, fixture.canvas.canvasToViewTransform().mapRect(guide));
        };
        const QPointF last = viewPoint(start - length);
        const auto reversePixel = previewPixel(start - length / 2);
        const auto forwardPixel = previewPixel(start + 5);
        mouse(fixture.canvas, QEvent::MouseButtonPress, viewPoint(start), Qt::LeftButton,
              Qt::LeftButton);
        mouse(fixture.canvas, QEvent::MouseMove, last, Qt::NoButton, Qt::LeftButton);
        const auto reverse = renderWidget(fixture.canvas, 1);
        requireFillAt(reverse, reversePixel);
        require(reverse.pixel(forwardPixel) == before.pixel(forwardPixel),
                "reverse drag shades the side of the anchor under the pointer");
        requireGuide(reverse, start - length);
        requireGuide(reverse, start);

        mouse(fixture.canvas, QEvent::MouseMove, viewPoint(start + 10), Qt::NoButton,
              Qt::LeftButton);
        const auto forward = renderWidget(fixture.canvas, 1);
        requireFillAt(forward, forwardPixel);
        require(forward.pixel(reversePixel) == before.pixel(reversePixel),
                "crossing the anchor clears the former strip and follows the pointer");
        requireGuide(forward, start);
        requireGuide(forward, start + 10);

        mouse(fixture.canvas, QEvent::MouseMove, last, Qt::NoButton, Qt::LeftButton);
        require(!fixture.document.dirty(), "green preview leaves pixels and history untouched");
        int releases = 0;
        fixture.canvas.stripRequested = [&](ImageEditingStrip strip, QPoint sample) {
            require(strip.axis == stripAxis(mode) && strip.start == start &&
                        strip.length() == length && sample == position(start - 1, 80).toPoint(),
                    "reverse expansion inserts the selected length at the mouse-down boundary");
            ++releases;
        };
        mouse(fixture.canvas, QEvent::MouseButtonRelease, last, Qt::LeftButton);
        require(releases == 1, "one release commits the expansion");

        // A one-pixel band still shows white readout text outside the thin fill.
        const QPointF thinFirst = fixture.view({60, 60});
        const QPointF thinLast = fixture.view({61, 61});
        mouse(fixture.canvas, QEvent::MouseButtonPress, thinFirst, Qt::LeftButton, Qt::LeftButton);
        mouse(fixture.canvas, QEvent::MouseMove, thinLast, Qt::NoButton, Qt::LeftButton);
        const auto thin = renderWidget(fixture.canvas, 1);
        const auto center = fixture.view(rows ? QPointF(120, 60.5) : QPointF(60.5, 80)).toPoint();
        int white = 0;
        for (int y = center.y() - 12; y <= center.y() + 12; ++y) {
            for (int x = center.x() - 28; x <= center.x() + 28; ++x) {
                const auto pixel = thin.pixelColor(x, y);
                white += pixel.red() > 235 && pixel.green() > 235 && pixel.blue() > 235;
            }
        }
        require(white > 10, "a thin expansion preview keeps the pixel distance visible");
        PhysicalKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&fixture.canvas, &escape);
        mouse(fixture.canvas, QEvent::MouseButtonRelease, thinLast, Qt::LeftButton);
        require(releases == 1 && !fixture.canvas.stripDragActive() && !fixture.document.dirty(),
                "Escape cancels the expansion without committing on release");
    }
}
} // namespace

void runImageEditingCrosshairTests() {
    using Mode = snow_shot::presentation::ImageEditingCanvas::Mode;
    // Like the real editor, use a child widget. Top-level windows also receive platform events.
    QWidget host;
    Fixture fixture(&host);
    auto& canvas = fixture.canvas;
    host.resize(canvas.size());
    host.show();
    QApplication::processEvents();
    canvas.actualSize();
    mouse(canvas, QEvent::MouseMove, fixture.view({83.3, 68.2}));
    const auto plain = snow_shot::presentation::crosshairCursor(canvas.devicePixelRatioF());
    const auto drawing = canvas.cursor();
    require(drawing.shape() == Qt::BitmapCursor && drawing != plain,
            "the image editor must preview the drawing stroke");

    struct CursorChanges final : QObject {
        int count = 0;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::CursorChange)
                ++count;
            return false;
        }
    } changes;
    canvas.installEventFilter(&changes);
    canvas.setMode(Mode::CropRows);
    require(canvas.cursor() == plain, "cropping must use the plain crosshair");
    require(changes.count == 1, "cropping must replace the drawing preview in one change");
    canvas.setMode(Mode::CropColumns);
    require(canvas.cursor() == plain && changes.count == 1,
            "changing crop direction keeps the same crosshair");
    canvas.setMode(Mode::Pan);
    require(canvas.cursor().shape() == Qt::OpenHandCursor && changes.count == 2,
            "panning must take over the cursor once");
    canvas.setMode(Mode::Draw);
    require(canvas.cursor() == drawing && changes.count == 3,
            "returning to draw must restore the preview without moving the pointer");

    fixture.addRectangle({40, 40, 60, 60});
    const auto start = fixture.view({70, 70});
    const auto end = start + QPointF(90, 0);
    mouse(canvas, QEvent::MouseMove, start);
    require(canvas.cursor().shape() == Qt::SizeAllCursor, "hover the rectangle before panning");
    const int beforePan = changes.count;
    mouse(canvas, QEvent::MouseButtonPress, start, Qt::MiddleButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::MiddleButton);
    require(canvas.cursor().shape() == Qt::ClosedHandCursor, "panning owns the cursor");
    mouse(canvas, QEvent::MouseButtonRelease, end, Qt::MiddleButton);
    require(canvas.cursor().shape() == Qt::SizeAllCursor && changes.count == beforePan + 2,
            "pan release must restore the move cursor at the new position in one change");

    canvas.setMode(Mode::Pan);
    mouse(canvas, QEvent::MouseMove, start);
    canvas.setMode(Mode::Draw);
    require(canvas.cursor() == drawing, "returning from pan over blank space restores drawing");
    canvas.setMode(Mode::CropRows);
    mouse(canvas, QEvent::MouseMove, end);
    require(canvas.resetEditingStatePreservingTool(), "reset the tool before leaving crop mode");
    canvas.setMode(Mode::Draw);
    require(canvas.cursor().shape() == Qt::SizeAllCursor,
            "returning from crop must resolve the last passive pointer position");

    mouse(canvas, QEvent::MouseMove, start);
    QWheelEvent wheel(end, canvas.mapToGlobal(end), {}, {0, 120}, Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&canvas, &wheel);
    require(canvas.cursor().shape() == Qt::SizeAllCursor,
            "host zoom must resolve hover at its anchor without another mouse move");
}

void runImageEditingCanvasTests() {
    firstAndLastFilterRepaintTheImageNearActualSize();
    effectsCompositeOverTheHostBackground();
    filtersAndErasersMatchExportedImage();
    backgroundCallbacksPreserveTileProjection();
    resizeControlsRemainVisibleAndUsableAtEveryImageEdge();
    rotationAndTextControlsRemainUsableOutsideImage();
    documentPixelsRemainClippedWhileControlsAreVisible();
    blankOutsideGesturesCannotCreateAnnotations();
    cropGuidesTrackRoundedImagePixels();
    cropGuidesRemainVisibleAtImageEdges();
    cropGuidesFollowPointerAndModeChanges();
    panReleasesTheCursorWhenMouseCaptureEnds();
    cropPreviewsRepaintOnlyTheirDamageAndCancelCleanly();
    stripMotionRepaintsOnlyChangedPixels();
    alignedCropPreviewMatchesClippedSource();
    cropEffectsPreviewTheCommittedPixels();
    cropPreviewInvalidatesOnlyChangedBands();
    cropPreviewRestoresErasedPixels();
    cropPreviewUsesContinuousSampling();
    tiltedCropPreviewMatchesPaintedSource();
    expansionPreviewFollowsTheDrag();
    tiltedRecognitionRepaintsBothBackgroundPatches();
    tiltedCanvasUsesScreenAxes();
    diagonalMarqueeMatchesVisibleSelection();
    tiltedElbowsCommitAndRoundTrip();
    tiltedElbowGroupResize();
    tiltedShapeInteractionsUseVisibleGeometry();
    tiltedSnappingUsesOriginalEdges();
    rotationPreservesPannedImageCenter();
    rotatedPreviewAndRasterShareGeometry();
    tiltedAnnotationsRespectUnequalPixelScales();
    expansionUsesNearestRotatedAxis();
}

void runImageEditingCanvasPreferencesTests() {
    canvas_preferences_test::exercise([](auto verify) {
        snow_shot::presentation::ImageEditingDocument document;
        snow_shot::presentation::ImageEditingCanvas canvas(document);
        verify(canvas);
    });
}
