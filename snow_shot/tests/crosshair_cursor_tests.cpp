#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "../src/presentation/overlay/screenshotoverlaycursor.h"

#include <QApplication>
#include <QImage>
#include <QMouseEvent>
#include <cstdlib>
#include <iostream>

#ifdef Q_OS_WIN
#include "snow_capture.h"
#include <qt_windows.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void artworkAndScaling() {
#ifdef Q_OS_WIN
    SnowCaptureCursorImageView view{};
    require(snow_capture_crosshair_cursor_image(&view) != 0, "shared artwork must be available");
    require(view.width == 32 && view.height == 32 && view.hotspot_x == 16 && view.hotspot_y == 16 &&
                view.rgba_len == 32 * 32 * 4,
            "shared base image must retain its size and centered hotspot");
    for (qreal dpr : {1.0, 1.08, 1.25, 1.5, 1.52, 2.0}) {
        const auto cursor = snow_shot::presentation::crosshairCursor(dpr);
        require(cursor.shape() == Qt::BitmapCursor && cursor.hotSpot() == QPoint(16, 16),
                "custom crosshair must be a bitmap with the center hotspot");
        const auto image = cursor.pixmap().toImage().convertToFormat(QImage::Format_RGBA8888);
        const int physicalHotspot = qRound(16 * dpr);
        require(image.size() == QSize(physicalHotspot * 2, physicalHotspot * 2) &&
                    image.devicePixelRatio() == dpr,
                "crosshair raster must follow the display DPI");
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const auto sourceX = static_cast<quint64>(x) * view.width / image.width();
                const auto sourceY = static_cast<quint64>(y) * view.height / image.height();
                const auto* pixel = view.rgba + (sourceY * view.width + sourceX) * 4;
                require(image.pixelColor(x, y) == QColor(pixel[0], pixel[1], pixel[2], pixel[3]),
                        "Qt pixels must match the generator's nearest-neighbor mapping");
            }
        }
        require(cursor == snow_shot::presentation::crosshairCursor(dpr),
                "repeated crosshair requests must reuse the cursor");
        const int outline = physicalHotspot - qMax(1, image.width() / 32);
        require(image.pixelColor(physicalHotspot, physicalHotspot) == QColor(Qt::white) &&
                    image.pixelColor(outline, physicalHotspot) == QColor(Qt::white) &&
                    image.pixelColor(outline, outline) == QColor(Qt::black) &&
                    image.pixelColor(0, 0).alpha() == 0,
                "crosshair must have white fill, black outline and transparent corners");
    }
#else
    require(snow_shot::presentation::crosshairCursor().shape() == Qt::CrossCursor,
            "other platforms retain the native crosshair");
#endif
}

void canvasLayers() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    snow_shot::presentation::configureCanvasCrosshairCursor(canvas);
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate a crosshair tool");
    const auto expected = snow_shot::presentation::crosshairCursor(canvas.devicePixelRatioF());
    const auto drawing = canvas.cursor();
    require(drawing.shape() == Qt::BitmapCursor && drawing != expected,
            "drawing tools must add a sample to the platform crosshair");
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
    require(canvas.cursor() == expected, "screenshot selection must use the plain crosshair");
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    require(canvas.cursor() == drawing, "restore the cached drawing cursor after selection");
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::WaitCursor));
    require(canvas.cursor().shape() == Qt::WaitCursor,
            "non-crosshair host cursors retain priority");
    canvas.setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::IBeamCursor));
    canvas.clearCursorForLayer(SnowCanvasCursorLayer::Host);
    require(canvas.cursor().shape() == Qt::IBeamCursor, "clearing host reveals the latest tool");
    canvas.setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(Qt::CrossCursor));
    require(canvas.cursor() == expected, "host crosshairs retain the shared artwork");
}

void drawingStrokePreviews() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    snow_shot::presentation::configureCanvasCrosshairCursor(canvas);
    const qreal dpr = canvas.devicePixelRatioF();
    const auto plain = snow_shot::presentation::crosshairCursor(dpr);
    const QColor whiteOutline(255, 255, 255, 140);
    const QColor blackOutline(0, 0, 0, 140);
    const auto check = [&](QColor color, int width, QColor outline) {
        const QCursor cursor = canvas.cursor();
        const QImage image = cursor.pixmap().toImage();
        const QPoint hot = cursor.hotSpot();
        require(cursor.shape() == Qt::BitmapCursor && image.devicePixelRatio() == dpr &&
                    hot.x() > 0 && hot.y() > 0 &&
                    image.pixelColor(qRound(hot.x() * dpr), qRound(hot.y() * dpr)).alpha() > 0,
                "the original crosshair must remain visible at its hotspot");
#ifdef Q_OS_WIN
        require(hot == plain.hotSpot(), "keep the Windows artwork hotspot");
        const QImage base = plain.pixmap().toImage();
        for (int y = 0; y < base.height(); ++y)
            for (int x = 0; x < base.width(); ++x)
                if (base.pixelColor(x, y).alpha() != 0)
                    require(image.pixelColor(x, y) == base.pixelColor(x, y),
                            "the preview must preserve every Windows crosshair pixel");
#endif
        const int x = qRound((hot.x() + 18) * dpr);
        const int top = qRound((hot.y() + 8) * dpr);
        const qreal height = width * dpr;
        const int bottom = top + qCeil(height);
        require(image.rect().contains(x, bottom), "the stroke and its outline must fit");
        for (int y = top; y < top + qFloor(height); ++y)
            require(image.pixelColor(x, y) == color, "preview must match stroke color and width");
        const QColor lowerEdge = image.pixelColor(x, bottom);
        require(image.pixelColor(x, top - 1) == outline &&
                    (height == qFloor(height)
                         ? lowerEdge == outline
                         : lowerEdge.rgb() == outline.rgb() && lowerEdge.alpha() > 0),
                "the contrasting outline must sit outside the colored stroke");
    };
    const auto shape = [&](SnowCanvasShapeKind kind, QColor color, double width) {
        auto style = canvas.canvasStyleToolbarState().shapeStyle;
        style.stroke = color;
        style.strokeWidth = width;
        require(canvas.setCanvasShapeStylePatch(style,
                                                SnowCanvasShapeStylePropertyStrokeColor |
                                                    SnowCanvasShapeStylePropertyStrokeWidth,
                                                kind),
                "update drawing stroke");
    };
    for (const auto& [tool, kind] :
         {std::pair{SnowCanvasTool::Shape, SnowCanvasShapeKind::Rectangle},
          std::pair{SnowCanvasTool::SpeechBubble, SnowCanvasShapeKind::SpeechBubble},
          std::pair{SnowCanvasTool::Arrow, SnowCanvasShapeKind::Arrow},
          std::pair{SnowCanvasTool::Line, SnowCanvasShapeKind::Line},
          std::pair{SnowCanvasTool::RectangleHighlight, SnowCanvasShapeKind::RectangleHighlight}}) {
        require(canvas.setCanvasTool(tool), "activate a shape stroke");
        shape(kind, Qt::blue, 1);
        check(Qt::blue, 1, whiteOutline);
        shape(kind, QColor(0, 255, 0, 128), 4);
        check(QColor(0, 255, 0, 128), 4, blackOutline);
    }
    require(canvas.setViewportCamera(0, 0, 2), "zoom the canvas");
    check(QColor(0, 255, 0, 128), 8, blackOutline);
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::red, 6);
    check(Qt::red, 12, whiteOutline);
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::red, 72);
    const auto large = canvas.cursor();
    require(large.pixmap().toImage().pixelColor(qRound((large.hotSpot().x() + 18) * dpr),
                                                qRound((large.hotSpot().y() + 8) * dpr) - 1) ==
                whiteOutline,
            "the width label must use the same outline as the stroke sample");
    require(canvas.setViewportCamera(0, 0, 1), "zoom out with a large stroke");
    require(canvas.cursor() == large,
            "an oversized sample must reuse its configured width label across zoom levels");
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::red, 36);
    require(canvas.cursor().pixmap().toImage() != large.pixmap().toImage(),
            "different large widths must not collapse to the same clipped line");
    const auto label = canvas.cursor();
    auto font = canvas.font();
    font.setStretch(180);
    canvas.setFont(font);
    const auto stretched = canvas.cursor();
    require(stretched.pixmap().toImage() != label.pixmap().toImage(),
            "changing the canvas font must refresh a stationary width label");
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::blue, 36);
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::red, 36);
    require(canvas.cursor().pixmap().toImage() == stretched.pixmap().toImage(),
            "the refreshed label must match a newly rendered label");
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::red, 0);
    require(canvas.cursor() == plain, "a fill-only highlight must not show a sample");
    shape(SnowCanvasShapeKind::RectangleHighlight, Qt::transparent, 4);
    require(canvas.cursor() == plain, "a transparent stroke must not leave a preview");

    SnowCanvasDistanceStyle distance;
    distance.stroke = Qt::magenta;
    distance.strokeWidth = 3;
    require(canvas.setCanvasTool(SnowCanvasTool::Distance) &&
                canvas.setCanvasDistanceStyle(distance),
            "configure distance");
    check(Qt::magenta, 3, whiteOutline);
    SnowCanvasAngleStyle angle;
    angle.stroke = Qt::green;
    angle.strokeWidth = 5;
    require(canvas.setCanvasTool(SnowCanvasTool::Angle) && canvas.setCanvasAngleStyle(angle),
            "configure angle");
    check(Qt::green, 5, blackOutline);
    SnowCanvasMagnifierStyle magnifier;
    magnifier.stroke = Qt::cyan;
    magnifier.strokeWidth = 6;
    require(canvas.setCanvasTool(SnowCanvasTool::Magnifier) &&
                canvas.applyStyleEdit(SnowCanvasMagnifierEdit{
                    magnifier, SnowCanvasMagnifierStylePropertyStrokeColor |
                                   SnowCanvasMagnifierStylePropertyStrokeWidth}),
            "configure magnifier");
    check(Qt::cyan, 6, blackOutline);
    SnowCanvasBracketStyle bracket;
    bracket.stroke = Qt::yellow;
    bracket.strokeWidth = 2;
    require(canvas.setCanvasTool(SnowCanvasTool::Bracket) && canvas.setCanvasBracketStyle(bracket),
            "configure bracket");
    const QPointF pos = canvas.rect().center();
    QMouseEvent move(QEvent::MouseMove, pos, canvas.mapToGlobal(pos), Qt::NoButton, Qt::NoButton,
                     Qt::NoModifier);
    QApplication::sendEvent(&canvas, &move);
    check(Qt::yellow, 2, blackOutline);
    for (auto type : {SnowCanvasSymbolType::CheckMark, SnowCanvasSymbolType::Cross}) {
        bracket.symbolType = type;
        require(canvas.setCanvasBracketStyle(bracket) && canvas.cursor().shape() == Qt::BlankCursor,
                "the existing symbol preview must replace the crosshair");
    }
    for (auto tool : {SnowCanvasTool::RectangleFilter, SnowCanvasTool::RectangleEraser,
                      SnowCanvasTool::SmartEraser, SnowCanvasTool::Spotlight}) {
        require(canvas.setCanvasTool(tool) && canvas.cursor() == plain,
                "region tools without a stroke must keep the plain crosshair");
    }
}

void mixedDpiOverlayRevealsKeepThePointerCursor() {
    const QRect displays[]{QRect(-1920, 0, 1920, 1080), QRect(0, 0, 2560, 1440)};
    const qreal scales[]{1.0, 1.5};
    QCursor displayedCursor(Qt::ArrowCursor);
    QPoint cursorPosition;
    int commits = 0;
    const auto revealOrFocus = [&](int display) {
        snow_shot::presentation::detail::commitOverlayCursor(
            displays[display], cursorPosition, [&]() {
                ++commits;
                displayedCursor = snow_shot::presentation::crosshairCursor(scales[display]);
            });
    };
    const auto requirePointerCursor = [&](int owner) {
        require(displayedCursor == snow_shot::presentation::crosshairCursor(scales[owner]),
                "revealing or focusing another display must preserve the pointer's cursor scale");
    };

    for (int owner : {0, 1}) {
        cursorPosition = displays[owner].center();
        const int other = 1 - owner;
        revealOrFocus(owner);
        requirePointerCursor(owner);
        const int initialCommits = commits;
        // The pointer's overlay reveals first. The other display reveals on a
        // queued callback, interleaved with activation/focus callbacks.
        revealOrFocus(other);
        requirePointerCursor(owner);
        require(commits == initialCommits,
                "a secondary reveal must not install a native cursor for the wrong display");
        revealOrFocus(owner);
        revealOrFocus(other);
        requirePointerCursor(owner);

        // A queued activation must use the live pointer after it crosses displays.
        cursorPosition = displays[other].center();
        revealOrFocus(other);
        const int movedCommits = commits;
        revealOrFocus(owner);
        requirePointerCursor(other);
        require(commits == movedCommits,
                "an old keyboard owner must not replace the new pointer owner's cursor");
    }

    for (const QPoint& position : {QPoint(-1, 0), QPoint(0, 0), QPoint(2559, 1439)}) {
        cursorPosition = position;
        const int before = commits;
        revealOrFocus(0);
        revealOrFocus(1);
        const int owner = position.x() < 0 ? 0 : 1;
        requirePointerCursor(owner);
        require(commits == before + 1, "display boundaries must have exactly one cursor owner");
    }
    cursorPosition = QPoint(2560, 1440);
    const int before = commits;
    revealOrFocus(0);
    revealOrFocus(1);
    require(commits == before, "overlays must not install a cursor outside their capture geometry");
}

#ifdef Q_OS_WIN
void initialNativeCursor() {
    for (qreal dpr : {1.0, 1.08, 1.1, 1.25, 1.5, 1.52, 2.0}) {
        const HCURSOR previous = GetCursor();
        const bool applied = snow_shot::presentation::applyNativeCrosshairCursor(dpr);
        const HCURSOR first = GetCursor();
        ICONINFO info{};
        const bool inspected = applied && GetIconInfo(first, &info);
        BITMAP bitmap{};
        const bool sized = inspected && GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap);
        const bool reused =
            snow_shot::presentation::applyNativeCrosshairCursor(dpr) && GetCursor() == first;
        SetCursor(previous);
        if (info.hbmColor)
            DeleteObject(info.hbmColor);
        if (info.hbmMask)
            DeleteObject(info.hbmMask);
        const int size = 2 * qRound(16 * dpr);
        require(applied && inspected && sized && bitmap.bmWidth == size &&
                    bitmap.bmHeight == size &&
                    info.xHotspot == static_cast<DWORD>((size + 1) / 2) &&
                    info.yHotspot == static_cast<DWORD>((size + 1) / 2) && reused,
                "initial native crosshair must be realized and cached before it is displayed");
    }
}
#endif
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (app.arguments().contains(QStringLiteral("--native-only"))) {
        initialNativeCursor();
        return 0;
    }
#endif
    artworkAndScaling();
    canvasLayers();
    drawingStrokePreviews();
    mixedDpiOverlayRevealsKeepThePointerCursor();
    return 0;
}
