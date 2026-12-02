#include "snow_draw_engine_qt/snow_canvas_runtime.h"
#include "snow_draw_engine_qt/snow_canvas_widget.h"
#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QWheelEvent>
#include <cstdlib>
#include <iostream>
namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
void mouse(SnowCanvasWidget& canvas, QEvent::Type type, QPointF p) {
    const bool move = type == QEvent::MouseMove;
    QMouseEvent event(type, p, p, p, move ? Qt::NoButton : Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(&canvas, &event);
    QApplication::processEvents();
}
void drag(SnowCanvasWidget& canvas, QPointF a, QPointF b) {
    mouse(canvas, QEvent::MouseButtonPress, a);
    mouse(canvas, QEvent::MouseMove, b);
    mouse(canvas, QEvent::MouseButtonRelease, b);
}
QJsonObject owner(const SnowCanvasRuntime& runtime) {
    const auto doc = QJsonDocument::fromJson(runtime.serializeDocumentSession())
                         .object()
                         .value("document")
                         .toObject();
    QJsonObject result;
    int count = 0;
    for (const auto& slot : doc.value("slots").toArray()) {
        const auto data = slot.toObject().value("data").toObject();
        if (data.contains("Arrow")) {
            result = data.value("Arrow").toObject();
            ++count;
        }
        require(!data.contains("Text"), "brackets never allocate label elements");
    }
    require(count == 1, "exactly one bracket");
    return result;
}
QPointF point(const QJsonObject& a, int index) {
    const auto p = a.value("points").toArray().at(index).toArray();
    return {a.value("x").toDouble() + p.at(0).toDouble(),
            a.value("y").toDouble() + p.at(1).toDouble()};
}
void controlsAndExport() {
    SnowCanvasRuntime runtime;
    require(runtime.setAutomaticallySelectNewlyCreatedElements(true), "enable automatic selection");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 360);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0, 0, 1) && canvas.setCanvasTool(SnowCanvasTool::Bracket),
            "activate bracket");
    drag(canvas, {200, 80}, {300, 280});
    if (const auto path = qEnvironmentVariable("SNOW_BRACKET_CANVAS_PREVIEW"); !path.isEmpty())
        require(canvas.grab().save(path), "save selected bracket preview");
    const auto initial = owner(runtime);
    require(initial.value("linear_kind") == "Bracket" &&
                initial.value("points").toArray().size() == 3,
            "three-point bracket identity");
    require(canvas.canvasStyleToolbarState().source ==
                SnowCanvasStyleToolbarSource::SelectedBracket,
            "selected bracket style source");
    const auto exported = runtime.renderToImage({-300, -180, 600, 360}, {600, 360}, {});
    require(!exported.isNull() && exported.pixelColor(200, 180).alpha() == 0,
            "endpoint guide is absent from export");
    require(exported.pixelColor(300, 180).alpha() > 0, "apex is painted");
    drag(canvas, {200, 180}, {220, 190});
    const auto guided = owner(runtime);
    require(point(guided, 0) == point(initial, 0) + QPointF(20, 10) &&
                point(guided, 2) == point(initial, 2) + QPointF(20, 10) &&
                point(guided, 1) == point(initial, 1),
            "guide moves only endpoints");
    require(canvas.undo() && owner(runtime) == initial, "guide drag undoes atomically");
    drag(canvas, {300, 180}, {340, 150});
    const auto tip = owner(runtime);
    require(point(tip, 0) == point(initial, 0) && point(tip, 2) == point(initial, 2) &&
                point(tip, 1) == point(initial, 1) + QPointF(40, -30),
            "apex moves independently");
    auto style = canvas.canvasBracketStyle();
    style.stroke = QColor(20, 130, 210, 128);
    style.strokeWidth = 7;
    require(canvas.commitStyleEdit(
                SnowCanvasBracketStyleEdit{style, 3, SnowCanvasStyleEditTarget::Selection}),
            "selected style patch");
    require(canvas.canvasBracketStyle() == style, "stroke color alpha and width round trip");
    require(!canvas.commitStyleEdit(
                SnowCanvasBracketStyleEdit{style, 3, SnowCanvasStyleEditTarget::Creation}),
            "stale creation patch cannot edit selected bracket");
    const auto checkpoint = runtime.documentCheckpoint();
    SnowCanvasRuntime restored;
    require(restored.restoreDocumentSession(runtime.serializeDocumentSession()) &&
                restored.documentCheckpoint() == checkpoint,
            "session round trip");
    require(canvas.undo() && canvas.undo() && canvas.undo() && !runtime.hasDocumentContent(),
            "one history operation per creation or edit");
}

void symbolPlacementAndCursor() {
    SnowCanvasRuntime runtime;
    require(runtime.setAutomaticallySelectNewlyCreatedElements(false),
            "disable automatic selection");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(360, 240);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0, 0, 1) && canvas.setCanvasTool(SnowCanvasTool::Bracket),
            "activate symbol placement");
    auto snap = canvas.canvasSnapConfig();
    snap.enabled = false;
    require(canvas.setCanvasSnapConfig(snap), "disable placement snapping");
    const QPointF pos(180, 120);
    const auto hover = [&](QPointF at) {
        QMouseEvent move(QEvent::MouseMove, at, at, canvas.mapToGlobal(at), Qt::NoButton,
                         Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &move);
    };
    const auto capture = [&] { return canvas.grab(QRect(120, 60, 120, 120)).toImage(); };
    hover(pos);
    const auto blank = capture();
    auto style = canvas.canvasBracketStyle();
    style.symbolType = SnowCanvasSymbolType::CheckMark;
    require(canvas.setCanvasBracketStyle(style), "activate check at the stationary pointer");
    auto check = capture();
    require(check != blank && canvas.cursor().shape() == Qt::BlankCursor &&
                !runtime.hasDocumentContent(),
            "check preview replaces the pointer and stays out of the document");
    style.stroke.setAlpha(0);
    require(canvas.setCanvasBracketStyle(style, 1) && capture() == blank &&
                canvas.cursor().shape() == Qt::CrossCursor,
            "a transparent mark keeps the placement crosshair visible");
    style.stroke = QColor(32, 120, 215, 190);
    require(canvas.setCanvasBracketStyle(style, 1), "recolor stationary preview");
    auto blue = capture();
    require(blue != check && canvas.cursor().shape() == Qt::BlankCursor,
            "visible stroke restores the mark cursor without pointer motion");
    style.strokeWidth = 5;
    require(canvas.setCanvasBracketStyle(style, 2), "thicken stationary preview");
    auto thick = capture();
    require(thick != blue, "stroke refreshes without pointer motion");
    style.symbolType = SnowCanvasSymbolType::Cross;
    require(canvas.setCanvasBracketStyle(style, 4), "switch stationary preview to cross");
    auto cross = capture();
    require(cross != thick, "symbol type refreshes without pointer motion");
    QWheelEvent wheel(pos, canvas.mapToGlobal(pos), {}, {0, 120}, Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&canvas, &wheel);
    require(wheel.isAccepted() && canvas.canvasBracketStyle().symbolWidth == 25 &&
                canvas.canvasBracketStyle().strokeWidth == 5,
            "canvas wheel changes frame width independently");
    auto preview = capture();
    require(preview != cross, "canvas wheel refreshes stationary preview");
    require(canvas.setViewportCamera(0, 0, 2) && capture() != preview,
            "preview follows viewport zoom");
    preview = capture();
    mouse(canvas, QEvent::MouseButtonPress, pos);
    const auto placed = owner(runtime);
    require(point(placed, 0) == QPointF(-12.5, 0) && point(placed, 1) == QPointF(12.5, 0),
            "press places a centered frame in canvas coordinates");
    mouse(canvas, QEvent::MouseMove, {300, 200});
    mouse(canvas, QEvent::MouseButtonRelease, {300, 200});
    require(owner(runtime) == placed && capture() == preview,
            "placed pixels match the preview and held motion leaves geometry alone");
    hover(pos);
    require(canvas.cursor().shape() == Qt::SizeAllCursor ||
                canvas.cursor().shape() == Qt::OpenHandCursor,
            "hovering the placed cross uses its editing cursor");
    require(canvas.undo() && !runtime.hasDocumentContent(), "the press creates one undo step");
    canvas.setContentClip(QRectF(40, 40, 30, 30));
    hover(pos);
    require(canvas.cursor().shape() != Qt::BlankCursor, "preview clears outside the content clip");
    mouse(canvas, QEvent::MouseButtonPress, pos);
    mouse(canvas, QEvent::MouseButtonRelease, pos);
    require(!runtime.hasDocumentContent(), "press outside the clip creates no symbol");
    canvas.setContentClip(std::nullopt);
    require(canvas.cursor().shape() == Qt::BlankCursor, "removing the clip restores the preview");
    for (const double limit : {6.0, 512.0}) {
        style.symbolWidth = limit;
        require(canvas.setCanvasBracketStyle(
                    style, static_cast<quint32>(SnowCanvasBracketStyleProperty::Width)),
                "set symbol width at a wheel limit");
        QWheelEvent beyond(pos, canvas.mapToGlobal(pos), {}, {0, limit == 6.0 ? -120 : 120},
                           Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&canvas, &beyond);
        require(beyond.isAccepted() && canvas.canvasBracketStyle().symbolWidth == limit &&
                    canvas.canvasBracketStyle().strokeWidth == 5,
                "wheel at a size limit preserves width and stroke");
    }
}

void wheelOnOutOfRangeSelection() {
    for (const double width : {3.0, 800.0}) {
        SnowCanvasRuntime runtime;
        const auto payload =
            QByteArray(R"({"version":1,"operations":[{"type":"cross","center":[0,0],"width":)") +
            QByteArray::number(width) + "}]}";
        require(QJsonDocument::fromJson(runtime.applyAnnotationTransaction(payload))
                        .object()
                        .value("created_element_ids")
                        .toArray()
                        .size() == 1,
                "import cross outside the creation width range");
        SnowCanvasWidget canvas(runtime);
        canvas.resize(360, 240);
        canvas.show();
        QApplication::processEvents();
        require(canvas.setViewportCamera(0, 0, 1) && canvas.setCanvasTool(SnowCanvasTool::Bracket),
                "activate symbol tool for imported cross");
        const QPointF center(180, 120);
        mouse(canvas, QEvent::MouseButtonPress, center);
        mouse(canvas, QEvent::MouseButtonRelease, center);
        require(canvas.canvasBracketStyle().symbolWidth == width, "select imported cross");
        const int outward = width < 6.0 ? -1 : 1;
        const auto checkpoint = runtime.documentCheckpoint();
        require(canvas.stepSymbolWidth(outward) && runtime.documentCheckpoint() == checkpoint,
                "stepping outward preserves the selected width");
        require(canvas.stepSymbolWidth(-outward) &&
                    canvas.canvasBracketStyle().symbolWidth == (width < 6.0 ? 6.0 : 512.0),
                "stepping inward brings the cross back into the control range");
    }
}

void symbolConversionAndExport() {
    SnowCanvasRuntime runtime;
    require(runtime.setAutomaticallySelectNewlyCreatedElements(true), "select created symbols");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 360);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0, 0, 1) && canvas.setCanvasTool(SnowCanvasTool::Bracket),
            "activate Symbol annotation");
    drag(canvas, {200, 80}, {280, 280});
    const auto original = owner(runtime);
    const auto convert = [&](SnowCanvasSymbolType kind) {
        auto style = canvas.canvasBracketStyle();
        style.symbolType = kind;
        require(canvas.commitStyleEdit(SnowCanvasBracketStyleEdit{
                    style, static_cast<quint32>(SnowCanvasBracketStyleProperty::Type),
                    SnowCanvasStyleEditTarget::Selection}),
                "convert selected symbol");
        require(canvas.canvasBracketStyle().symbolType == kind, "selection reports new type");
    };
    convert(SnowCanvasSymbolType::CheckMark);
    const auto check = runtime.renderToImage({-300, -180, 600, 360}, {600, 360}, {});
    require(!check.isNull() && check.pixelColor(200, 180).alpha() &&
                check.pixelColor(279, 150).alpha() && !check.pixelColor(240, 150).alpha(),
            "check occupies centered 80 by 60 geometry");
    drag(canvas, {284, 180}, {124, 180});
    const auto mirrored = runtime.renderToImage({-300, -180, 600, 360}, {600, 360}, {});
    require(mirrored.pixelColor(120, 150).alpha() && mirrored.pixelColor(200, 180).alpha() &&
                !mirrored.pixelColor(279, 150).alpha(),
            "dragging the right edge across the left edge exports a horizontally mirrored check");
    require(canvas.undo(), "undo the mirrored resize");
    convert(SnowCanvasSymbolType::Bracket);
    convert(SnowCanvasSymbolType::Cross);
    const auto cross = runtime.renderToImage({-300, -180, 600, 360}, {600, 360}, {});
    require(cross.pixelColor(210, 150).alpha() && cross.pixelColor(269, 150).alpha() &&
                !cross.pixelColor(240, 150).alpha() && !cross.pixelColor(240, 219).alpha(),
            "80-wide cross exports two independent diagonals");
    require(canvas.undo() && canvas.undo() && canvas.undo() && owner(runtime) == original,
            "type changes undo to exact original geometry");
}

void otherElementsSnapToBracketControls() {
    SnowCanvasRuntime runtime;
    const auto result = QJsonDocument::fromJson(runtime.applyAnnotationTransaction(
        R"({"version":1,"operations":[{"type":"bracket","points":[[-100,-100],[0,0],[-80,100]]}]})"));
    require(result.object().value("created_element_ids").toArray().size() == 1,
            "insert skewed bracket snap reference");
    const auto bracket = owner(runtime);
    SnowCanvasWidget canvas(runtime);
    canvas.resize(600, 360);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0, 0, 1) && canvas.setCanvasTool(SnowCanvasTool::Shape),
            "activate shape for bracket snapping");
    auto snap = canvas.canvasSnapConfig();
    snap.enabled = true;
    require(canvas.setCanvasSnapConfig(snap), "enable bracket control snapping");
    drag(canvas, {400, 40}, {303, 183});
    const auto session = runtime.serializeDocumentSession();
    const auto checkpoint = runtime.documentCheckpoint();
    const auto elementSlots = QJsonDocument::fromJson(session)
                                  .object()
                                  .value("document")
                                  .toObject()
                                  .value("slots")
                                  .toArray();
    int rectangles = 0;
    for (const auto& slot : elementSlots) {
        const auto data = slot.toObject().value("data").toObject();
        if (!data.contains("Rectangle"))
            continue;
        ++rectangles;
        const auto rect = data.value("Rectangle").toObject();
        const auto center = rect.value("center").toObject();
        require(center.value("x").toDouble() == 50 && center.value("y").toDouble() == -70 &&
                    rect.value("width").toDouble() == 100 && rect.value("height").toDouble() == 140,
                "rectangle edges snap independently to the bracket tip coordinates");
    }
    require(rectangles == 1 && owner(runtime) == bracket,
            "snapping creates one rectangle and preserves the bracket");
    require(canvas.undo() && owner(runtime) == bracket, "snapped creation undoes atomically");
    require(canvas.redo() && runtime.documentCheckpoint() == checkpoint,
            "redo restores snapped geometry");
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    controlsAndExport();
    symbolPlacementAndCursor();
    wheelOnOutOfRangeSelection();
    symbolConversionAndExport();
    otherElementsSnapToBracketControls();
    return 0;
}
