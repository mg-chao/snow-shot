#include "../../test-support/canvas_quick_selection_test_support.h"
#include "angle_wheel_host_test_support.h"
#include "canvas_preferences_test_support.h"
#include "../src/presentation/overlay/screenshotoverlaycanvaswidget.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "close_release_native_test_support.h"
#include "screenshot_guide_targets_test_support.h"
#include "shortcut_layout_test_support.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/presentation/screenshotcursorimagesource.h"
#include "snow_shot/presentation/directcapturehistory.h"
#include "snow_shot/presentation/screenshothistoryservice.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotpointerpolicy.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotguidelinerendering.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrtextlayer.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotselectionbackground.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "snow_shot/presentation/screenshotoverlaycanvaspresenter.h"
#include "snow_shot/presentation/screenshotoverlayeventsink.h"
#include "snow_shot/presentation/screenshotoverlaypool.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/screenshotscrollingthumbnailwidget.h"
#include "snow_shot/presentation/screenshotshortcuthints.h"
#include "snow_shot/presentation/screenshotuipreferences.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "theme/theme_manager.h"
#include "widgets/checkerboard.h"
#include "widgets/message.h"
#include "widgets/popover.h"
#include "widgets/tooltip.h"

#include <QApplication>
#include <QScopeGuard>
#include <QBackingStore>
#include <QColor>
#include <QCursor>
#include <QEvent>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QFontDatabase>
#include <QGraphicsItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QMouseEvent>
#include <QTabletEvent>
#include <QObject>
#include <QPainter>
#include <QStyleOptionGraphicsItem>
#include <QPainterPathStroker>
#include <QPaintEvent>
#include <QPointer>
#include <QPushButton>
#include <QRegion>
#include <QRawFont>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QTextBoundaryFinder>
#include <QTranslator>
#include <QWheelEvent>
#include <QWindow>
#include <private/qwindow_p.h>
#include <private/qhighdpiscaling_p.h>
#include <qpa/qplatformwindow.h>
#include <QScreen>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#ifdef Q_OS_MACOS
#include "macos_native_input.h"
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

// Renders the OCR filter the way the recognition worker does and reports the
// canvas rect covered by the (cropped) result.
QImage testRenderOcrFilteredImage(const QImage& source, const QRectF& canvasRect,
                                  const ScreenshotOcrPresentation& presentation,
                                  const QColor& background, QRectF* filteredCanvasRect) {
    QRect filteredPixels;
    QImage filtered = renderScreenshotOcrFilteredImage(source, canvasRect, presentation, background,
                                                       1.0, &filteredPixels);
    if (filteredCanvasRect != nullptr) {
        *filteredCanvasRect =
            screenshotOcrFilteredImageCanvasRect(canvasRect, source.size(), filteredPixels);
    }
    return filtered;
}

class NoopOverlayEventSink : public ScreenshotOverlayEventSink {
  public:
    ScreenshotOverlayRightClickResult rightClickResult = ScreenshotOverlayRightClickResult::Ignored;
    std::function<ScreenshotOverlayRightClickResult(ScreenshotOverlayWindow*, const QPointF&)>
        rightClick;
    bool consumeWheel = false;
    int wheelCalls = 0;
    std::function<void(const QWheelEvent&)> wheelReceived;
    std::function<void()> cancel = [] {};
    void completeRightClickCancellation() override {
        cancel();
    }
    bool shouldHandleOverlayMouseEvent(const ScreenshotOverlayWindow*, const QPointF&,
                                       bool) const override {
        return false;
    }

    void handleOverlayMousePress(ScreenshotOverlayWindow*, const QPointF&) override {}

    void handleOverlayMouseMove(ScreenshotOverlayWindow*, const QPointF&) override {}

    void handleOverlayMouseRelease(ScreenshotOverlayWindow*, const QPointF&) override {}

    ScreenshotOverlayRightClickResult handleOverlayRightClick(ScreenshotOverlayWindow* overlay,
                                                              const QPointF& point) override {
        return rightClick ? rightClick(overlay, point) : rightClickResult;
    }

    bool handleOverlayWheel(ScreenshotOverlayWindow*, const QWheelEvent& event) override {
        ++wheelCalls;
        if (wheelReceived)
            wheelReceived(event);
        return consumeWheel;
    }

    bool shouldBlockUnhandledOverlayKeyInput() const override {
        return false;
    }

    void raiseToolbarForCanvasInteraction() override {}
};

void pointerPresentationRespectsOverlayInputGate() {
    class Sink final : public NoopOverlayEventSink {
      public:
        bool inputAllowed = false;
        int pointerCalls = 0;
        ScreenshotOverlayWindow* pointerOwner = nullptr;
        QPointF pointerPosition;

        bool acceptOverlayInput(bool) override {
            return inputAllowed;
        }
        bool presentOverlayPointer(ScreenshotOverlayWindow* overlay,
                                   const QPointF& position) override {
            ++pointerCalls;
            pointerOwner = overlay;
            pointerPosition = position;
            return true;
        }
    } sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.setCaptureGeometry(QRect(-320, -240, 320, 240));
    canvas->setInteractionEnabled(false);

    const auto sendMove = [&](const QPointF& position) {
        QMouseEvent event(QEvent::MouseMove, position,
                          QPointF(overlay.captureGeometry().topLeft()) + position, Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    };
    sendMove(QPointF(20.5, 21.25));
    require(sink.pointerCalls == 0,
            "rejected startup pointer input must not alter presentation state");

    QPointingDevice pen(QStringLiteral("overlay tablet"), 91, QInputDevice::DeviceType::Stylus,
                        QPointingDevice::PointerType::Pen,
                        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
                        3);
    const auto sendTabletMove = [&](const QPointF& position) {
        QTabletEvent event(QEvent::TabletMove, &pen, position,
                           QPointF(overlay.captureGeometry().topLeft()) + position, 0.5, 0, 0, 0, 0,
                           0, Qt::NoModifier, Qt::NoButton, Qt::LeftButton);
        QApplication::sendEvent(canvas, &event);
    };
    sendTabletMove(QPointF(20.5, 21.25));
    require(sink.pointerCalls == 0,
            "rejected startup tablet input must not alter pointer presentation");

    sink.inputAllowed = true;
    const QPointF livePosition(319.75, 239.125);
    sendMove(livePosition);
    require(sink.pointerCalls == 1 && sink.pointerOwner == &overlay &&
                sink.pointerPosition == livePosition,
            "accepted canvas-owned pointer input preserves its owner and fractional position");
    sendTabletMove(livePosition);
    require(sink.pointerCalls == 2 && sink.pointerOwner == &overlay &&
                sink.pointerPosition == livePosition,
            "accepted tablet input follows the same owner and subpixel pointer presentation");

    sink.inputAllowed = false;
    sendMove(QPointF(4.0, 5.0));
    sendTabletMove(QPointF(4.0, 5.0));
    require(sink.pointerCalls == 2 && sink.pointerPosition == livePosition,
            "closing the input gate must preserve the last accepted pointer presentation");
}

void nativeTabletBarrelButtonsPreserveOverlayBrushOwnership() {
    class Sink final : public NoopOverlayEventSink {
      public:
        int rightClicks = 0;
        ScreenshotOverlayRightClickResult handleOverlayRightClick(ScreenshotOverlayWindow*,
                                                                  const QPointF&) override {
            ++rightClicks;
            return ScreenshotOverlayRightClickResult::CancelCapture;
        }
    } sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.setCaptureGeometry(QRect(0, 0, 320, 240));
    overlay.show();
    QApplication::processEvents();
    canvas->setInteractionEnabled(true);
    require(canvas->setCanvasTool(SnowCanvasTool::FreeDraw), "activate the overlay tablet brush");
    QPointingDevice pen(QStringLiteral("overlay barrel tablet"), 94,
                        QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
                        3);
    const auto pointer = [&](QEvent::Type type, QPointF point, Qt::MouseButton button,
                             Qt::MouseButtons buttons) {
        QTabletEvent event(type, &pen, point, canvas->mapToGlobal(point), 0.6, 0, 0, 0, 0, 0,
                           Qt::NoModifier, button, buttons);
        event.setAccepted(false);
        QApplication::sendEvent(canvas, &event);
        require(event.isAccepted(), "overlay accepts every owned tablet brush packet");
    };
    pointer(QEvent::TabletPress, {40, 100}, Qt::LeftButton, Qt::LeftButton);
    pointer(QEvent::TabletMove, {140, 100}, Qt::NoButton, Qt::LeftButton);
    pointer(QEvent::TabletPress, {140, 100}, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    pointer(QEvent::TabletRelease, {140, 100}, Qt::RightButton, Qt::LeftButton);
    require(sink.rightClicks == 0 && !canvas->canvasHistoryState().canUndo,
            "an active tablet barrel button cannot cancel capture or end the brush stroke");
    pointer(QEvent::TabletMove, {220, 100}, Qt::NoButton, Qt::LeftButton);
    pointer(QEvent::TabletRelease, {220, 100}, Qt::LeftButton, Qt::NoButton);
    require(canvas->canvasHistoryState().canUndo && canvas->undo() &&
                !canvas->canvasHistoryState().canUndo,
            "lifting the tip commits the overlay's entire native brush gesture once");
}

// QWidget::setCursor()/unsetCursor() each emit CursorChange and, once the
// widget lives in a shown native window, each changed-shape transition is
// forwarded to the native cursor sprite. Counting these events makes cursor
// churn observable without a real window.
class CursorChangeCounter final : public QObject {
  public:
    explicit CursorChangeCounter(QWidget* widget) : m_widget(widget) {
        m_widget->installEventFilter(this);
    }

    ~CursorChangeCounter() override {
        if (m_widget != nullptr) {
            m_widget->removeEventFilter(this);
        }
    }

    int count = 0;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == m_widget && event->type() == QEvent::CursorChange) {
            ++count;
        }
        return QObject::eventFilter(watched, event);
    }

  private:
    QPointer<QWidget> m_widget;
};

class WheelTestCanvas final : public SnowCanvasWidget {
  public:
    using SnowCanvasWidget::SnowCanvasWidget;
    void dispatchWheel(QWheelEvent* event) {
        wheelEvent(event);
    }
};

class CanvasPaintObserver final : public QObject {
  public:
    explicit CanvasPaintObserver(ScreenshotOverlayWindow& overlay) : m_overlay(overlay) {}

    void begin() {
        m_observing = true;
        m_sawPaint = false;
        m_maskWasEmpty = true;
    }

    [[nodiscard]] bool sawPaint() const {
        return m_sawPaint;
    }

    [[nodiscard]] bool maskWasEmpty() const {
        return m_maskWasEmpty;
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (m_observing && event != nullptr && event->type() == QEvent::Paint) {
            m_sawPaint = true;
            m_maskWasEmpty = m_maskWasEmpty && m_overlay.mask().isEmpty();
        }
        return QObject::eventFilter(watched, event);
    }

  private:
    ScreenshotOverlayWindow& m_overlay;
    bool m_observing = false;
    bool m_sawPaint = false;
    bool m_maskWasEmpty = true;
};

class CanvasPaintRegionObserver final : public QObject {
  public:
    void begin() {
        m_region = {};
        m_observing = true;
    }

    [[nodiscard]] QRegion region() const {
        return m_region;
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        Q_UNUSED(watched);
        if (m_observing && event != nullptr && event->type() == QEvent::Paint) {
            m_region += static_cast<QPaintEvent*>(event)->region();
        }
        return false;
    }

  private:
    QRegion m_region;
    bool m_observing = false;
};

QImage renderCanvas(SnowCanvasWidget& canvas, qreal devicePixelRatio = 1.0) {
    const QSize deviceSize(qCeil(canvas.width() * devicePixelRatio),
                           qCeil(canvas.height() * devicePixelRatio));
    QImage output(deviceSize, QImage::Format_RGBA8888);
    output.setDevicePixelRatio(devicePixelRatio);
    output.fill(Qt::transparent);
    QPainter painter(&output);
    canvas.render(&painter);
    painter.end();
    return output;
}

void directCaptureHistoryUsesTheEditorCoordinateSystem() {
    using namespace snow_shot::presentation;
    for (const auto target :
         {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor}) {
        for (int storedFormat = 0; storedFormat < 3; ++storedFormat) {
            QTemporaryDir temporary;
            auto repository = snow_shot::storage::makeCaptureHistoryRepository(temporary.path());
            SnowCanvasRuntime runtime;
            NoopOverlayEventSink sink;
            ScreenshotOverlayWindow left(sink, new SnowCanvasWidget(runtime));
            ScreenshotOverlayWindow right(sink, new SnowCanvasWidget(runtime));
            ScreenshotDisplaySession displays;
            DirectCaptureFrame captured;
            const QRect physicalRects[] = {QRect(-400, -200, 200, 120), QRect(0, 0, 200, 120)};
            const QColor colors[] = {QColor(180, 40, 60), QColor(40, 160, 80)};
            ScreenshotOverlayWindow* overlays[] = {&left, &right};
            for (int i = 0; i < 2; ++i) {
                QImage image(physicalRects[i].size(), QImage::Format_RGB32);
                image.fill(colors[i]);
                image.setPixelColor(100, 60, QColor(30, 60, 190));
                CapturedDisplayModel model;
                model.stableId = QString::number(i);
                model.name = QStringLiteral("History fixture %1").arg(i);
                model.physicalRect = physicalRects[i];
                model.active = true;
                model.image = image;
                captured.displays.push_back({image, physicalRects[i], model.stableId, model.name});
                displays.appendDisplay(model, overlays[i]);
            }
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            // Keep widget geometry deterministic while retaining the real normalized canvas layout.
            for (int i = 0; i < 2; ++i) {
                displays.displayAt(i).screen = nullptr;
                displays.displayAt(i).logicalRect = QRect(i * 200, 0, 200, 120);
            }
            captured.physicalBounds = target == DirectCaptureTarget::FocusedWindow
                                          ? QRect(20, 25, 60, 40)
                                          : physicalRects[1];
            captured.image = captured.displays[1].image.copy(
                captured.physicalBounds.translated(-physicalRects[1].topLeft()));
            DirectCaptureRequest request;
            request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
            request.target = target;
            request.requestedAt = QDateTime::currentDateTimeUtc();
            auto draft = directCaptureHistoryDraft({request, captured});
            if (storedFormat == 1) {
                // Reproduce complete sessions written with absolute desktop coordinates.
                draft.canvasBounds.translate(geometry.canvasOrigin());
                draft.selection.rectangle.translate(geometry.canvasOrigin());
                for (auto& saved : draft.displays)
                    *saved.sourceCanvasOrigin += geometry.canvasOrigin();
            } else if (storedFormat == 2) {
                // The first direct-capture implementation persisted only the positioned target
                // image.
                draft.contentKind = snow_shot::storage::CaptureHistoryContentKind::Image;
                draft.canvasBounds = captured.physicalBounds;
                draft.selection.rectangle = captured.physicalBounds;
                draft.displays = {{QStringLiteral("target"), QStringLiteral("Target"),
                                   captured.image, captured.physicalBounds.topLeft()}};
            }
            const auto published = repository->publish(std::move(draft)).get();
            require(published.storage.success, "failed to persist editor rendering fixture");
            ScreenshotOverlayCanvasPresenter presenter(
                [](ScreenshotOverlayWindow* overlay) { return overlay; });
            presenter.applyDisplayModels(displays);
            left.show();
            right.show();
            QApplication::processEvents();
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(QRect(10, 10, 30, 30));
            ScreenshotInteractionState interaction;
            interaction.confirmSelection();
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotHistoryService history({displays, runtime, selection, interaction,
                                              intelligent,
                                              [&]() { presenter.applyDisplayModels(displays); }},
                                             *repository);
            if (storedFormat == 2) {
                require(!history.navigateToRecord(published.record.id),
                        "legacy target-only sessions cannot be restored");
                const auto result = repository->loadResultImagePreservingRecord(published.record);
                require(result && result->size() == captured.image.size(),
                        "legacy history retains its final image");
                for (int y = 0; y < result->height(); ++y) {
                    for (int x = 0; x < result->width(); ++x) {
                        require(result->pixelColor(x, y) == captured.image.pixelColor(x, y),
                                "legacy history retains the composited pixels");
                    }
                }
                continue;
            }
            require(history.navigateToRecord(published.record.id),
                    "history rendering navigation failed");
            QElapsedTimer timer;
            timer.start();
            while (history.navigationInProgress() && timer.elapsed() < 5000) {
                QApplication::processEvents();
                QThread::msleep(1);
            }
            require(!history.navigationInProgress(), "history rendering navigation timed out");
            const QRect expected =
                geometry.canvasRectForPhysicalRect(displays, captured.physicalBounds)
                    .toAlignedRect();
            const bool selectionMatches = selection.pixelSelection() == expected;
            bool pixelsMatch = true;
            for (int i = 0; i < 2; ++i) {
                overlays[i]->setScreenshotMaskVisible(false);
                const QImage rendered = renderCanvas(*overlays[i]->canvas());
                const QColor actual = rendered.pixelColor(30, 30);
                pixelsMatch &=
                    rendered.convertToFormat(QImage::Format_RGB32) == captured.displays[i].image;
                std::cout << "history display " << i << " pixel=" << actual.name().toStdString()
                          << " expected=" << colors[i].name().toStdString() << '\n';
            }
            std::cout << "selection actual=" << selection.pixelSelection().x() << ','
                      << selection.pixelSelection().y() << " expected=" << expected.x() << ','
                      << expected.y() << '\n';
            require(selectionMatches && pixelsMatch,
                    "history Edit displaced the selection or failed to render the saved desktop");
        }
    }
}

void layeredImageSourceMatchesMaterializedOutput() {
    QImage leftImage(QSize(80, 60), QImage::Format_ARGB32_Premultiplied);
    QImage rightImage(QSize(70, 50), QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < leftImage.height(); ++y) {
        for (int x = 0; x < leftImage.width(); ++x) {
            leftImage.setPixelColor(x, y, QColor((x * 5) % 256, (y * 7) % 256, 31, 255));
        }
    }
    for (int y = 0; y < rightImage.height(); ++y) {
        for (int x = 0; x < rightImage.width(); ++x) {
            rightImage.setPixelColor(x, y, QColor(197, (x * 3) % 256, (y * 11) % 256, 255));
        }
    }

    const QRectF selection(0.0, 0.0, 100.0, 50.0);
    ScreenshotImageSource source = ScreenshotImageSource::fromLayers({
        ScreenshotImageLayer{leftImage, QRectF(-20.0, -10.0, 80.0, 60.0),
                             QRectF(0.0, 0.0, 60.0, 50.0)},
        ScreenshotImageLayer{rightImage, QRectF(60.0, 0.0, 70.0, 50.0),
                             QRectF(60.0, 0.0, 40.0, 50.0)},
    });
    require(source.isLayered(), "layered screenshot source fixture should be valid");

    const QImage materialized =
        materializeScreenshotImageSource(source, selection, selection.size().toSize());
    require(!materialized.isNull() && materialized.size() == QSize(100, 50),
            "layered screenshot source should materialize at selection size");

    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setImageSource(source);
    QImage direct(materialized.size(), QImage::Format_ARGB32_Premultiplied);
    direct.fill(Qt::transparent);
    QPainter painter(&direct);
    renderer.renderBeforeCanvas(
        painter, SnowCanvasRenderContext{direct.rect(), QRegion(direct.rect()), QTransform(), 1.0});
    painter.end();

    require(direct == materialized,
            "direct layered rendering and lazy materialization should be pixel equivalent");
    require(direct.pixelColor(0, 0) == leftImage.pixelColor(20, 10) &&
                direct.pixelColor(99, 49) == rightImage.pixelColor(39, 49),
            "layer mapping should preserve cropped source coordinates on both displays");
}

void physicalViewportRenderingPreservesEveryPixelAtFractionalDprs() {
    const QSize physicalSize(321, 181);
    QImage source(physicalSize, QImage::Format_RGBA8888);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            source.setPixelColor(x, y,
                                 QColor((x * 37 + y * 17 + 11) % 256, (x * 13 + y * 43 + 29) % 256,
                                        (x * 53 + y * 7 + 47) % 256, 255));
        }
    }

    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setImage(source, QRectF(QPointF(), QSizeF(physicalSize)));
    renderer.setImageViewportPhysicalSize(physicalSize);

    constexpr std::array<qreal, 4> devicePixelRatios{1.25, 1.5, 1.75, 2.25};
    for (const qreal devicePixelRatio : devicePixelRatios) {
        QImage output(physicalSize, QImage::Format_RGBA8888);
        output.setDevicePixelRatio(devicePixelRatio);
        output.fill(QColor(1, 2, 3));

        QPainter painter(&output);
        const QRect logicalViewport(QPoint(),
                                    QSize(qCeil(physicalSize.width() / devicePixelRatio),
                                          qCeil(physicalSize.height() / devicePixelRatio)));
        const SnowCanvasRenderContext context{
            logicalViewport,
            QRegion(logicalViewport),
            QTransform(),
            devicePixelRatio,
        };
        renderer.renderBeforeCanvas(painter, context);
        painter.end();

        require(output.size() == source.size(),
                "fractional-DPI physical rendering should preserve raw dimensions");
        for (int y = 0; y < source.height(); ++y) {
            for (int x = 0; x < source.width(); ++x) {
                require(output.pixel(x, y) == source.pixel(x, y),
                        "fractional-DPI physical rendering should preserve every raw pixel");
            }
        }
    }
}

void overlayCanvasCoversDisplaySafeAreas() {
    // Supply the same QPA inset Cocoa reports for a notched screen, without
    // requiring that hardware or a desktop session. Only synchronous layout
    // runs with this handle; native painting and teardown use the real handle.
    class SafeAreaWindow final : public QPlatformWindow {
      public:
        explicit SafeAreaWindow(QWindow* window) : QPlatformWindow(window) {}
        QMargins margins;
        QMargins safeAreaMargins() const override {
            return margins;
        }
    };

    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    const QRect displayGeometry(-640, -480, 640, 480);
    overlay.setCaptureGeometry(displayGeometry);
    auto* regionControl =
        overlay.findChild<QWidget*>(QStringLiteral("screenshotRegionTypeControl"));
    require(regionControl != nullptr, "overlay must own the region switch prompt");
    for (int surface = 0; surface < 2; ++surface) {
        overlay.restoreNativeSurface();
        for (int reveal = 0; reveal < 2; ++reveal) {
            overlay.show();
            QApplication::processEvents();
            {
                QWindow* window = overlay.windowHandle();
                SafeAreaWindow platform(window);
                platform.setGeometry(QHighDpi::toNativePixels(window->geometry(), window));
                const QScopedValueRollback handle(QWindowPrivate::get(window)->platformWindow,
                                                  static_cast<QPlatformWindow*>(&platform));
                for (const QMargins margins :
                     {QMargins(0, 38, 0, 0), QMargins(), QMargins(0, 24, 0, 0)}) {
                    // QPA supplies native pixels; QWindow exposes logical margins.
                    platform.margins = QHighDpi::toNativePixels(margins, window);
                    require(window->safeAreaMargins() == margins,
                            "the fixture must expose the display safe area through QPA");
                    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Rectangle, {},
                                                        {});
                    require(regionControl->y() == margins.top() + 12,
                            "showing the region prompt must leave a gap below the notch");
                    regionControl->move(0, 0);
                    QEvent changed(QEvent::SafeAreaMarginsChange);
                    QCoreApplication::sendEvent(window, &changed);
                    require(regionControl->y() == margins.top() + 12 &&
                                regionControl->x() ==
                                    (overlay.width() - regionControl->width()) / 2,
                            "safe-area changes must reposition and center the region prompt");
                    overlay.layout()->invalidate();
                    overlay.layout()->activate();
                    require(canvas->size() == displayGeometry.size(),
                            "display safe areas must not inset or shrink the screenshot canvas");
                    require(canvas->mapToGlobal(QPoint()) == displayGeometry.topLeft() &&
                                canvas->mapToGlobal(canvas->rect().bottomRight()) ==
                                    displayGeometry.bottomRight(),
                            "canvas coordinates must stay aligned with both display corners");
                }
            }
            overlay.hide();
        }
        overlay.releaseNativeSurface();
    }
}

void overlayReceivesDisplayBoundaryInput(bool native) {
    class Sink final : public NoopOverlayEventSink {
      public:
        QVector<QPointF> presses;
        QVector<QPointF> releases;
        QPointF lastMove;
        bool shouldHandleOverlayMouseEvent(const ScreenshotOverlayWindow*, const QPointF&,
                                           bool) const override {
            return true;
        }
        void handleOverlayMousePress(ScreenshotOverlayWindow*, const QPointF& point) override {
            presses.append(point);
        }
        bool handleRegionDoubleClick(ScreenshotOverlayWindow* overlay,
                                     const QPointF& point) override {
            handleOverlayMousePress(overlay, point);
            return true;
        }
        void handleOverlayMouseRelease(ScreenshotOverlayWindow*, const QPointF& point) override {
            releases.append(point);
        }
        void handleOverlayMouseMove(ScreenshotOverlayWindow*, const QPointF& point) override {
            lastMove = point;
        }
    } sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    const QList<QRect> displays =
        native ? QList<QRect>{QGuiApplication::primaryScreen()->geometry()}
               : QList<QRect>{QRect(0, 0, 320, 240), QRect(-320, -240, 320, 240)};
    for (const QRect& display : displays) {
        for (int surface = 0; surface != 2; ++surface) {
            overlay.setCaptureGeometry(display);
            overlay.restoreNativeSurface();
            QImage image(display.size(), QImage::Format_RGB32);
            image.fill(QColor(40, 80, 120));
            overlay.setScreenshotImage(image, QRectF(QPointF(), display.size()));
            overlay.setScreenshotMaskVisible(false);
            canvas->setViewportCamera(display.width() / 2.0, display.height() / 2.0, 1.0);
            for (int reveal = 0; reveal != 2; ++reveal) {
                overlay.show();
                QApplication::processEvents();
#ifdef Q_OS_MACOS
                if (native) {
                    macActivateApplication();
                    overlay.activateWindow();
                    QElapsedTimer timer;
                    timer.start();
                    while (!macWindowReceivesPoint(&overlay, display.center()) &&
                           timer.elapsed() < 1000) {
                        QApplication::processEvents();
                        QThread::msleep(1);
                    }
                }
#endif
                require(overlay.captureGeometry() == display && canvas->size() == display.size() &&
                            canvas->mapToGlobal(QPoint()) == display.topLeft(),
                        "native frame padding must preserve the captured viewport");
                const QImage rendered = canvas->grab().toImage();
                require(rendered.pixelColor(0, 0) == image.pixelColor(0, 0) &&
                            rendered.pixelColor(rendered.width() - 1, rendered.height() - 1) ==
                                image.pixelColor(image.width() - 1, image.height() - 1),
                        "frame padding must not leave a blank strip in the captured canvas");
                const QList<QPoint> points{QPoint(0, 0),
                                           QPoint(display.width() / 2, 0),
                                           QPoint(display.width() - 1, 0),
                                           QPoint(0, display.height() - 1),
                                           QPoint(display.width() - 1, display.height() - 1),
                                           QPoint(1, 1)};
                for (const QPoint& point : points) {
                    const QPoint global = display.topLeft() + point;
                    require(canvas->mapToGlobal(point) == global &&
                                overlay.canvasLocalPosition(global) == point,
                            "boundary coordinates must round-trip without a pixel offset");
                    sink.presses.clear();
                    sink.releases.clear();
#ifdef Q_OS_MACOS
                    if (native) {
                        require(macWindowReceivesPoint(&overlay, global),
                                "WindowServer must route the exact display boundary to capture");
                        macPostClick(global);
                    } else
#endif
                    {
                        for (QEvent::Type type :
                             {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                            QMouseEvent event(type, point, global, Qt::LeftButton,
                                              type == QEvent::MouseButtonPress ? Qt::LeftButton
                                                                               : Qt::NoButton,
                                              Qt::NoModifier);
                            QApplication::sendEvent(canvas, &event);
                        }
                    }
                    require(sink.presses == QVector<QPointF>{point} &&
                                sink.releases == QVector<QPointF>{point},
                            "each boundary click must reach the canvas exactly once");
                }
                sink.presses.clear();
                sink.releases.clear();
                const QPoint end(100, 80);
#ifdef Q_OS_MACOS
                if (native) {
                    MacMouseDrag drag(display.topLeft());
                    drag.moveTo(display.topLeft() + end);
                    drag.finish();
                } else
#endif
                {
                    QMouseEvent press(QEvent::MouseButtonPress, QPoint(), display.topLeft(),
                                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent move(QEvent::MouseMove, end, display.topLeft() + end, Qt::NoButton,
                                     Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, end, display.topLeft() + end,
                                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(canvas, &press);
                    QApplication::sendEvent(canvas, &move);
                    QApplication::sendEvent(canvas, &release);
                }
                require(
                    sink.presses == QVector<QPointF>{QPointF()} &&
                        sink.releases == QVector<QPointF>{end} && sink.lastMove == end &&
                        overlay.captureGeometry() == display,
                    "a drag from the screen corner must reach selection without resizing capture");
                overlay.setScrollingCaptureMode(true);
                require(overlay.mask().isEmpty() && overlay.captureGeometry() == display,
                        "scrolling must preserve the full display surface without a native mask");
                overlay.setScrollingCaptureMode(false);
                overlay.hide();
            }
            overlay.releaseNativeSurface();
        }
    }
}

void overlayCameraPreservesDesktopPixels() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    ScreenshotGeometryMapper mapper;
    for (const QSize size : {QSize(2240, 1440), QSize(2560, 1600), QSize(2560, 1440),
                             QSize(3840, 2160), QSize(321, 181)}) {
        for (const qreal dpr : {1.5, 1.25, 1.75, 2.0, 2.25}) {
            CapturedDisplayModel display;
            display.physicalRect = QRect(QPoint(-2560, -1600), size);
            display.canvasRect = QRect(QPoint(317, 211), size);
            display.logicalRect = QRect(QPoint(-2560, -1600), QSize(qRound(size.width() / dpr),
                                                                    qRound(size.height() / dpr)));
            display.logicalToPhysicalScale = dpr;
            const auto viewport = ScreenshotGeometryMapper::displayViewportGeometry(display);
            const qreal zoom = viewport.canvasToLogicalScale;
            const QTransform transform(
                zoom, 0, 0, zoom,
                viewport.logicalRect.width() / 2.0 - viewport.canvasCenter.x() * zoom,
                viewport.logicalRect.height() / 2.0 - viewport.canvasCenter.y() * zoom);
            const QPointF local = transform.map(QPointF(display.canvasRect.topLeft()));
            require(std::hypot(local.x(), local.y()) < 1e-9 && std::abs(zoom * dpr - 1.0) < 1e-12,
                    "overlay camera must anchor native pixels at the origin with exact DPI scale");
            const QPointF sample = QPointF(display.canvasRect.topLeft()) + QPointF(123, 87);
            const QPointF logical = mapper.logicalPositionForCanvasPoint(display, sample) -
                                    QPointF(display.logicalRect.topLeft());
            require(QLineF(logical, transform.map(sample)).length() < 1e-9,
                    "selection mapping and image camera must use the same DPI transform");
            display.active = true;
            ScreenshotDisplaySession displays;
            displays.appendDisplay(display);
            require(mapper.physicalPositionForLogicalPoint(
                        displays, logical + QPointF(display.logicalRect.topLeft())) ==
                        display.physicalRect.topLeft() + QPoint(123, 87),
                    "logical pointer mapping must select the original physical pixel");
            QImage source(size, QImage::Format_RGB32);
            for (int y = 0; y < size.height(); ++y) {
                auto* row = reinterpret_cast<QRgb*>(source.scanLine(y));
                for (int x = 0; x < size.width(); ++x) {
                    row[x] = qRgb(x % 256, y % 256, (x + y) % 256);
                }
            }
            renderer.setImage(source, QRectF(display.canvasRect));
            QImage output(size, QImage::Format_RGB32);
            output.setDevicePixelRatio(dpr);
            output.fill(Qt::black);
            QPainter painter(&output);
            // Include the fractional final logical cell in the paint damage.
            const QRect damage(0, 0, qCeil(size.width() / dpr), qCeil(size.height() / dpr));
            renderer.renderBeforeCanvas(painter, {QRect(QPoint(), viewport.logicalRect.size()),
                                                  QRegion(damage), transform, dpr});
            painter.end();
            output.setDevicePixelRatio(1);
            require(output == source,
                    "overlay rendering must preserve every desktop pixel at fractional DPI");
        }
    }
}

QImage renderPinnedResult(const QImage& source, const QTransform& canvasToView,
                          qreal devicePixelRatio, bool ocrFiltered = false) {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    const QRectF canvasRect(QPointF(), QSizeF(source.size()));
    renderer.setImage(source, canvasRect);
    renderer.setPinnedResultSurface(canvasRect);
    if (ocrFiltered) {
        QImage background(source.size(), source.format());
        background.fill(Qt::black);
        renderer.setImage(background, canvasRect);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = source.rect();
        renderer.setOcrPresentation(presentation,
                                    ScreenshotCanvasRenderer::OcrPresentationMode::BackgroundOnly);
        renderer.setOcrFilteredImage(source, canvasRect);
    }

    const QRectF targetRect = canvasToView.mapRect(canvasRect);
    const QSize deviceSize(qCeil(targetRect.width() * devicePixelRatio),
                           qCeil(targetRect.height() * devicePixelRatio));
    QImage output(deviceSize, QImage::Format_RGBA8888);
    output.setDevicePixelRatio(devicePixelRatio);
    output.fill(Qt::transparent);
    QPainter painter(&output);
    const QRect logicalViewport(QPoint(),
                                QSize(qCeil(targetRect.width()), qCeil(targetRect.height())));
    painter.setRenderHint(QPainter::Antialiasing, true);
    const SnowCanvasRenderContext context{
        logicalViewport,
        QRegion(logicalViewport),
        canvasToView,
        devicePixelRatio,
    };
    renderer.renderBeforeCanvas(painter, context);
    painter.end();
    return output;
}

QImage checkerboardFixture(const QSize& size) {
    QImage checker(size, QImage::Format_RGBA8888);
    for (int y = 0; y < checker.height(); ++y) {
        for (int x = 0; x < checker.width(); ++x) {
            checker.setPixelColor(x, y, (x + y) % 2 == 0 ? QColor(Qt::white) : QColor(Qt::black));
        }
    }
    return checker;
}

void pinnedResultDownscaleUsesLinearFiltering() {
    const QImage checker = checkerboardFixture(QSize(16, 16));

    const QImage downscaled = renderPinnedResult(checker, QTransform::fromScale(0.5, 0.5), 1.0);
    require(downscaled.size() == QSize(8, 8),
            "the shrunken pinned result should render at half size");
    for (int y = 0; y < downscaled.height(); ++y) {
        for (int x = 0; x < downscaled.width(); ++x) {
            const int lightness = downscaled.pixelColor(x, y).lightness();
            require(lightness >= 112 && lightness <= 143,
                    "a 2:1 shrink should average the checkerboard instead of dropping pixels");
        }
    }

    const QImage exact = renderPinnedResult(checker, QTransform(), 1.0);
    require(exact == checker,
            "a full-size pinned result should stay pixel-exact without filtering");

    const QImage fractionalDpi = renderPinnedResult(checker, QTransform::fromScale(0.8, 0.8), 1.25);
    require(fractionalDpi == checker,
            "a full-size pinned result at fractional DPI maps 1:1 in device pixels and should "
            "stay pixel-exact");
}

void originalEraserSourceExcludesPresentationOverlays() {
    using Renderer = ScreenshotCanvasRenderer;
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    Renderer renderer(canvas);
    QImage original(64, 64, QImage::Format_ARGB32_Premultiplied);
    original.fill(QColor(30, 90, 160));
    QImage filtered(original.size(), original.format());
    filtered.fill(QColor(180, 210, 40));
    const QRectF bounds(original.rect());
    renderer.setImage(original, bounds);
    const auto sourceRevision = renderer.originalBackgroundRevision();
    const auto presentationRevision = renderer.contentRevision();
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = original.rect();
    renderer.setOcrPresentation(presentation, Renderer::OcrPresentationMode::BackgroundOnly);
    renderer.setOcrFilteredImage(filtered, bounds);
    require(renderer.originalBackgroundRevision() == sourceRevision &&
                renderer.contentRevision() != presentationRevision,
            "OCR previews must invalidate composite pixels while preserving pristine source tiles");
    renderer.setOcrVisible(false);
    renderer.setOcrVisible(true);
    require(renderer.originalBackgroundRevision() == sourceRevision,
            "OCR visibility must preserve original source identity");
    const SnowCanvasRenderContext context{original.rect(), QRegion(original.rect()), QTransform(),
                                          1.0};
    const auto paint = [&](bool pristine) {
        QImage output(original.size(), original.format());
        output.fill(Qt::transparent);
        QPainter painter(&output);
        if (pristine) {
            renderer.renderOriginalBackground(painter, context);
        } else {
            renderer.renderBeforeCanvas(painter, context);
        }
        painter.end();
        return output;
    };
    require(paint(false).pixel(32, 32) == filtered.pixel(32, 32),
            "ordinary background must retain OCR replacement presentation");
    require(paint(true) == original,
            "eraser source must use original image pixels while OCR preview is visible");
    renderer.setRenderMode(Renderer::RenderMode::ScrollingCapture);
    renderer.setScrollingResultPreview(original, bounds, {Qt::Horizontal, {0.5}});
    require(paint(false) != original,
            "ordinary scrolling presentation must include its crop guide");
    require(paint(true) == original, "eraser source must exclude scrolling crop guides");
    const auto scrollingRevision = renderer.originalBackgroundRevision();
    renderer.setScrollingResultPreview(original, bounds, {Qt::Vertical, {0.25, 0.75}});
    require(renderer.originalBackgroundRevision() == scrollingRevision && paint(true) == original,
            "crop-guide changes must preserve pristine scrolling image tiles");
    renderer.setScrollingResultPreview(filtered, bounds, {Qt::Vertical, {0.25, 0.75}});
    require(renderer.originalBackgroundRevision() != scrollingRevision && paint(true) == filtered,
            "replacing the source image must invalidate pristine image tiles");
}

void magnifierSourcesTrackOriginalImageLayersAndCaptureModes() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    QImage original(160, 120, QImage::Format_ARGB32_Premultiplied);
    original.fill(QColor(30, 90, 160));
    const QRectF bounds(0, 0, 160, 120);
    renderer.setImage(original, bounds);
    renderer.setImageViewportPhysicalSize(original.size());
    auto sources = renderer.baseImageSources();
    require(sources.size() == 1 && sources[0].image.cacheKey() == original.cacheKey() &&
                sources[0].canvasRect == bounds,
            "magnifier sources must share original pixels independently of physical placement");
    QImage replacement(original.size(), original.format());
    replacement.fill(Qt::red);
    renderer.setOcrFilteredImage(replacement, bounds);
    renderer.setMaskVisible(true);
    renderer.setGuideLines({30, 30}, Qt::red, Qt::red);
    require(renderer.baseImageSources()[0].image.cacheKey() == original.cacheKey(),
            "OCR previews, selection masks and guides must not become magnifier source pixels");
    QImage cursor(10, 10, original.format());
    cursor.fill(Qt::yellow);
    const QRectF coverage(20, 20, 30, 40);
    renderer.setImageSource(ScreenshotImageSource::fromLayers(
        {{original, bounds, coverage},
         {cursor, QRectF(25, 25, 10, 10), QRectF(25, 25, 10, 10), false}}));
    sources = renderer.baseImageSources();
    require(sources.size() == 2 && sources[0].coverage == coverage && sources[0].smartEraseSource &&
                sources[1].image.cacheKey() == cursor.cacheKey() && !sources[1].smartEraseSource,
            "sampling sources retain coverage, cursor paint order and donor eligibility");
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    require(renderer.baseImageSources().isEmpty(),
            "scrolling mode must not sample the previous screenshot without a preview");
    renderer.setScrollingResultPreview(replacement, bounds, {Qt::Horizontal, {0.5}});
    require(renderer.baseImageSources().size() == 1 &&
                renderer.baseImageSources()[0].image.cacheKey() == replacement.cacheKey(),
            "scrolling magnifiers must sample the live preview excluding crop guides");
    renderer.setScrollingResultPreview(replacement, bounds, {Qt::Vertical, {0.5}});
    require(renderer.baseImageSources()[0].image.cacheKey() == replacement.cacheKey(),
            "changing a scrolling crop guide must keep original magnifier pixels shared");
    renderer.clearScrollingResultPreview();
    require(renderer.baseImageSources().isEmpty(), "cleared scrolling preview must remove sources");
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::PinnedResult);
    renderer.setImage(original, bounds);
    renderer.setPinnedViewportRect({10, 10, 140, 100});
    require(renderer.baseImageSources()[0].canvasRect == bounds,
            "pinned display clipping must not trim original magnifier source coordinates");
    renderer.reset();
    require(renderer.baseImageSources().isEmpty(), "capture reset must release magnifier sources");
}

void magnifiersSampleEveryCapturedDisplayWithoutChangingLocalBackgrounds() {
    for (const int sourceDensity : {1, 2}) {
        NoopOverlayEventSink sink;
        SnowCanvasRuntime runtime;
        auto* leftCanvas = new SnowCanvasWidget(runtime);
        auto* rightCanvas = new SnowCanvasWidget(runtime);
        ScreenshotOverlayWindow left(sink, leftCanvas);
        ScreenshotOverlayWindow right(sink, rightCanvas);
        CapturedDisplayModel leftDisplay;
        leftDisplay.active = true;
        leftDisplay.canvasRect = QRect(-200, 0, 200, 140);
        leftDisplay.logicalRect = QRect(0, 0, 200, 140);
        leftDisplay.image =
            QImage(QSize(200, 140) * sourceDensity, QImage::Format_ARGB32_Premultiplied);
        leftDisplay.image.fill(Qt::green);
        leftDisplay.cursorPixelRect =
            QRect(25 * sourceDensity, 55 * sourceDensity, 10 * sourceDensity, 10 * sourceDensity);
        leftDisplay.cursorPatch =
            QImage(leftDisplay.cursorPixelRect.size(), leftDisplay.image.format());
        leftDisplay.cursorPatch.fill(Qt::yellow);
        CapturedDisplayModel rightDisplay;
        rightDisplay.active = true;
        rightDisplay.canvasRect = QRect(0, 0, 200, 140);
        rightDisplay.logicalRect = QRect(200, 0, 200, 140);
        rightDisplay.image = QImage(200, 140, leftDisplay.image.format());
        rightDisplay.image.fill(Qt::blue);
        ScreenshotDisplaySession displays;
        displays.appendDisplay(leftDisplay, &left);
        displays.appendDisplay(rightDisplay, &right);
        ScreenshotOverlayCanvasPresenter presenter(
            [](ScreenshotOverlayWindow* overlay) { return overlay; });
        require(!displays.hasImageSources(),
                "exercise a fresh capture rather than restored history");
        presenter.applyDisplayModels(displays);
        left.show();
        right.show();
        QApplication::processEvents();
        auto* leftRenderer = static_cast<ScreenshotCanvasRenderer*>(leftCanvas->customRenderer());
        auto* rightRenderer = static_cast<ScreenshotCanvasRenderer*>(rightCanvas->customRenderer());
        require(leftRenderer->imageSourceSnapshot().isMaterialized() &&
                    rightRenderer->imageSourceSnapshot().isMaterialized() &&
                    leftRenderer->imageSourceSnapshot().materializedImage.cacheKey() ==
                        leftDisplay.image.cacheKey() &&
                    rightRenderer->imageSourceSnapshot().materializedImage.cacheKey() ==
                        rightDisplay.image.cacheKey() &&
                    leftRenderer->baseImageSources().size() == 2 &&
                    rightRenderer->baseImageSources().size() == 2,
                "every overlay must share capture sampling sources while retaining its local "
                "background");
        leftCanvas->setInteractionEnabled(true);
        require(leftCanvas->setCanvasTool(SnowCanvasTool::Magnifier),
                "activate cross-display magnifier");
        const auto drag = [&](QPointF start, QPointF end) {
            using namespace canvas_quick_selection_test;
            require(
                mouse(*leftCanvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton),
                "start magnifier drag");
            mouse(*leftCanvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
            require(
                mouse(*leftCanvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton),
                "finish magnifier drag");
        };
        drag({20, 50}, {40, 70});
        drag({30, 60}, {30, 60});
        drag({30, 104}, {260, 104});
        require(leftCanvas->resetEditingStatePreservingTool(),
                "clear cross-display lens selection");
        leftCanvas->setInteractionEnabled(false);
        rightCanvas->setInteractionEnabled(false);
        for (const double dpr : {1.0, 1.25, 2.0}) {
            const auto image = renderCanvas(*rightCanvas, dpr);
            require(image.pixelColor(qFloor(60 * dpr), qFloor(60 * dpr)) == QColor(Qt::green) &&
                        image.pixelColor(qFloor(150 * dpr), qFloor(100 * dpr)) == QColor(Qt::blue),
                    "a lens on the other display must sample original pixels without changing its "
                    "background");
        }
        displays.cursorVisible = true;
        presenter.applyDisplayModels(displays);
        require(renderCanvas(*rightCanvas).pixelColor(60, 60) == QColor(Qt::yellow),
                "captured cursor layers must be available to a lens on another display");
        displays.cursorVisible = false;
        const ScreenshotImageSource sampling = screenshotDisplaySessionImageSource(displays);
        right.setScreenshotImageSource(screenshotDisplayImageSource(rightDisplay, false),
                                       screenshotCursorCanvasRect(leftDisplay), sampling);
        QApplication::processEvents();
        require(
            renderCanvas(*rightCanvas).pixelColor(60, 60) == QColor(Qt::green),
            "remote cursor damage must invalidate magnifier sampling and repaint its destination");
        right.resetScreenshotRendering();
        require(rightRenderer->baseImageSources().isEmpty(),
                "reset releases shared capture sampling sources");
    }
}

void materializedMagnifierBypassesPhysicalViewportPlacement() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(160, 120);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(80, 60, 1), "configure screenshot magnifier camera");
    ScreenshotCanvasRenderer renderer(canvas);
    QImage original(160, 120, QImage::Format_ARGB32_Premultiplied);
    original.fill(Qt::blue);
    {
        QPainter painter(&original);
        painter.fillRect(QRect(20, 20, 20, 20), Qt::green);
    }
    renderer.setImage(original, QRectF(0, 0, 160, 120));
    renderer.setImageViewportPhysicalSize(original.size());
    canvas.setCustomRenderer(&renderer);
    require(canvas.setCanvasTool(SnowCanvasTool::Magnifier), "activate screenshot magnifier");
    for (const auto& [type, point, button, buttons] :
         {std::tuple{QEvent::MouseButtonPress, QPointF(20, 20), Qt::LeftButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseMove, QPointF(40, 40), Qt::NoButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseButtonRelease, QPointF(40, 40), Qt::LeftButton,
                     Qt::MouseButtons(Qt::NoButton)}}) {
        QMouseEvent event(type, point, point, point, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &event);
    }
    for (const double dpr : {1.0, 1.25, 2.0}) {
        const QImage output = renderCanvas(canvas, dpr);
        require(output.pixelColor(qFloor(15 * dpr), qFloor(15 * dpr)) == QColor(Qt::green),
                "materialized magnifiers must enlarge source pixels at every display DPR");
    }
    canvas.setCustomRenderer(nullptr);
}

void originalImageDamageRepaintsDistantMagnifiers() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(200, 140);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(100, 70, 1), "configure distant magnifier camera");
    ScreenshotCanvasRenderer renderer(canvas);
    QImage original(200, 140, QImage::Format_ARGB32_Premultiplied);
    original.fill(Qt::blue);
    renderer.setImage(original, QRectF(0, 0, 200, 140));
    canvas.setCustomRenderer(&renderer);
    require(canvas.setCanvasTool(SnowCanvasTool::Magnifier), "activate distant magnifier");
    const auto drag = [&](const QPointF& start, const QPointF& end) {
        for (const auto& [type, point, button, buttons] :
             {std::tuple{QEvent::MouseButtonPress, start, Qt::LeftButton,
                         Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseMove, end, Qt::NoButton, Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseButtonRelease, end, Qt::LeftButton,
                         Qt::MouseButtons(Qt::NoButton)}}) {
            QMouseEvent event(type, point, point, point, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(&canvas, &event);
        }
    };
    drag({20, 20}, {40, 40});
    drag({30, 30}, {30, 30});
    drag({30, 74}, {130, 74});
    QApplication::processEvents();
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    QImage changed = original.copy();
    {
        QPainter painter(&changed);
        painter.fillRect(QRect(20, 20, 20, 20), Qt::green);
    }
    renderer.setImageSource(ScreenshotImageSource::fromImage(changed, QRectF(0, 0, 200, 140)),
                            QRectF(20, 20, 20, 20));
    QApplication::processEvents();
    require(observer.region().contains(QPoint(130, 30)),
            "source-image damage must repaint distant magnifier destinations");
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    const QImage scrollingOriginal = original.copy(0, 0, 60, 60);
    const QImage scrollingChanged = changed.copy(0, 0, 60, 60);
    renderer.setScrollingResultPreview(scrollingOriginal, QRectF(0, 0, 60, 60));
    QApplication::processEvents();
    observer.begin();
    renderer.setScrollingResultPreview(scrollingChanged, QRectF(0, 0, 60, 60));
    QApplication::processEvents();
    require(observer.region().contains(QPoint(130, 30)),
            "scrolling preview replacements must repaint lenses outside preview damage");
    renderer.setScrollingResultPreview(scrollingOriginal, QRectF(0, 0, 60, 60));
    require(canvas.setCanvasFilterStyle({SnowCanvasFilterType::Mosaic, 0.65, 1, 30},
                                        SnowCanvasFilterStylePropertyType |
                                            SnowCanvasFilterStylePropertyStrength |
                                            SnowCanvasFilterStylePropertyOpacity) &&
                canvas.setCanvasTool(SnowCanvasTool::RectangleFilter),
            "configure a filter following the distant lens");
    drag({110, 10}, {150, 50});
    require(canvas.resetEditingStatePreservingTool(), "clear filter fixture selection");
    canvas.setInteractionEnabled(false);
    require(renderCanvas(canvas).pixelColor(130, 30) == QColor(Qt::blue),
            "the filter must initially replay the original blue magnifier pixels");
    renderer.setScrollingResultPreview(scrollingChanged, QRectF(0, 0, 60, 60));
    QApplication::processEvents();
    require(renderCanvas(canvas).pixelColor(130, 30) == QColor(Qt::green),
            "scrolling source changes must invalidate magnifier pixels in later filter caches");
    canvas.removeEventFilter(&observer);
    canvas.setCustomRenderer(nullptr);
}

void mixedVisibleAndOffscreenOriginalDamageRepaintsMagnifiers() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(200, 140);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(100, 70, 1), "configure offscreen original damage camera");
    ScreenshotCanvasRenderer renderer(canvas);
    QImage localImage(200, 140, QImage::Format_ARGB32_Premultiplied);
    localImage.fill(Qt::blue);
    QImage samplingImage(300, 140, QImage::Format_ARGB32_Premultiplied);
    samplingImage.fill(Qt::blue);
    renderer.setImageSource(
        ScreenshotImageSource::fromImage(localImage, QRectF(0, 0, 200, 140)), {},
        ScreenshotImageSource::fromImage(samplingImage, QRectF(0, 0, 300, 140)));
    canvas.setCustomRenderer(&renderer);
    require(canvas.setCanvasTool(SnowCanvasTool::Magnifier), "activate offscreen source lens");
    auto style = canvas.canvasStyleToolbarState().magnifierStyle;
    style.factor = 2;
    style.strokeWidth = 0;
    style.cornerRadii = {};
    style.connectionType = SnowCanvasMagnifierConnectionType::None;
    style.sourceOutline = false;
    require(canvas.applyStyleEdit(SnowCanvasMagnifierEdit{
                style, SnowCanvasMagnifierStyleAllProperties, SnowCanvasStyleEditTarget::Creation}),
            "configure offscreen source lens");
    const auto drag = [&](const QPointF& start, const QPointF& end) {
        for (const auto& [type, point, button, buttons] :
             {std::tuple{QEvent::MouseButtonPress, start, Qt::LeftButton,
                         Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseMove, end, Qt::NoButton, Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseButtonRelease, end, Qt::LeftButton,
                         Qt::MouseButtons(Qt::NoButton)}}) {
            QMouseEvent event(type, point, point, point, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(&canvas, &event);
        }
    };
    drag({220, 20}, {240, 40});
    drag({230, 30}, {230, 30});
    drag({230, 74}, {130, 74});
    require(canvas.resetEditingState(), "finish offscreen source lens fixture");
    canvas.setInteractionEnabled(false);
    const QImage before = renderCanvas(canvas);
    require(before.pixelColor(130, 30) == QColor(Qt::blue),
            "the visible lens must sample the offscreen blue original");
    QApplication::processEvents();
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    {
        QPainter localPainter(&localImage);
        localPainter.fillRect(QRect(20, 20, 20, 20), Qt::green);
        QPainter samplingPainter(&samplingImage);
        samplingPainter.fillRect(QRect(220, 20, 20, 20), Qt::green);
    }
    renderer.setImageSource(
        ScreenshotImageSource::fromImage(localImage, QRectF(0, 0, 200, 140)),
        QRectF(20, 20, 220, 20),
        ScreenshotImageSource::fromImage(samplingImage, QRectF(0, 0, 300, 140)));
    QApplication::processEvents();
    const QRegion painted = observer.region();
    const QImage after = renderCanvas(canvas);
    require(after.pixelColor(130, 30) == QColor(Qt::green),
            "the changed offscreen original must appear in the visible lens");
    for (int y = 0; y < before.height(); ++y) {
        for (int x = 0; x < before.width(); ++x) {
            if (before.pixel(x, y) != after.pixel(x, y))
                require(painted.contains(QPoint(x, y)),
                        "mixed original damage must repaint every changed visible pixel");
        }
    }
    canvas.removeEventFilter(&observer);
    canvas.setCustomRenderer(nullptr);
}

void pinnedFiltersUseTheSourceResolution() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(160, 120);
    canvas.setClearBackgroundEnabled(false);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(40, 30, 2), "configure Retina pinned viewport");
    ScreenshotCanvasRenderer renderer(canvas);
    const QRectF bounds(0, 0, 80, 60);
    renderer.setImage(checkerboardFixture({160, 120}), bounds);
    require(!renderer.filterRenderReference().has_value(),
            "standard screenshots keep viewport-resolution filters");
    renderer.setPinnedResultSurface(bounds);
    const auto reference = renderer.filterRenderReference();
    require(reference && reference->canvasRect == bounds && reference->pixelsPerCanvasUnit == 2,
            "pinned filters must use the original source density");
    canvas.setCustomRenderer(&renderer);
    require(runtime.setQuickSelectionDisabledTools({SnowCanvasTool::RectangleFilter}),
            "disable pinned fixture quick selection");
    require(canvas.setCanvasFilterStyle({SnowCanvasFilterType::Mosaic, 0.65, 1, 30},
                                        SnowCanvasFilterStylePropertyType |
                                            SnowCanvasFilterStylePropertyStrength |
                                            SnowCanvasFilterStylePropertyOpacity),
            "configure pinned mosaic");
    require(canvas.setCanvasTool(SnowCanvasTool::RectangleFilter), "activate pinned mosaic");
    for (const auto& [type, point, button, buttons] :
         {std::tuple{QEvent::MouseButtonPress, QPointF(20, 20), Qt::LeftButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseMove, QPointF(140, 100), Qt::NoButton,
                     Qt::MouseButtons(Qt::LeftButton)},
          std::tuple{QEvent::MouseButtonRelease, QPointF(140, 100), Qt::LeftButton,
                     Qt::MouseButtons(Qt::NoButton)}}) {
        QMouseEvent event(type, point, point, point, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &event);
    }
    require(canvas.resetEditingStatePreservingTool(), "clear pinned filter selection");
    canvas.setInteractionEnabled(false);
    const QImage baseline = renderCanvas(canvas);
    for (const auto [scale, dpr] :
         {std::pair{0.5, 1.0}, {0.75, 1.25}, {1.0, 1.0}, {1.0, 2.0}, {1.5, 1.0}, {2.0, 1.0}}) {
        canvas.resize(qRound(160 * scale), qRound(120 * scale));
        require(canvas.setViewportCamera(40, 30, 2 * scale), "scale pinned window");
        const QImage scaled = renderCanvas(canvas, dpr);
        const QImage expected =
            renderPinnedResult(baseline, QTransform::fromScale(scale, scale), dpr);
        require(scaled.size() == expected.size(),
                "scaled pins must keep the physical viewport size");
        // QWidget::render clips the fractional device-pixel fringe differently from a direct
        // renderer call. Compare every fully covered pixel on the shared physical grid.
        const QRect completePixels(
            QPoint(), QSize(qFloor(canvas.width() * dpr), qFloor(canvas.height() * dpr)));
        const bool matches = scaled.copy(completePixels) == expected.copy(completePixels);
        if (!matches)
            std::cerr << "Pinned interior mismatch: scale=" << scale << ", dpr=" << dpr << '\n';
        require(matches,
                "pinned mosaic must resample its source-resolution result like an ordinary pin "
                "without rerendering the filter at the viewport resolution");
    }
    const auto revision = renderer.contentRevision();
    ScreenshotResultStyle style;
    style.cornerRadius = 8;
    renderer.setImage(ScreenshotResultCompositor::compose(checkerboardFixture({160, 120}), style),
                      bounds);
    require(renderer.contentRevision() != revision,
            "pinned appearance changes must invalidate reference filter output");
    require(renderCanvas(canvas).pixelColor(0, 0).alpha() == 0,
            "reference output must refresh pinned transparency after an appearance change");
    canvas.setCustomRenderer(nullptr);
}

void pinnedRegionKeepsCaptureAndAnnotationMasksSeparate() {
    for (const auto type :
         {ScreenshotSelectionBorderType::Border, ScreenshotSelectionBorderType::Shadow}) {
        for (const bool curved : {false, true}) {
            for (const qreal dpr : {1.0, 1.25, 2.0}) {
                SnowCanvasRuntime runtime;
                SnowCanvasWidget canvas(runtime);
                canvas.resize(128, 88);
                canvas.setClearBackgroundEnabled(false);
                const QRect content(100, -70, 120, 80);
                require(canvas.setViewportCamera(content.center().x() + 0.5,
                                                 content.center().y() + 0.5, 1),
                        "position the document pin away from the canvas origin");
                ScreenshotCanvasRenderer renderer(canvas);
                canvas.setCustomRenderer(&renderer);
                QImage background(content.size(), QImage::Format_ARGB32_Premultiplied);
                background.fill(Qt::blue);
                ScreenshotResultStyle style;
                style.borderType = type;
                style.borderWidth = 4;
                style.shadowWidth = 4;
                style.borderColor = Qt::white;
                if (curved) {
                    QPainterPath ring;
                    ring.addEllipse(QRectF(0, 0, 120, 80));
                    QPainterPath hole;
                    hole.addEllipse(QRectF(40, 20, 40, 40));
                    style.region = ScreenshotRegionGeometry::fromPath(ring.subtracted(hole),
                                                                      ScreenshotRegionType::Curve);
                } else {
                    style.region = QRegion(0, 0, 40, 80) + QRect(80, 0, 40, 80);
                }
                ScreenshotSelectionParams params;
                params.selection = content;
                params.region = style.region->translated(content.topLeft());
                params.borderType = type;
                params.borderWidth = style.borderWidth;
                params.shadowWidth = style.shadowWidth;
                style = params.resultStyle();
                const auto surface = content.adjusted(-4, -4, 4, 4);
                renderer.setImage(ScreenshotResultCompositor::compose(background, style), surface);
                renderer.setPinnedResultSurface(surface);
                const auto reference = renderCanvas(canvas, dpr);
                require(
                    !runtime
                         .applyAnnotationTransaction(
                             R"({"version":1,"operations":[{"type":"rectangle","bounds":[80,-35,160,10],"style":{"fill":[230,30,70,128],"stroke":[0,0,0,0]}}]})")
                         .isEmpty(),
                    "create a translucent annotation across the selection gap and margins");
                canvas.setInteractionEnabled(false);
                const auto actual = renderCanvas(canvas, dpr);
                const auto pixel = [&](const QImage& image, const QPointF& local) {
                    const auto point =
                        canvas.canvasToViewTransform().map(content.topLeft() + local);
                    return image.pixelColor(qFloor(point.x() * dpr), qFloor(point.y() * dpr));
                };
                const auto annotation = pixel(actual, {60, 40});
                require(annotation.alpha() == 128 && qAbs(annotation.red() - 230) <= 1 &&
                            qAbs(annotation.green() - 30) <= 1 && qAbs(annotation.blue() - 70) <= 1,
                        "document pin must retain translucent annotations inside capture gaps");
                require(pixel(actual, {60, 28}).alpha() == 0,
                        "document pin must preserve transparent gaps in the composed bitmap");
                require(pixel(actual, {20, 50}) == QColor(Qt::blue),
                        "offset document pins must retain selected capture pixels");
                require(pixel(actual, {-2, 40}) != pixel(reference, {-2, 40}),
                        "editable annotations can cover the composed border or shadow");
                require(renderer.selectionBorderCacheBytes() == 0 &&
                            renderer.selectionRegionHoverCacheBytes() == 0,
                        "painting a composed pin must not allocate selection effect caches");
                canvas.setCustomRenderer(nullptr);
            }
        }
    }
}

void customFillRulesAgreeAcrossOverlayAndPin() {
    for (const auto rule : {Qt::OddEvenFill, Qt::WindingFill}) {
        for (const bool hole : {false, true}) {
            QPainterPath path;
            path.addEllipse(QRectF(20, 20, 160, 120));
            QPainterPath inner;
            inner.addEllipse(QRectF(60, 50, 80, 60));
            path.addPath(hole ? inner.toReversed() : inner);
            // A third contour also exercises the large-path raster cache.
            path.addEllipse(QRectF(30, 70, 8, 8));
            path.setFillRule(rule);
            const auto region =
                ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
            for (const qreal dpr : {1.0, 1.25, 2.0}) {
                SnowCanvasRuntime canvasRuntime;
                SnowCanvasWidget canvas{canvasRuntime};
                canvas.resize(200, 160);
                canvas.setClearBackgroundEnabled(false);
                require(canvas.setViewportCamera(100, 80, 1), "fill rule fixture camera");
                ScreenshotCanvasRenderer renderer(canvas);
                canvas.setCustomRenderer(&renderer);
                QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
                background.fill(Qt::blue);
                renderer.setImage(background, background.rect());
                renderer.setMaskVisible(true);
                renderer.setMaskColor(QColor(0, 0, 0, 128));
                ScreenshotSelectionVisualState state;
                state.present = true;
                state.bounds = path.boundingRect();
                state.region = region;
                state.borderVisible = false;
                state.handlesVisible = false;
                renderer.applySelectionState(state);
                const auto direct = renderCanvas(canvas, dpr);
                state.confirmedRegion = region;
                renderer.applySelectionState(state);
                const auto cached = renderCanvas(canvas, dpr);
                require(direct == cached,
                        "cached and direct exterior masks must preserve the same fill rule");
                const QPoint center(qRound(100 * dpr), qRound(80 * dpr));
                const bool selected = path.contains(QPointF(100, 80));
                require(direct.pixelColor(center) ==
                            (selected ? QColor(Qt::blue) : QColor(0, 0, 127)),
                        "overlay must dim only pixels excluded by the original fill rule");
                for (const auto type : {ScreenshotSelectionBorderType::Shadow,
                                        ScreenshotSelectionBorderType::Border}) {
                    ScreenshotResultStyle style;
                    style.region = region;
                    style.borderType = type;
                    renderer.setImage(ScreenshotResultCompositor::compose(background, style),
                                      background.rect());
                    renderer.setPinnedResultSurface(background.rect());
                    const auto pinned = renderCanvas(canvas, dpr);
                    require(pinned.pixelColor(center).alpha() == (selected ? 255 : 0),
                            "pin capture masking must retain winding interiors and true holes");
                }
                canvas.setCustomRenderer(nullptr);
            }
        }
    }
}

void pinnedResultUpscaleUsesLinearFiltering() {
    const QImage checker = checkerboardFixture(QSize(16, 16));
    for (const bool ocrFiltered : {false, true}) {
        for (const qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
            for (const qreal scale : {1.5, 2.0}) {
                const QImage upscaled = renderPinnedResult(
                    checker, QTransform::fromScale(scale / dpr, scale / dpr), dpr, ocrFiltered);
                require(upscaled.size() == QSize(qRound(16 * scale), qRound(16 * scale)),
                        "the enlarged pin should render at its physical viewport size");
                for (int y = 1; y < upscaled.height() - 1; ++y) {
                    for (int x = 1; x < upscaled.width() - 1; ++x) {
                        const qreal sourceX = (x + 0.5) / scale - 0.5;
                        const qreal sourceY = (y + 0.5) / scale - 0.5;
                        const int left = qFloor(sourceX);
                        const int top = qFloor(sourceY);
                        const qreal weightX = sourceX - left;
                        const qreal weightY = sourceY - top;
                        const qreal oppositeWeight = weightX + weightY - 2 * weightX * weightY;
                        const int expected = qRound(
                            255 * ((left + top) % 2 == 0 ? 1 - oppositeWeight : oppositeWeight));
                        const QColor pixel = upscaled.pixelColor(x, y);
                        require(qAbs(pixel.red() - expected) <= 3 && pixel.red() == pixel.green() &&
                                    pixel.red() == pixel.blue() && pixel.alpha() == 255,
                                "enlarged pins and OCR backgrounds must blend neighboring pixels "
                                "with bilinear filtering at every display DPI");
                    }
                }
            }
        }
    }
}

void pinnedCheckerboardStaysBehindTransparentPixels() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    QImage source(24, 24, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(42, 84, 126));
    {
        QPainter painter(&source);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(6, 6, 12, 6), Qt::transparent);
    }
    const QRectF surface(source.rect());
    renderer.setImage(source, surface);
    renderer.setPinnedResultSurface(surface);
    const SnowCanvasRenderContext context{source.rect(), QRegion(source.rect()), QTransform(), 1.0};
    const auto paint = [&]() {
        QImage output(source.size(), QImage::Format_ARGB32_Premultiplied);
        output.fill(Qt::transparent);
        QPainter painter(&output);
        renderer.renderBeforeCanvas(painter, context);
        renderer.renderAfterCanvas(painter, context);
        return output;
    };

    renderer.setPinnedCheckerboardEnabled(true);
    auto& themeManager = adqt::theme::ThemeManager::instance();
    const auto originalScheme = themeManager.config().scheme;
    QColor lightCell;
    for (const auto scheme : {adqt::theme::ThemeScheme::Light, adqt::theme::ThemeScheme::Dark}) {
        themeManager.setColorScheme(scheme);
        const QImage checker = paint();
        const QImage tile = adqt::widgets::themedCheckerboardTile(&canvas);
        require(tile.size() == QSize(12, 12) && checker.pixelColor(8, 8) == tile.pixelColor(8, 8) &&
                    checker.pixelColor(14, 8) == tile.pixelColor(2, 8) &&
                    checker.pixelColor(8, 8) != checker.pixelColor(14, 8),
                "pinned transparent pixels must reveal the theme checkerboard");
        require(checker.pixelColor(2, 8) == QColor(42, 84, 126),
                "the checkerboard must remain behind opaque screenshot pixels");
        if (scheme == adqt::theme::ThemeScheme::Light)
            lightCell = checker.pixelColor(8, 8);
        else
            require(checker.pixelColor(8, 8).lightness() < lightCell.lightness(),
                    "dark pins must use a darker checkerboard");
    }
    themeManager.setColorScheme(originalScheme);

    renderer.setPinnedCheckerboardEnabled(false);
    require(paint().pixelColor(8, 8).alpha() == 0,
            "disabling the checkerboard must leave source transparency intact");
}

QImage renderMaterializedImage(const QImage& source, const QSize& targetSize,
                               const QRegion& exposedRegion, const QColor& background,
                               bool smooth = false) {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setImage(source, QRectF(QPointF(), QSizeF(targetSize)));

    QImage output(targetSize, QImage::Format_ARGB32_Premultiplied);
    output.fill(background);
    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
    renderer.renderBeforeCanvas(
        painter, SnowCanvasRenderContext{output.rect(), exposedRegion, QTransform(), 1.0});
    painter.end();
    return output;
}

QImage verticalRasterPattern(const QSize& size) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y) {
        const QRgb pixel = qRgb((y * 17 + 3) % 256, (y * 29 + 11) % 256, (y * 47 + 19) % 256);
        std::fill_n(reinterpret_cast<QRgb*>(image.scanLine(y)), image.width(), pixel);
    }
    return image;
}

QImage horizontalRasterPattern(const QSize& size) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < image.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            row[x] = qRgb((x * 13 + 5) % 256, (x * 31 + 7) % 256, (x * 43 + 23) % 256);
        }
    }
    return image;
}

QImage renderWithSafeReferenceTiles(const QImage& source, const QSize& targetSize,
                                    bool smooth = false, qreal devicePixelRatio = 1.0) {
    const QSize deviceSize(qCeil(targetSize.width() * devicePixelRatio),
                           qCeil(targetSize.height() * devicePixelRatio));
    QImage output(deviceSize, QImage::Format_ARGB32_Premultiplied);
    output.setDevicePixelRatio(devicePixelRatio);
    output.fill(Qt::transparent);
    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
    constexpr int kTargetTileSize = 100;
    for (int targetTop = 0; targetTop < targetSize.height(); targetTop += kTargetTileSize) {
        const int targetBottom = qMin(targetTop + kTargetTileSize, targetSize.height());
        for (int targetLeft = 0; targetLeft < targetSize.width(); targetLeft += kTargetTileSize) {
            const int targetRight = qMin(targetLeft + kTargetTileSize, targetSize.width());
            const QRectF targetTile(targetLeft, targetTop, targetRight - targetLeft,
                                    targetBottom - targetTop);
            const QRectF sampledTarget =
                smooth ? targetTile.adjusted(-1.0, -1.0, 1.0, 1.0)
                             .intersected(QRectF(QPointF(), QSizeF(targetSize)))
                       : targetTile;
            const QRectF sourceTile(
                static_cast<qreal>(source.width()) * sampledTarget.left() / targetSize.width(),
                static_cast<qreal>(source.height()) * sampledTarget.top() / targetSize.height(),
                static_cast<qreal>(source.width()) * sampledTarget.width() / targetSize.width(),
                static_cast<qreal>(source.height()) * sampledTarget.height() / targetSize.height());
            const QRect sourceBounds = sourceTile.toAlignedRect().intersected(source.rect());
            const QImage sourceWindow = source.copy(sourceBounds);
            require(!sourceWindow.isNull(), "the safe reference source tile should be available");

            painter.save();
            painter.setClipRect(targetTile);
            painter.drawImage(sampledTarget, sourceWindow,
                              sourceTile.translated(-sourceBounds.topLeft()));
            painter.restore();
        }
    }
    painter.end();
    return output;
}

void smoothLargeImageChunkBoundariesRemainPixelEquivalent() {
    constexpr int kLargeDimension = 70000;
    const QImage source = verticalRasterPattern(QSize(5, kLargeDimension));
    const QSize targetSize(5, 7000);
    const QImage expected = renderWithSafeReferenceTiles(source, targetSize, true);
    const QImage actual = renderMaterializedImage(
        source, targetSize, QRegion(QRect(QPoint(), targetSize)), QColor(1, 2, 3), true);
    require(actual == expected,
            "smooth large-image chunks should preserve sampling across every chunk boundary");
}

void largeRasterSourceExtentsRenderWithoutFixedPointWrap() {
    constexpr int kLargeDimension = 70000;
    constexpr int kScaledDimension = 7000;
    const QColor background(1, 2, 3);

    const QImage tall = verticalRasterPattern(QSize(5, kLargeDimension));
    const QImage expectedTall = renderWithSafeReferenceTiles(tall, QSize(5, kScaledDimension));
    const QImage actualTall = renderMaterializedImage(tall, expectedTall.size(),
                                                      QRegion(expectedTall.rect()), background);
    require(actualTall == expectedTall,
            "a source taller than the raster fixed-point range should downscale without wrapping");

    const QImage wide = horizontalRasterPattern(QSize(kLargeDimension, 5));
    const QImage expectedWide = renderWithSafeReferenceTiles(wide, QSize(kScaledDimension, 5));
    const QImage actualWide = renderMaterializedImage(wide, expectedWide.size(),
                                                      QRegion(expectedWide.rect()), background);
    require(actualWide == expectedWide,
            "a source wider than the raster fixed-point range should downscale without wrapping");
}

void extremeImageDownscaleUsesSafePreprocessing() {
    constexpr int kLargeDimension = 70000;
    const QImage source = verticalRasterPattern(QSize(3, kLargeDimension));
    const QImage expected =
        source.scaled(QSize(3, 2), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    const QImage actual =
        renderMaterializedImage(source, expected.size(), QRegion(expected.rect()), QColor(1, 2, 3));
    require(actual == expected,
            "an extreme source-to-target ratio should be reduced before raster painting");

    const QImage smoothExpected =
        source.scaled(QSize(3, 2), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage smoothActual = renderMaterializedImage(
        source, smoothExpected.size(), QRegion(smoothExpected.rect()), QColor(1, 2, 3), true);
    require(smoothActual == smoothExpected,
            "an extreme smooth downscale should use the matching QImage transformation mode");
}

void indexedLargeImageWindowsPreserveTheirColorTable() {
    constexpr int kLargeDimension = 70000;
    QImage source(QSize(4, kLargeDimension), QImage::Format_Indexed8);
    source.setColorTable(
        {qRgb(17, 31, 47), qRgb(83, 97, 113), qRgb(149, 163, 179), qRgb(211, 223, 239)});
    for (int y = 0; y < source.height(); ++y) {
        std::fill_n(source.scanLine(y), source.width(), static_cast<uchar>((y / 7) % 4));
    }

    const QSize targetSize(4, 7000);
    const QImage expected = renderWithSafeReferenceTiles(source, targetSize);
    const QImage actual = renderMaterializedImage(
        source, targetSize, QRegion(QRect(QPoint(), targetSize)), QColor(1, 2, 3));
    require(actual == expected,
            "rebased indexed image windows should preserve the source color table");
}

void disjointLargeImageExposureDoesNotPaintItsBoundingInterval() {
    constexpr int kLargeDimension = 70000;
    const QImage source = verticalRasterPattern(QSize(4, kLargeDimension));
    const QSize targetSize(4, 7000);
    const QImage reference = renderWithSafeReferenceTiles(source, targetSize);
    const QColor background(9, 7, 5);
    QRegion exposed(QRect(0, 100, targetSize.width(), 8));
    exposed += QRect(0, 6980, targetSize.width(), 8);

    const QImage actual = renderMaterializedImage(source, targetSize, exposed, background);
    for (int y = 0; y < targetSize.height(); ++y) {
        for (int x = 0; x < targetSize.width(); ++x) {
            const QColor expected =
                exposed.contains(QPoint(x, y)) ? reference.pixelColor(x, y) : background;
            require(actual.pixelColor(x, y) == expected,
                    "disjoint exposure must not repaint the interval between damaged rectangles");
        }
    }
}

void ordinaryExposedImageRenderingRemainsPixelEquivalent() {
    const QImage source = verticalRasterPattern(QSize(31, 23));
    const QSize targetSize(47, 37);
    const QColor background(12, 14, 16);
    QRegion exposed(QRect(2, 3, 11, 9));
    exposed += QRect(31, 20, 13, 12);

    QImage expected(targetSize, QImage::Format_ARGB32_Premultiplied);
    expected.fill(background);
    QPainter expectedPainter(&expected);
    expectedPainter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    expectedPainter.setClipRegion(exposed);
    expectedPainter.drawImage(QRectF(QPointF(), QSizeF(targetSize)), source, QRectF(source.rect()));
    expectedPainter.end();

    const QImage actual = renderMaterializedImage(source, targetSize, exposed, background, true);
    require(actual == expected,
            "ordinary exposed image rendering should remain pixel equivalent to one drawImage");
}

void chunkedImagePaintersRenderPastTheRasterCoordinateLimit() {
    constexpr int kLargeDimension = 70000;
    const QImage source = verticalRasterPattern(QSize(4, kLargeDimension));
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(source.size());
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(source.width() / 2.0, source.height() / 2.0, 1.0),
            "the tall image camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setImage(source, QRectF(QPointF(), QSizeF(source.size())));
    canvas.setCustomRenderer(&renderer);
    const qreal devicePixelRatio = canvas.devicePixelRatioF();
    const QImage output = renderCanvas(canvas, devicePixelRatio);
    const QImage expected =
        renderWithSafeReferenceTiles(source, source.size(), false, devicePixelRatio);
    require(output.size() == expected.size(),
            "the tall image render should keep its physical dimensions");
    for (int y = 0; y < output.height(); ++y) {
        for (int x = 0; x < output.width(); ++x) {
            const QColor actualColor = output.pixelColor(x, y);
            const QColor expectedColor = expected.pixelColor(x, y);
            const bool withinTileCompositingTolerance =
                std::abs(actualColor.red() - expectedColor.red()) <= 1 &&
                std::abs(actualColor.green() - expectedColor.green()) <= 1 &&
                std::abs(actualColor.blue() - expectedColor.blue()) <= 1 &&
                std::abs(actualColor.alpha() - expectedColor.alpha()) <= 1;
            require(
                withinTileCompositingTolerance,
                "translated tile painters should preserve pixels above source coordinate 65535");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void partialRoundedMaskMatchesFullViewportMaskAtFractionalDpr() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(25.0, 25.0, 30.0, 30.0), false, 12);
    renderer.setSelectionBorderVisible(false);

    constexpr qreal devicePixelRatio = 1.5;
    const QRect viewport(0, 0, 100, 100);
    const QRegion partialExposure(QRect(10, 13, 57, 61));
    const auto renderPartial = [&](const QRegion& contextExposure) {
        QImage output(QSize(150, 150), QImage::Format_ARGB32_Premultiplied);
        output.setDevicePixelRatio(devicePixelRatio);
        output.fill(QColor(0, 80, 240));
        QPainter painter(&output);
        painter.setClipRegion(partialExposure);
        renderer.renderAfterCanvas(painter, SnowCanvasRenderContext{
                                                viewport,
                                                contextExposure,
                                                QTransform(),
                                                devicePixelRatio,
                                            });
        painter.end();
        return output;
    };

    require(renderPartial(partialExposure) == renderPartial(QRegion(viewport)),
            "a partial rounded-mask repaint must not create antialiased edges at the damage "
            "region's bottom or right boundary");
}

void rectangularMaskAndBorderMatchPathRasterizationAtFractionalDprs() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setMaskVisible(true);
    const QColor mask(21, 78, 149, 137);
    const QColor border(241, 102, 38, 193);
    renderer.setMaskColor(mask);
    renderer.setSelectionBorderColor(border);
    const QRect viewport(0, 0, 96, 72);
    const std::array selections{
        std::pair{QRectF(12, 10, 50, 40), 0},
        std::pair{QRectF(12.25, 10.5, 40.75, 24.5), 0},
        std::pair{QRectF(12.25, 10.75, 0.4, 0.5), 0},
        std::pair{QRectF(-10, 20, 40, 30), 0},
        std::pair{QRectF(viewport), 0},
        std::pair{QRectF{}, 0},
        std::pair{QRectF(12.25, 10.5, 40.75, 24.5), 8},
        std::pair{QRectF(12, 10, 50, 40), 60},
    };
    const std::array exposures{QRegion(viewport),
                               QRegion(QRect(9, 7, 34, 29)) + QRect(55, 32, 20, 23)};
    const std::array transforms{QTransform{}, QTransform(1.25, 0, 0, 0.75, 3.5, 2.25)};
    QTransform rotatedPainter;
    rotatedPainter.translate(48, 36).rotate(17).translate(-48, -36);
    QTransform shearedPainter;
    shearedPainter.translate(48, 36).shear(0.18, -0.11).translate(-48, -36);
    const std::array painterTransforms{QTransform{}, rotatedPainter, shearedPainter};
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        for (const auto& [selection, radius] : selections) {
            renderer.setSelection(selection, false, radius);
            QPainterPath boundary;
            if (!selection.isEmpty()) {
                const qreal r =
                    std::min<qreal>(radius, std::min(selection.width(), selection.height()) / 2);
                boundary.addRoundedRect(selection, r, r);
            }
            for (const auto& transform : transforms) {
                const auto hole = transform.map(boundary);
                QPainterPath exterior;
                exterior.addRect(QRectF(viewport));
                exterior.addPath(hole);
                for (const auto& exposure : exposures) {
                    for (const auto& painterTransform : painterTransforms) {
                        for (const bool antialias : {false, true}) {
                            for (const bool borderVisible : {false, true}) {
                                renderer.setSelectionBorderVisible(borderVisible);
                                const auto paint = [&](bool reference) {
                                    QImage image(QSize(qCeil(viewport.width() * dpr),
                                                       qCeil(viewport.height() * dpr)),
                                                 QImage::Format_ARGB32_Premultiplied);
                                    image.setDevicePixelRatio(dpr);
                                    image.fill(QColor(37, 83, 129, 211));
                                    QPainter painter(&image);
                                    painter.setWorldTransform(painterTransform);
                                    if (!painterTransform.isIdentity())
                                        require(
                                            painter.deviceTransform().type() > QTransform::TxScale,
                                            "rotation and shear must exercise a non-axis device "
                                            "transform in the rectangular mask reference");
                                    painter.setRenderHint(QPainter::Antialiasing, antialias);
                                    painter.setClipRegion(exposure);
                                    if (reference) {
                                        if (radius > 0)
                                            painter.setRenderHint(QPainter::Antialiasing);
                                        painter.fillPath(exterior, mask);
                                        if (borderVisible && !hole.isEmpty()) {
                                            painter.setPen(QPen(border, 2));
                                            painter.setBrush(Qt::NoBrush);
                                            painter.drawPath(hole);
                                        }
                                    } else {
                                        renderer.renderAfterCanvas(
                                            painter, {viewport, exposure, transform, dpr});
                                    }
                                    painter.end();
                                    return image;
                                };
                                const QImage actual = paint(false);
                                const QImage expected = paint(true);
                                if (actual != expected) {
                                    std::cerr
                                        << "rectangle raster mismatch: DPR " << dpr << ", rect "
                                        << selection.x() << ',' << selection.y() << ' '
                                        << selection.width() << 'x' << selection.height()
                                        << ", radius " << radius << ", AA " << antialias
                                        << ", border " << borderVisible << ", transform "
                                        << transform.m11() << ',' << transform.m22() << ','
                                        << transform.dx() << ',' << transform.dy()
                                        << ", painter transform " << painterTransform.m11() << ','
                                        << painterTransform.m12() << ',' << painterTransform.m21()
                                        << ',' << painterTransform.m22() << ','
                                        << painterTransform.dx() << ',' << painterTransform.dy()
                                        << '\n';
                                }
                                require(
                                    actual == expected,
                                    "the border must be centered on the mask opening for square "
                                    "and rounded selections across scales and transforms");
                            }
                        }
                    }
                }
            }
        }
    }
}

void imageSourceOpacityMetadataIsSharedAndTracksPixelChanges() {
    const QRectF bounds(0, 0, 96, 72);
    for (const auto format : {QImage::Format_ARGB32, QImage::Format_ARGB32_Premultiplied,
                              QImage::Format_RGBA8888, QImage::Format_RGBA8888_Premultiplied}) {
        QImage image(96, 72, format);
        image.fill(QColor(12, 34, 56));
        const ScreenshotImageSource source =
            ScreenshotImageSource::fromLayers({{image, bounds, bounds}, {image, bounds, bounds}});
        const ScreenshotImageSource sibling = source;
        require(source.imageIsOpaque(image) && sibling.imageIsOpaque(image),
                "source copies must agree on an opaque capture buffer");
        require(source.opacityMetadataEntryCountForTesting() == 1 &&
                    sibling.opacityMetadataEntryCountForTesting() == 1,
                "duplicate layers and overlays must share one opacity check per pixel buffer");
        QImage changed = image;
        changed.setPixelColor(48, 36, QColor(12, 34, 56, 63));
        require(!sibling.imageIsOpaque(changed) && source.imageIsOpaque(image),
                "detaching or changing alpha must not reuse stale source opacity");
        require(source.opacityMetadataEntryCountForTesting() == 2,
                "changed pixel buffers must receive a distinct shared opacity answer");
    }

    QImage image(96, 72, QImage::Format_RGBA8888);
    image.fill(Qt::blue);
    image.setDevicePixelRatio(1.5);
    const ScreenshotImageSource source = ScreenshotImageSource::fromImage(image, bounds);
    SnowCanvasRuntime firstCanvasRuntime;
    SnowCanvasWidget firstCanvas{firstCanvasRuntime};
    SnowCanvasRuntime secondCanvasRuntime;
    SnowCanvasWidget secondCanvas{secondCanvasRuntime};
    ScreenshotCanvasRenderer first(firstCanvas);
    ScreenshotCanvasRenderer second(secondCanvas);
    first.setImageSource(source);
    second.setImageSource(source);
    require(source.opacityMetadataEntryCountForTesting() == 1,
            "renderer DPR normalization must not trigger duplicate capture-opacity scans");
}

int ocrTextItemCount(SnowCanvasWidget& canvas) {
    const auto* textLayer =
        canvas.findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
    if (textLayer == nullptr || textLayer->scene() == nullptr) {
        return 0;
    }
    const auto items = textLayer->scene()->items();
    return static_cast<int>(std::count_if(items.begin(), items.end(),
                                          [](const auto* item) { return item->zValue() == 0.0; }));
}

QRect paintedInkBounds(const QImage& image, const QRect& region, int maximumLightness = 224) {
    QRect bounds;
    const QRect scanRegion = region.intersected(image.rect());
    for (int y = scanRegion.top(); y <= scanRegion.bottom(); ++y) {
        for (int x = scanRegion.left(); x <= scanRegion.right(); ++x) {
            if (image.pixelColor(x, y).lightness() < maximumLightness) {
                bounds = bounds.united(QRect(x, y, 1, 1));
            }
        }
    }
    return bounds;
}

void requireChangedPixelsCoveredByDirtyRegion(const QImage& previous, const QImage& next,
                                              const QRegion& dirty, const char* message) {
    require(previous.size() == next.size(), "rendered frames should have equal sizes");
    require(qFuzzyCompare(previous.devicePixelRatio(), next.devicePixelRatio()),
            "rendered frames should have equal device pixel ratios");
    require(previous.format() == next.format() &&
                (previous.format() == QImage::Format_RGBA8888 ||
                 previous.format() == QImage::Format_ARGB32_Premultiplied),
            "damage comparisons require matching 32-bit rendered frame formats");

    const qreal devicePixelRatio = previous.devicePixelRatio();
    for (int y = 0; y < previous.height(); ++y) {
        const auto* previousRow = reinterpret_cast<const QRgb*>(previous.constScanLine(y));
        const auto* nextRow = reinterpret_cast<const QRgb*>(next.constScanLine(y));
        for (int x = 0; x < previous.width(); ++x) {
            if (previousRow[x] == nextRow[x]) {
                continue;
            }

            const QPoint logicalPoint(qFloor(x / devicePixelRatio), qFloor(y / devicePixelRatio));
            if (!dirty.contains(logicalPoint)) {
                std::cerr << message << " at device pixel (" << x << ", " << y
                          << "), logical pixel (" << logicalPoint.x() << ", " << logicalPoint.y()
                          << "), dirty bounds " << dirty.boundingRect().x() << ","
                          << dirty.boundingRect().y() << " " << dirty.boundingRect().width() << "x"
                          << dirty.boundingRect().height() << '\n';
                std::exit(1);
            }
        }
    }
}

QColor sourceOverOpaqueBackground(const QColor& source, const QColor& background) {
    const qreal alpha = static_cast<qreal>(source.alphaF());
    return QColor(qRound(source.red() * alpha + background.red() * (1.0 - alpha)),
                  qRound(source.green() * alpha + background.green() * (1.0 - alpha)),
                  qRound(source.blue() * alpha + background.blue() * (1.0 - alpha)), 255);
}

void screenshotUiPreferencesNormalizeAndApplyPickerVisibilityPolicies() {
    ScreenshotUiPreferences preferences;
    preferences.selectionBorderColor = QColor();
    preferences.selectionMaskColor = QColor();
    preferences.shortcutHintOpacity = 1.5;
    preferences.cursorGuideLineColor = QColor();
    preferences.selectionCenterGuideLineColor = QColor();
    preferences.selectionGridGuideLineColor = QColor();
    preferences.monitorCenterGuideLineColor = QColor();
    preferences.colorPickerCenterGuideLineColor = QColor();
    const ScreenshotUiPreferences normalized = preferences.normalized();

    require(normalized.selectionBorderColor == QColor(0x40, 0x96, 0xff),
            "invalid screenshot border colors must normalize to the default border color");
    require(normalized.selectionMaskColor == QColor(0, 0, 0, 128),
            "invalid screenshot mask colors must normalize to the default mask");
    require(normalized.shortcutHintOpacity == 1.0,
            "shortcut hint opacity must normalize to its maximum");
    require(!normalized.showGuidesByDefault && normalized.cursorGuideLineColor == QColor(0, 0, 0) &&
                normalized.selectionCenterGuideLineColor == QColor(0x40, 0x96, 0xff) &&
                normalized.selectionGridGuideLineColor == QColor(0x40, 0x96, 0xff, 0) &&
                normalized.monitorCenterGuideLineColor == QColor(255, 0, 0) &&
                normalized.colorPickerCenterGuideLineColor == QColor(0, 0, 0, 0),
            "invalid screenshot guide colors must normalize to their configured defaults");
    preferences.shortcutHintOpacity = -0.25;
    require(preferences.normalized().shortcutHintOpacity == 0.0,
            "shortcut hint opacity must normalize to its minimum");
    require(
        screenshotColorPickerDisplayModeFromString(QStringLiteral("always_show")) ==
                ScreenshotColorPickerDisplayMode::AlwaysShow &&
            screenshotColorPickerDisplayModeFromString(QStringLiteral("follow_guide_visibility")) ==
                ScreenshotColorPickerDisplayMode::FollowGuideVisibility &&
            screenshotColorPickerDisplayModeFromString(QStringLiteral("always_hide")) ==
                ScreenshotColorPickerDisplayMode::AlwaysHide &&
            screenshotColorPickerDisplayModeFromString(QStringLiteral("unknown")) ==
                ScreenshotColorPickerDisplayMode::HideOutsideSelection,
        "color picker display-mode strings must use the documented values and fallback");

    using Mode = ScreenshotColorPickerDisplayMode;
    using Picker = ScreenshotColorPickerPolicy;
    ScreenshotInteractionState interaction;
    const auto policy = [&](Mode mode, bool guides = false) {
        return screenshotPointerPolicy(
                   interaction,
                   {.displayMode = mode, .guidesRequested = guides, .hasSelection = true})
            .picker;
    };
    require(policy(Mode::AlwaysShow, true) == Picker::Disabled,
            "inactive sessions must never sample");
    interaction.enterOverlayVisible(true);
    require(policy(Mode::HideOutsideSelection) == Picker::Preview &&
                policy(Mode::AlwaysHide) == Picker::SampleOnly,
            "smart selection shows the preview outside the live box unless hidden");
    interaction.confirmSelection();
    require(policy(Mode::HideOutsideSelection) == Picker::PreviewInsideSelection &&
                policy(Mode::AlwaysShow) == Picker::Preview &&
                policy(Mode::AlwaysHide) == Picker::SampleOnly &&
                policy(Mode::FollowGuideVisibility) == Picker::SampleOnly,
            "Move must keep Copy available in all four display modes");
    for (const auto mode : {Mode::HideOutsideSelection, Mode::FollowGuideVisibility,
                            Mode::AlwaysShow, Mode::AlwaysHide}) {
        require(policy(mode, true) ==
                    (mode == Mode::AlwaysHide ? Picker::SampleOnly : Picker::Preview),
                "guides override selection boundaries except for Always hide");
    }
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee) &&
                policy(Mode::HideOutsideSelection) == Picker::Preview &&
                policy(Mode::AlwaysHide) == Picker::SampleOnly &&
                policy(Mode::FollowGuideVisibility) == Picker::SampleOnly,
            "a marquee overrides only the selection boundary");
    interaction.finishDrag();
    require(
        screenshotPointerPolicy(interaction, {.displayMode = Mode::HideOutsideSelection}).picker ==
            Picker::Preview,
        "a new marquee can preview before a selection exists");
    interaction.setCanvasTool(ScreenshotActiveTool::Brush);
    require(policy(Mode::AlwaysShow) == Picker::Disabled &&
                policy(Mode::FollowGuideVisibility, true) == Picker::Preview &&
                policy(Mode::AlwaysHide, true) == Picker::Disabled,
            "annotation tools only sample for a visible guide-linked preview");
    require(screenshotPointerPolicy(interaction, {.displayMode = Mode::AlwaysShow,
                                                  .guidesRequested = true,
                                                  .pickerSuppressed = true}) ==
                ScreenshotPointerPolicy{true, Picker::Disabled},
            "exclusive sampling and modal UI suppress only the screenshot picker");
    interaction.setOcrTool();
    require(screenshotPointerPolicy(interaction,
                                    {.displayMode = Mode::AlwaysShow, .guidesRequested = true}) ==
                ScreenshotPointerPolicy{},
            "recognition suspends both guides and sampling");
    interaction.enterScrollingCapture();
    require(screenshotPointerPolicy(interaction,
                                    {.displayMode = Mode::AlwaysShow, .guidesRequested = true}) ==
                ScreenshotPointerPolicy{},
            "scrolling suspends both guides and sampling");
}

void shortcutHintStagesUseTheExactRequiredLines() {
    const auto keyLine = [](const QString& label, const QStringList& keys) {
        return label + QStringLiteral(": ") +
               snow_shot::presentation::formatShortcutListDisplayText(
                   snow_shot::shortcuts::bindingsFromPortableText(keys, true));
    };
    const QStringList cursorLines{
        keyLine(QStringLiteral("Move cursor up"), {QStringLiteral("W"), QStringLiteral("Up")}),
        keyLine(QStringLiteral("Move cursor down"), {QStringLiteral("S"), QStringLiteral("Down")}),
        keyLine(QStringLiteral("Move cursor left"), {QStringLiteral("A"), QStringLiteral("Left")}),
        keyLine(QStringLiteral("Move cursor right"),
                {QStringLiteral("D"), QStringLiteral("Right")}),
    };
    const QStringList commonLines{
        keyLine(QStringLiteral("Copy color"), {QStringLiteral("C")}),
        keyLine(QStringLiteral("Toggle global/relative coordinates"), {QStringLiteral("Shift+P")}),
        keyLine(QStringLiteral("Toggle cursor visibility"), {QStringLiteral("`")}),
        QStringLiteral("Switch color format: %1")
            .arg(snow_shot::shortcuts::ShortcutDisplayService::instance().modifierText(
                Qt::ShiftModifier)),
        keyLine(QStringLiteral("Switch screenshot history"),
                {QStringLiteral(","), QStringLiteral(".")}),
    };
    QStringList selectionLines = cursorLines;
    selectionLines.append({
        keyLine(QStringLiteral("Move entire selection"), {QStringLiteral("Space")}),
        keyLine(QStringLiteral("Keep selection width and height consistent"),
                {QStringLiteral("Shift")}),
        keyLine(QStringLiteral("Selection aspect ratio snap"), {QStringLiteral("Q")}),
    });
    selectionLines.append(commonLines);
    QStringList smartLines = cursorLines;
    smartLines.append({
        QStringLiteral("Switch element level: Mouse wheel"),
        keyLine(QStringLiteral("Select window/window sub-element"), {QStringLiteral("Tab")}),
        keyLine(QStringLiteral("Selection aspect ratio snap"), {QStringLiteral("Q")}),
    });
    smartLines.append(commonLines);

    ScreenshotShortcutHintContext hintContext;
    hintContext.activeTool = ScreenshotActiveTool::Move;

    hintContext.captureMode = ScreenshotCaptureMode::IntelligentSelecting;
    const ScreenshotShortcutHintMode smartMode = screenshotShortcutHintModeForContext(hintContext);
    const QStringList smartContextLines = screenshotShortcutHintLines(hintContext);

    hintContext.captureMode = ScreenshotCaptureMode::ManualSelecting;
    const ScreenshotShortcutHintMode manualMode = screenshotShortcutHintModeForContext(hintContext);
    const QStringList manualContextLines = screenshotShortcutHintLines(hintContext);

    hintContext.captureMode = ScreenshotCaptureMode::MovingSelection;
    const ScreenshotShortcutHintMode confirmedMoveMode =
        screenshotShortcutHintModeForContext(hintContext);
    const QStringList confirmedMoveContextLines = screenshotShortcutHintLines(hintContext);

    require(smartMode == ScreenshotShortcutHintMode::SmartSelection &&
                smartContextLines == smartLines,
            "smart selection must show the context-appropriate shortcut hint lines");
    require(manualMode == ScreenshotShortcutHintMode::Selection &&
                manualContextLines == selectionLines,
            "manual selection must show the exact shortcut hint lines");
    require(confirmedMoveMode == ScreenshotShortcutHintMode::Selection &&
                confirmedMoveContextLines == selectionLines,
            "a confirmed selection with Move active must show the manual hint lines");

    hintContext.activeTool = ScreenshotActiveTool::Select;
    require(screenshotShortcutHintModeForContext(hintContext) ==
                    ScreenshotShortcutHintMode::Hidden &&
                screenshotShortcutHintLines(hintContext).isEmpty(),
            "shortcut hints must be hidden outside the three required stages");
}

void configurableSelectionMaskUsesRequestedPixels() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(40, 30);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "the custom mask test should initialize the camera");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QColor maskColor(17, 93, 201, 181);
    renderer.setMaskColor(maskColor);
    renderer.setMaskVisible(true);

    require(renderer.maskColor() == maskColor,
            "the screenshot renderer must retain a custom mask color");
    require(renderCanvas(canvas).pixelColor(4, 5) == maskColor,
            "the screenshot renderer must paint the exact custom mask pixels");

    renderer.setSelection(QRectF(-6, -4, 12, 8), true);
    renderer.setMaskVisible(false);
    const auto undimmed = renderCanvas(canvas);
    require(undimmed.pixelColor(0, 0).alpha() == 0 && renderer.hasSelection() &&
                renderer.selectionBorderVisible() && renderer.selectionHandlesVisible(),
            "an undimmed selection keeps its border and resize handles");
    renderer.setSelectionBorderVisible(false);
    renderer.setSelection(QRectF(-6, -4, 12, 8), false);
    require(renderCanvas(canvas) != undimmed,
            "selection controls are painted with the mask hidden");

    renderer.setMaskColor(QColor());
    require(renderer.maskColor() == QColor(0, 0, 0, 128),
            "an invalid custom mask color must restore the safe default");
    canvas.setCustomRenderer(nullptr);
}

int maximumPixelsOfColorInAnyColumn(const QImage& image, const QColor& color) {
    int maximum = 0;
    for (int x = 0; x < image.width(); ++x) {
        int count = 0;
        for (int y = 0; y < image.height(); ++y) {
            count += image.pixelColor(x, y) == color ? 1 : 0;
        }
        maximum = std::max(maximum, count);
    }
    return maximum;
}

bool imageRectContainsColor(const QImage& image, const QRect& rect, const QColor& color) {
    const QRect bounded = rect.intersected(image.rect());
    for (int y = bounded.top(); y <= bounded.bottom(); ++y) {
        for (int x = bounded.left(); x <= bounded.right(); ++x) {
            if (image.pixelColor(x, y) == color) {
                return true;
            }
        }
    }
    return false;
}

void cursorAndMonitorGuideLinesUseDashedAndSolidPixels() {
    constexpr int kGuideSize = 48;
    const QRectF bounds(0.0, 0.0, kGuideSize, kGuideSize);
    const QColor cursorColor(220, 30, 40);
    const QColor monitorColor(30, 80, 220);

    QImage cursorGuide(kGuideSize, kGuideSize, QImage::Format_RGBA8888);
    cursorGuide.fill(Qt::transparent);
    {
        QPainter painter(&cursorGuide);
        paintScreenshotGuideLineCrosshair(painter, bounds, QPointF(13.0, 19.0), cursorColor, true);
    }
    const int dashedColumnPixels = maximumPixelsOfColorInAnyColumn(cursorGuide, cursorColor);
    require(dashedColumnPixels > 0 && dashedColumnPixels < kGuideSize - 2,
            "the cursor guide line must contain visible dash gaps");

    QImage monitorGuide(kGuideSize, kGuideSize, QImage::Format_RGBA8888);
    monitorGuide.fill(Qt::transparent);
    {
        QPainter painter(&monitorGuide);
        paintScreenshotGuideLineCrosshair(painter, bounds, bounds.center(), monitorColor, false);
    }
    require(maximumPixelsOfColorInAnyColumn(monitorGuide, monitorColor) >= kGuideSize - 1,
            "the monitor-center guide line must be solid across the viewport");

    QImage disabledGuide(kGuideSize, kGuideSize, QImage::Format_RGBA8888);
    disabledGuide.fill(Qt::transparent);
    {
        QPainter painter(&disabledGuide);
        paintScreenshotGuideLineCrosshair(painter, bounds, bounds.center(), QColor(10, 20, 30, 0),
                                          true);
    }
    for (int y = 0; y < disabledGuide.height(); ++y) {
        for (int x = 0; x < disabledGuide.width(); ++x) {
            require(disabledGuide.pixelColor(x, y).alpha() == 0,
                    "transparent guide colors must disable guide rendering");
        }
    }
}

void exposedGuideLinesMatchFullLengthRasterization() {
    const QSize logicalSize(128, 104);
    const std::array<qreal, 5> devicePixelRatios{1.0, 1.25, 1.5, 1.75, 2.0};
    const std::array<QRectF, 2> boundsVariants{
        QRectF(QPointF(0.0, 0.0), QSizeF(logicalSize)),
        QRectF(3.25, 2.75, 116.5, 96.25),
    };
    const std::array<QPointF, 7> cursorPositions{
        QPointF(0.1, 0.9),   QPointF(12.9, 13.1), QPointF(26.2, 25.9),   QPointF(51.8, 47.3),
        QPointF(64.1, 52.7), QPointF(99.7, 89.2), QPointF(127.9, 103.1),
    };
    const std::array<int, 6> alphas{0, 1, 64, 127, 254, 255};
    const std::array<QRegion, 6> exposureVariants{
        QRegion(),
        QRegion(QRect(QPoint(), logicalSize)),
        QRegion(QRect(0, 46, 128, 4)) | QRegion(QRect(50, 0, 4, 104)),
        QRegion(QRect(12, 9, 3, 8)) | QRegion(QRect(25, 24, 4, 4)) | QRegion(QRect(62, 50, 4, 4)) |
            QRegion(QRect(98, 86, 4, 7)),
        QRegion(QRect(0, 0, 5, 5)) | QRegion(QRect(118, 95, 10, 9)),
        QRegion(QRect(47, 39, 25, 25)).subtracted(QRegion(QRect(53, 44, 13, 15))),
    };

    const auto drawReference = [](QPainter& painter, const QRectF& bounds, const QPointF& center,
                                  const QColor& color, bool dashed) {
        if (color.alpha() == 0) {
            return;
        }
        QPen pen(color, 1.0);
        pen.setCosmetic(true);
        if (dashed) {
            pen.setDashPattern(QVector<qreal>{10.0, 3.0});
        }
        painter.setPen(pen);
        const qreal left = std::floor(bounds.left()) + 0.5;
        const qreal top = std::floor(bounds.top()) + 0.5;
        const qreal right = std::ceil(bounds.right()) - 0.5;
        const qreal bottom = std::ceil(bounds.bottom()) - 0.5;
        const qreal x = std::floor(center.x()) + 0.5;
        const qreal y = std::floor(center.y()) + 0.5;
        painter.drawLine(QPointF(x, top), QPointF(x, bottom));
        painter.drawLine(QPointF(left, y), QPointF(right, y));
    };

    for (qreal devicePixelRatio : devicePixelRatios) {
        for (const QRectF& bounds : boundsVariants) {
            for (const QPointF& cursor : cursorPositions) {
                for (int alpha : alphas) {
                    for (const QRegion& exposure : exposureVariants) {
                        const auto render = [&](bool optimized) {
                            QImage image(QSize(qCeil(logicalSize.width() * devicePixelRatio),
                                               qCeil(logicalSize.height() * devicePixelRatio)),
                                         QImage::Format_ARGB32_Premultiplied);
                            image.setDevicePixelRatio(devicePixelRatio);
                            image.fill(QColor(47, 81, 113, 173));
                            QPainter painter(&image);
                            painter.setClipRegion(exposure);
                            painter.setRenderHint(QPainter::Antialiasing, false);
                            painter.setBrush(Qt::NoBrush);
                            const QColor cursorColor(211, 47, 83, alpha);
                            const QColor monitorColor(31, 137, 227, alpha);
                            const QColor selectionColor(163, 197, 53, alpha);
                            // Coincident and crossing translucent axes must retain draw order
                            // and blend once for each of the original independent lines.
                            const QPointF selectionCenter(cursor.x(), bounds.center().y());
                            if (optimized) {
                                paintScreenshotGuideLines(painter, bounds, cursor, cursorColor,
                                                          monitorColor, &exposure);
                                paintScreenshotGuideLineCrosshair(painter, bounds, selectionCenter,
                                                                  selectionColor, false, &exposure);
                            } else {
                                drawReference(painter, bounds, cursor, cursorColor, true);
                                drawReference(painter, bounds, bounds.center(), monitorColor,
                                              false);
                                drawReference(painter, bounds, selectionCenter, selectionColor,
                                              false);
                            }
                            return image;
                        };
                        require(render(true) == render(false),
                                "exposed guide spans must preserve full-length dash pixels, caps, "
                                "fractional DPR alignment, and translucent intersections");
                    }
                }
            }
        }
    }
}

void warmSelectionGeometryTracksEveryVisualDependency() {
    for (qreal devicePixelRatio : {1.25, 1.5, 1.75, 2.0}) {
        SnowCanvasRuntime canvasRuntime;
        SnowCanvasWidget canvas{canvasRuntime};
        canvas.resize(132, 104);
        canvas.setClearBackgroundEnabled(false);
        require(canvas.setViewportCamera(0.0, 0.0, 1.0),
                "selection geometry transition test needs a stable camera");
        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        QImage background(160, 144, QImage::Format_RGBA8888);
        background.fill(QColor(187, 91, 53));
        renderer.setImage(background, QRectF(-80.0, -72.0, 160.0, 144.0));
        renderer.setMaskVisible(true);
        renderer.setMaskColor(QColor(17, 31, 53, 137));
        renderer.setGuideLines(QPointF(51.0, 47.0), QColor(211, 47, 83, 127),
                               QColor(31, 137, 227, 64));
        renderer.setSelectionCenterGuideLineColor(QColor(163, 197, 53, 127));

        ScreenshotSelectionVisualState state;
        state.bounds = QRectF(-35.25, -26.75, 70.5, 53.5);
        state.present = true;
        state.handlesVisible = false;
        renderer.applySelectionState(state);
        const auto verifyFreshEquivalent = [&]() {
            const QImage warm = renderCanvas(canvas, devicePixelRatio);
            renderer.clearRenderState();
            require(renderCanvas(canvas, devicePixelRatio) == warm,
                    "selection transitions must render identically with warm and rebuilt "
                    "geometry at fractional DPRs");
            // The fresh render warms all paths again before the next transition.
            return warm;
        };
        const QImage initialRectangle = verifyFreshEquivalent();
        state.bounds.translate(7.25, -3.5);
        renderer.applySelectionState(state);
        require(verifyFreshEquivalent() != initialRectangle,
                "moving a cached rectangle must change its rendered selection");
        state.cornerRadius = 18;
        renderer.applySelectionState(state);
        const QImage roundedRectangle = verifyFreshEquivalent();

        QPainterPath contour;
        contour.moveTo(-34.0, -21.0);
        contour.cubicTo(-9.0, -43.0, 32.0, -29.0, 39.0, -3.0);
        contour.lineTo(23.0, 27.0);
        contour.cubicTo(-7.0, 39.0, -39.0, 14.0, -34.0, -21.0);
        contour.closeSubpath();
        state.region = ScreenshotRegionGeometry::fromPath(contour, ScreenshotRegionType::Curve);
        state.bounds = state.region->boundingRect();
        state.confirmedRegion = ScreenshotRegionGeometry(QRect(-25, -16, 43, 32));
        state.marquee = QRectF(6.0, -8.0, 31.0, 27.0);
        state.subtracting = true;
        state.dangerColor = QColor(223, 47, 61);
        renderer.applySelectionState(state);
        require(verifyFreshEquivalent() != roundedRectangle,
                "a cached rounded rectangle must give way to its shaped selection");

        state.confirmedRegion = ScreenshotRegionGeometry::fromPath(contour.translated(-6.0, 4.0),
                                                                   ScreenshotRegionType::Curve);
        renderer.applySelectionState(state);
        verifyFreshEquivalent();
        state.draftPath.moveTo(-22.0, -14.0);
        state.draftPath.cubicTo(-5.0, 29.0, 24.0, -19.0, 31.0, 18.0);
        state.draftVertices = {QPointF(-22.0, -14.0), QPointF(31.0, 18.0)};
        renderer.applySelectionState(state);
        verifyFreshEquivalent();
        state.draftPath = state.draftPath.translated(8.25, -6.5);
        state.draftVertices = {QPointF(-13.75, -20.5), QPointF(39.25, 11.5)};
        renderer.applySelectionState(state);
        verifyFreshEquivalent();
        state.present = false;
        renderer.applySelectionState(state);
        verifyFreshEquivalent();
        state.present = true;
        renderer.applySelectionState(state);
        verifyFreshEquivalent();
        require(canvas.setViewportCamera(6.25, -4.5, 1.375),
                "selection geometry must also track camera movement and scale");
        verifyFreshEquivalent();
        canvas.resize(147, 119);
        verifyFreshEquivalent();
        renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
        verifyFreshEquivalent();
        renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::Standard);
        verifyFreshEquivalent();

        state.region.reset();
        state.confirmedRegion = {};
        state.marquee = {};
        state.draftPath = {};
        state.draftVertices.clear();
        state.bounds = QRectF(-35.25, -26.75, 70.5, 53.5);
        renderer.applySelectionState(state);
        const QImage beforeOcr = verifyFreshEquivalent();
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = state.bounds.toAlignedRect();
        renderer.setOcrPresentation(presentation);
        require(verifyFreshEquivalent() != beforeOcr,
                "OCR presence must rebuild the selection outline with square corners");
        renderer.clearOcrPresentation();
        require(verifyFreshEquivalent() == beforeOcr,
                "clearing OCR must restore the cached rounded outline correctly");
        canvas.setCustomRenderer(nullptr);
    }
}

void incrementalGuideMovementMatchesFreshCompositedFrames() {
    const QRect viewport(0, 0, 128, 104);
    const QColor cursorColor(211, 47, 83, 127);
    const QColor monitorColor(31, 137, 227, 64);
    const std::array<QPoint, 9> cursorPositions{
        QPoint(29, 31), QPoint(37, 31), QPoint(37, 48),   QPoint(64, 52), QPoint(56, 48),
        QPoint(66, 54), QPoint(65, 54), QPoint(126, 102), QPoint(1, 1),
    };
    QPainterPath shapedContour;
    for (int index = 0; index < 72; ++index) {
        const qreal angle = 2.0 * std::acos(-1.0) * index / 72.0;
        const QPointF point(56.5 + 38.0 * std::cos(angle), 48.0 + 34.0 * std::sin(angle));
        if (index == 0) {
            shapedContour.moveTo(point);
        } else {
            shapedContour.lineTo(point);
        }
    }
    shapedContour.closeSubpath();

    for (qreal devicePixelRatio : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        for (bool shaped : {false, true}) {
            SnowCanvasRuntime canvasRuntime;
            SnowCanvasWidget canvas{canvasRuntime};
            ScreenshotCanvasRenderer renderer(canvas);
            const QSize physicalSize(qCeil(viewport.width() * devicePixelRatio),
                                     qCeil(viewport.height() * devicePixelRatio));
            renderer.setImage(horizontalRasterPattern(physicalSize), QRectF(viewport));
            renderer.setImageViewportPhysicalSize(physicalSize);
            renderer.setMaskVisible(true);
            renderer.setMaskColor(QColor(17, 31, 53, 137));
            renderer.setSelectionBorderColor(QColor(15, 203, 179, 191));
            renderer.setSelectionCenterGuideLineColor(QColor(163, 197, 53, 127));
            ScreenshotSelectionVisualState selection;
            selection.bounds = QRectF(18.25, 13.75, 76.5, 68.5);
            selection.present = true;
            selection.handlesVisible = false;
            selection.cornerRadius = shaped ? 0 : 16;
            if (shaped) {
                selection.region = ScreenshotRegionGeometry::fromPath(
                    shapedContour, ScreenshotRegionType::Polyline);
                selection.confirmedRegion = *selection.region;
            }
            renderer.applySelectionState(selection);

            QPointF paintOffset;
            const auto paintExposure = [&](QImage& frame, const QRegion& exposure,
                                           bool fullContext = false) {
                QPainter painter(&frame);
                painter.translate(paintOffset);
                painter.setClipRegion(exposure);
                const SnowCanvasRenderContext context{viewport, exposure, QTransform(),
                                                      devicePixelRatio};
                // Restore the screenshot beneath the old guides, then composite the
                // same mask, border, and guide layers used by a canvas paint event.
                renderer.renderBeforeCanvas(painter, context);
                if (fullContext) {
                    const SnowCanvasRenderContext fullSpanContext{viewport, QRegion(viewport),
                                                                  QTransform(), devicePixelRatio};
                    renderer.renderAfterCanvas(painter, fullSpanContext);
                } else {
                    renderer.renderAfterCanvas(painter, context);
                }
            };
            const auto freshFrame = [&]() {
                const QSize redirectedSize(qCeil((viewport.width() + 16) * devicePixelRatio),
                                           qCeil((viewport.height() + 16) * devicePixelRatio));
                QImage frame(redirectedSize, QImage::Format_ARGB32_Premultiplied);
                frame.setDevicePixelRatio(devicePixelRatio);
                frame.fill(Qt::transparent);
                paintExposure(frame, QRegion(viewport));
                return frame;
            };

            // Reuse the same renderer while redirection changes physical-pixel phase.
            // Both cached view geometry and cached contour rasters must track that device.
            for (const QPointF& offset : {QPointF(), QPointF(3.25, 4.125), QPointF(7.5, 5.75)}) {
                paintOffset = offset;
                QPoint previousCursor = cursorPositions.front();
                renderer.setGuideLines(QPointF(previousCursor), cursorColor, monitorColor);
                QImage incrementalFrame = freshFrame();
                renderer.clearRenderState();
                QImage referenceFrame = freshFrame();
                require(incrementalFrame == referenceFrame,
                        "warm geometry and independently rebuilt geometry must match initially");
                for (std::size_t index = 1; index < cursorPositions.size(); ++index) {
                    const QPoint nextCursor = cursorPositions[index];
                    const QRegion dirty = planScreenshotGuideLineDamage(
                        viewport, previousCursor, cursorColor, monitorColor, nextCursor,
                        cursorColor, monitorColor);
                    require(!dirty.isEmpty() && dirty != QRegion(viewport),
                            "incremental guide movement must exercise a partial exposure");
                    renderer.setGuideLines(QPointF(nextCursor), cursorColor, monitorColor);
                    paintExposure(incrementalFrame, dirty);
                    renderer.clearRenderState();
                    // The existing cached-mask image blit can round a channel differently
                    // under full and complex clips in Qt. Preserve the same partial clip
                    // for the baseline, but rebuild geometry and paint original full spans.
                    paintExposure(referenceFrame, dirty, true);
                    const QImage& expectedFrame = referenceFrame;
                    if (incrementalFrame != expectedFrame) {
                        std::cerr << "incremental guide mismatch: dpr=" << devicePixelRatio
                                  << ", shaped=" << shaped << ", offset=" << offset.x() << ','
                                  << offset.y() << ", index=" << index
                                  << ", previous=" << previousCursor.x() << ','
                                  << previousCursor.y() << ", next=" << nextCursor.x() << ','
                                  << nextCursor.y() << '\n';
                        bool foundPixel = false;
                        std::size_t changedPixels = 0;
                        for (int y = 0; y < expectedFrame.height(); ++y) {
                            for (int x = 0; x < expectedFrame.width(); ++x) {
                                if (incrementalFrame.pixel(x, y) != expectedFrame.pixel(x, y)) {
                                    ++changedPixels;
                                    if (!foundPixel) {
                                        std::cerr << "first mismatch: pixel=" << x << ',' << y
                                                  << ", actual=" << std::hex
                                                  << incrementalFrame.pixel(x, y)
                                                  << ", expected=" << expectedFrame.pixel(x, y)
                                                  << std::dec << '\n';
                                        foundPixel = true;
                                    }
                                }
                            }
                        }
                        std::cerr << "changed pixels=" << changedPixels << ", damage=";
                        for (const QRect& rectangle : dirty) {
                            std::cerr << '[' << rectangle.x() << ',' << rectangle.y() << ','
                                      << rectangle.width() << ',' << rectangle.height() << ']';
                        }
                        std::cerr << '\n';
                        const QString outputDirectory =
                            qEnvironmentVariable("SNOW_GUIDE_TEST_OUTPUT_DIR");
                        if (!outputDirectory.isEmpty()) {
                            incrementalFrame.save(outputDirectory +
                                                  QStringLiteral("/guide-incremental.png"));
                            expectedFrame.save(outputDirectory +
                                               QStringLiteral("/guide-reference.png"));
                        }
                    }
                    require(incrementalFrame == expectedFrame,
                            "incremental guide movement must restore old guides and exactly "
                            "preserve translucent crossings, selection-center guides, masks, "
                            "borders, and redirected device alignment");
                    if (!shaped) {
                        require(incrementalFrame == freshFrame(),
                                "incremental guides over a direct rounded mask must match a "
                                "fresh full frame exactly");
                    }
                    previousCursor = nextCursor;
                }
            }
        }
    }
}

void selectionGridGuideDrawsClippedPhysicalPixels() {
    const QRectF viewport(4.0, 8.0, 88.0, 60.0);
    const QRegion exposedRegion = QRegion(viewport.toRect()).subtracted(QRect(32, 11, 12, 19));
    const QColor color(255, 0, 255, 127);
    for (qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        for (const QRectF& selection :
             {QRectF(18.25, 24.5, 28.5, 21.25), QRectF(-9.0, 24.5, 101.0, 21.25)}) {
            const auto render = [&](const QRegion* exposure, bool viewportAlreadyClipped) {
                QImage image(QSize(qCeil(100 * dpr), qCeil(76 * dpr)),
                             QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(dpr);
                image.fill(Qt::transparent);
                {
                    QPainter painter(&image);
                    if (exposure != nullptr) {
                        painter.setClipRegion(*exposure);
                    }
                    paintScreenshotSelectionGridGuide(painter, viewport, selection, color, exposure,
                                                      viewportAlreadyClipped);
                }
                return image;
            };
            require(render(&exposedRegion, true) == render(&exposedRegion, false),
                    "an existing viewport clip must render the same grid pixels");

            const QImage image = render(nullptr, false);
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const bool inside = x >= viewport.left() * dpr && x < viewport.right() * dpr &&
                                        y >= viewport.top() * dpr && y < viewport.bottom() * dpr;
                    const bool vertical =
                        x == qFloor(selection.left() * dpr) || x == qFloor(selection.right() * dpr);
                    const bool horizontal =
                        y == qFloor(selection.top() * dpr) || y == qFloor(selection.bottom() * dpr);
                    const QColor pixel = image.pixelColor(x, y);
                    if (!inside || (!vertical && !horizontal)) {
                        require(pixel.alpha() == 0, "grid strokes must be one pixel and clipped");
                    } else if (vertical && horizontal) {
                        require(pixel.alpha() > color.alpha() && pixel.alpha() < 255,
                                "translucent grid strokes must blend at crossings");
                    } else {
                        require(pixel == color, "each solid grid stroke must reach both edges");
                    }
                }
            }
        }
    }
}

void selectionGridGuideDamageMatchesFreshFrames() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(128, 104);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "grid damage needs a stable camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);

    const QRect viewport = canvas.rect();
    const QTransform transform = canvas.canvasToViewTransform();
    const QColor color(255, 0, 255, 127);
    const QRectF selection(-20.25, -19.0, 38.5, 34.5);
    for (qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        const auto paint = [&](QImage& image, const QRegion& exposure) {
            QPainter painter(&image);
            painter.translate(3.25, 4.125);
            painter.setClipRegion(exposure);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(viewport, Qt::transparent);
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            renderer.renderAfterCanvas(painter, {viewport, exposure, transform, dpr});
        };
        const auto fresh = [&]() {
            QImage image(QSize(qCeil(144 * dpr), qCeil(120 * dpr)),
                         QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(dpr);
            image.fill(Qt::transparent);
            paint(image, QRegion(viewport));
            return image;
        };

        renderer.setSelectionGridGuide(selection, color);
        QApplication::processEvents();
        QImage incremental = fresh();
        const auto changeGrid = [&](const QRectF& bounds, const QColor& nextColor) {
            observer.begin();
            renderer.setSelectionGridGuide(bounds, nextColor);
            QApplication::processEvents();
            const QRegion damage = observer.region();
            require(damage != QRegion(viewport), "changing the grid must use a partial repaint");
            paint(incremental, damage);
            require(incremental == fresh(),
                    "grid damage must restore the old strokes and redraw translucent crossings");
            return damage;
        };
        require(changeGrid(selection, color).isEmpty(), "an unchanged grid must not repaint");
        const QRectF moved = selection.translated(3.0, 0.0);
        const QRegion moveDamage = changeGrid(moved, color);
        require(moveDamage.contains(QPoint(43, 5)) && moveDamage.contains(QPoint(46, 5)) &&
                    !moveDamage.contains(QPoint(5, 33)),
                "horizontal grid motion must invalidate just the moved vertical strips");
        const QRectF resized = moved.adjusted(0.25, -0.5, 5.5, 8.25);
        changeGrid(resized, color);
        changeGrid(resized, QColor(0, 255, 0, 204));
        changeGrid(resized, Qt::transparent);
        require(!renderer.guideLinesVisible(), "a zero-alpha grid must leave guides idle");
    }
    canvas.removeEventFilter(&observer);
    canvas.setCustomRenderer(nullptr);
}

void selectionCenterGuideTracksSelectionAndRemainsOverlayOnly() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "selection center guide test needs a stable camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    renderer.setMaskVisible(false);
    renderer.setSelectionBorderVisible(false);
    const QColor guideColor(0x40, 0x96, 0xff);
    renderer.setSelectionCenterGuideLineColor(guideColor);
    renderer.setSelection(QRectF(-10.0, -10.0, 20.0, 20.0), false);
    const QImage first = renderCanvas(canvas);
    require(first.pixelColor(50, 5) == guideColor && first.pixelColor(5, 40) == guideColor,
            "selection center guide must span the full viewport in both axes");

    canvas.show();
    QApplication::processEvents();
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    renderer.setSelection(QRectF(0.0, -10.0, 20.0, 20.0), false);
    QApplication::processEvents();
    const QRegion damage = observer.region();
    require(damage.contains(QPoint(50, 5)) && damage.contains(QPoint(60, 5)),
            "moving the selection must invalidate both old and new full-height guides");
    require(!damage.contains(QPoint(5, 40)),
            "horizontal selection movement must not invalidate the unchanged horizontal guide");
    canvas.removeEventFilter(&observer);
    const QImage moved = renderCanvas(canvas);
    require(moved.pixelColor(50, 5) != guideColor && moved.pixelColor(60, 5) == guideColor,
            "moving the selection must clear the old vertical guide and draw the new one");
    renderer.setSelectionCenterGuideLineColor(Qt::transparent);
    const QImage hidden = renderCanvas(canvas);
    require(hidden.pixelColor(60, 5) != guideColor,
            "transparent selection center guide color must hide the overlay");
    canvas.setCustomRenderer(nullptr);
}

void selectionCenterGuideDamageTracksOnlyVisualChanges() {
    constexpr std::array<qreal, 5> devicePixelRatios{1.0, 1.25, 1.5, 1.75, 2.0};
    for (const qreal devicePixelRatio : devicePixelRatios) {
        SnowCanvasRuntime canvasRuntime;
        SnowCanvasWidget canvas{canvasRuntime};
        canvas.resize(240, 180);
        canvas.setClearBackgroundEnabled(false);
        require(canvas.setViewportCamera(0.0, 0.0, 1.0),
                "selection guide damage test needs a stable camera");
        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        renderer.setSelectionCenterGuideLineColor(QColor(0x40, 0x96, 0xff));
        ScreenshotSelectionVisualState state;
        state.bounds = QRectF(-20.0, -15.0, 40.0, 30.0);
        state.present = true;
        renderer.applySelectionState(state);
        canvas.show();
        QApplication::processEvents();
        CanvasPaintRegionObserver observer;
        canvas.installEventFilter(&observer);

        const auto change = [&](const ScreenshotSelectionVisualState& next) {
            const QImage previous = renderCanvas(canvas, devicePixelRatio);
            observer.begin();
            renderer.applySelectionState(next);
            QApplication::processEvents();
            const QRegion dirty = observer.region();
            const QImage current = renderCanvas(canvas, devicePixelRatio);
            requireChangedPixelsCoveredByDirtyRegion(
                previous, current, dirty,
                "selection guide damage must cover changed pixels at every DPR");
            return dirty;
        };

        state.bounds.translate(0.0, 4.0);
        QRegion dirty = change(state);
        require(dirty.contains(QPoint(5, 90)) && dirty.contains(QPoint(5, 94)) &&
                    !dirty.contains(QPoint(120, 5)),
                "vertical movement must invalidate only the changed horizontal guide");

        state.bounds.translate(4.0, 3.0);
        dirty = change(state);
        require(dirty.contains(QPoint(120, 5)) && dirty.contains(QPoint(124, 5)) &&
                    dirty.contains(QPoint(5, 94)) && dirty.contains(QPoint(5, 97)),
                "diagonal movement must invalidate both old and new guide axes");

        state.bounds.adjust(-2.0, -2.0, 2.0, 2.0);
        dirty = change(state);
        require(!dirty.contains(QPoint(124, 5)) && !dirty.contains(QPoint(5, 97)),
                "resizing around a fixed center must not invalidate guide strips");

        state.bounds.translate(0.25, 0.25);
        dirty = change(state);
        require(!dirty.contains(QPoint(124, 5)) && !dirty.contains(QPoint(5, 97)),
                "same-pixel center movement must not invalidate guide strips");

        state.handlesVisible = true;
        dirty = change(state);
        require(!dirty.contains(QPoint(124, 5)) && !dirty.contains(QPoint(5, 97)),
                "selection appearance changes must not invalidate guide strips");

        state.present = false;
        dirty = change(state);
        require(dirty.contains(QPoint(124, 5)) && dirty.contains(QPoint(5, 97)),
                "hiding a selection must erase both guide axes");
        state.present = true;
        dirty = change(state);
        require(dirty.contains(QPoint(124, 5)) && dirty.contains(QPoint(5, 97)),
                "showing a selection must repaint both guide axes");

        canvas.removeEventFilter(&observer);
        canvas.setCustomRenderer(nullptr);
    }
}

void cursorGuideFollowsCanvasPointerDuringDrawingInput() {
    NoopOverlayEventSink sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.resize(80, 60);
    overlay.show();
    QApplication::processEvents();
    require(canvas->setCanvasTool(SnowCanvasTool::Shape), "activate drawing tool");
    canvas->setInteractionEnabled(true);
    const QColor cursorColor(210, 30, 40);
    overlay.setScreenshotGuideLines(QPointF(10.0, 11.0), cursorColor, Qt::transparent);
    const QImage before = renderCanvas(*canvas);
    QMouseEvent move(QEvent::MouseMove, QPointF(20.0, 21.0), QPointF(20.0, 21.0),
                     QPointF(20.0, 21.0), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &move);
    const QImage after = renderCanvas(*canvas);
    require(imageRectContainsColor(before, QRect(10, 30, 1, 20), cursorColor) &&
                !imageRectContainsColor(after, QRect(10, 30, 1, 20), cursorColor) &&
                imageRectContainsColor(after, QRect(20, 30, 1, 20), cursorColor),
            "the cursor guide must follow drawing pointer moves without taking the gesture");
}

qint64 regionArea(const QRegion& region) {
    qint64 area = 0;
    for (const QRect& rect : region) {
        area += static_cast<qint64>(rect.width()) * rect.height();
    }
    return area;
}

void cursorGuideLineMovementInvalidatesOnlyChangedAxes() {
    const QRect viewport(0, 0, 640, 480);
    const QColor cursorColor(220, 30, 40);
    const QColor monitorColor(30, 80, 220);
    const QRegion horizontalMovementDamage =
        planScreenshotGuideLineDamage(viewport, QPoint(100, 120), cursorColor, monitorColor,
                                      QPoint(104, 120), cursorColor, monitorColor);

    require(!horizontalMovementDamage.isEmpty(),
            "moving a visible cursor guide horizontally should repaint");
    require(horizontalMovementDamage.contains(QPoint(100, 20)) &&
                horizontalMovementDamage.contains(QPoint(104, 20)),
            "horizontal cursor movement must repaint the old and new vertical guides");
    require(!horizontalMovementDamage.contains(QPoint(20, 120)),
            "horizontal cursor movement must not repaint the unchanged horizontal guide");
    require(!horizontalMovementDamage.contains(QPoint(viewport.width() / 2, 20)) &&
                !horizontalMovementDamage.contains(QPoint(20, viewport.height() / 2)),
            "cursor movement must not invalidate unchanged monitor-center guide strips");
    require(regionArea(horizontalMovementDamage) <
                static_cast<qint64>(viewport.width()) * viewport.height() / 20,
            "horizontal cursor movement must repaint only narrow vertical strips");

    const QRegion verticalMovementDamage =
        planScreenshotGuideLineDamage(viewport, QPoint(104, 120), cursorColor, monitorColor,
                                      QPoint(104, 125), cursorColor, monitorColor);

    require(!verticalMovementDamage.isEmpty(),
            "moving a visible cursor guide vertically should repaint");
    require(verticalMovementDamage.contains(QPoint(20, 120)) &&
                verticalMovementDamage.contains(QPoint(20, 125)),
            "vertical cursor movement must repaint the old and new horizontal guides");
    require(!verticalMovementDamage.contains(QPoint(104, 20)),
            "vertical cursor movement must not repaint the unchanged vertical guide");
    require(regionArea(verticalMovementDamage) <
                static_cast<qint64>(viewport.width()) * viewport.height() / 20,
            "vertical cursor movement must repaint only narrow horizontal strips");
}

void hiddenAndSamePixelCursorMovementDoesNotRepaintGuideLines() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(640, 480);
    ScreenshotCanvasRenderer renderer(canvas);
    const QColor cursorColor(220, 30, 40);
    const QColor monitorColor(30, 80, 220);
    renderer.setGuideLines(QPointF(100.1, 120.1), Qt::transparent, monitorColor);
    resetGuideLineRenderDiagnosticsForCurrentThread();
    renderer.setGuideLines(QPointF(420.9, 310.9), Qt::transparent, monitorColor);
    const ScreenshotGuideLineRenderDiagnostics monitorOnlyDiagnostics =
        guideLineRenderDiagnosticsForCurrentThread();
    require(monitorOnlyDiagnostics.updateRequests == 0 &&
                monitorOnlyDiagnostics.requestedDamagePixels == 0,
            "cursor motion must not repaint a monitor-center-only guide");

    renderer.setGuideLines(QPointF(100.1, 120.1), cursorColor, monitorColor);
    resetGuideLineRenderDiagnosticsForCurrentThread();
    renderer.setGuideLines(QPointF(100.9, 120.9), cursorColor, monitorColor);
    const ScreenshotGuideLineRenderDiagnostics samePixelDiagnostics =
        guideLineRenderDiagnosticsForCurrentThread();
    require(samePixelDiagnostics.updateRequests == 0 &&
                samePixelDiagnostics.requestedDamagePixels == 0,
            "subpixel cursor motion within one painted pixel must not repaint guide lines");
}

void cursorGuideLineDamageCoversChangedPixelsAtFractionalDprs() {
    constexpr std::array<qreal, 4> devicePixelRatios{1.0, 1.25, 1.5, 1.75};
    const QColor cursorColor(220, 30, 40);
    const QColor monitorColor(30, 80, 220);

    for (const qreal devicePixelRatio : devicePixelRatios) {
        SnowCanvasRuntime canvasRuntime;
        SnowCanvasWidget canvas{canvasRuntime};
        canvas.resize(240, 180);
        canvas.setClearBackgroundEnabled(false);
        require(canvas.setViewportCamera(0.0, 0.0, 1.0),
                "the fractional-DPR guide test should initialize the camera");

        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        renderer.setGuideLines(QPointF(40.1, 50.1), cursorColor, monitorColor);
        const QImage previous = renderCanvas(canvas, devicePixelRatio);

        renderer.setGuideLines(QPointF(43.8, 54.7), cursorColor, monitorColor);
        const QRegion dirty =
            planScreenshotGuideLineDamage(canvas.rect(), QPoint(40, 50), cursorColor, monitorColor,
                                          QPoint(43, 54), cursorColor, monitorColor);

        require(!dirty.isEmpty(), "fractional-DPR cursor guide movement should request damage");
        const QImage next = renderCanvas(canvas, devicePixelRatio);
        requireChangedPixelsCoveredByDirtyRegion(
            previous, next, dirty, "fractional-DPR guide damage must cover every changed pixel");
        canvas.setCustomRenderer(nullptr);
    }
}

void colorPickerCenterGuidesLeaveTheSampleUntouched() {
    QImage image(25, 25, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    const QRectF preview(0.0, 0.0, 25.0, 25.0);
    const QRect samplePixels(10, 10, 5, 5);
    const QColor guideColor(35, 190, 90);
    {
        QPainter painter(&image);
        paintScreenshotColorPickerCenterGuideLines(painter, preview, QRectF(samplePixels),
                                                   guideColor);
    }

    require(imageRectContainsColor(image, QRect(0, 0, 25, 10), guideColor) &&
                imageRectContainsColor(image, QRect(0, 15, 25, 10), guideColor) &&
                imageRectContainsColor(image, QRect(0, 0, 10, 25), guideColor) &&
                imageRectContainsColor(image, QRect(15, 0, 10, 25), guideColor),
            "the picker center guide must paint all four surrounding segments");
    for (int y = samplePixels.top(); y <= samplePixels.bottom(); ++y) {
        for (int x = samplePixels.left(); x <= samplePixels.right(); ++x) {
            require(image.pixelColor(x, y).alpha() == 0,
                    "picker center guides must not cover the sampled pixels");
        }
    }
}

void onlyTheInputOverlayOwnsGuideLines() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime firstCanvasRuntime;
    auto* firstCanvas = new SnowCanvasWidget(firstCanvasRuntime);
    SnowCanvasRuntime secondCanvasRuntime;
    auto* secondCanvas = new SnowCanvasWidget(secondCanvasRuntime);
    ScreenshotOverlayWindow firstOverlay(eventSink, firstCanvas);
    ScreenshotOverlayWindow secondOverlay(eventSink, secondCanvas);

    CapturedDisplayModel firstDisplay;
    firstDisplay.active = true;
    CapturedDisplayModel secondDisplay;
    secondDisplay.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(firstDisplay, &firstOverlay);
    displays.appendDisplay(secondDisplay, &secondOverlay);

    ScreenshotOverlayCanvasPresenter presenter({});
    auto* firstRenderer = firstOverlay.screenshotRendererForTesting();
    auto* secondRenderer = secondOverlay.screenshotRendererForTesting();
    require(firstRenderer != nullptr && secondRenderer != nullptr,
            "the guide ownership test requires both overlay renderers");

    presenter.updateGuideLines(displays, &firstOverlay, QPointF(12.0, 14.0), true,
                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "only the overlay receiving selection input may own guide lines");

    presenter.updateGuideLines(displays, &secondOverlay, QPointF(4.0, 6.0), true,
                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(!firstRenderer->guideLinesVisible() && secondRenderer->guideLinesVisible(),
            "guide ownership must move with the input overlay");

    presenter.updateGuideLines(displays, &secondOverlay, QPointF(4.0, 6.0), false,
                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(!firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "guide lines must clear outside smart and manual selection");

    presenter.updateGuideLines(displays, &firstOverlay, QPointF(12.0, 14.0), true,
                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "both configured guides must reappear on the active overlay after visibility returns");
    presenter.updateGuideLines(displays, &secondOverlay, QPointF(4.0, 6.0), false,
                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(!firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "hidden guide state must persist while the cursor moves to another overlay");

    presenter.updateGuideLines(displays, &firstOverlay, QPointF(12.0, 14.0), true, Qt::transparent,
                               Qt::transparent);
    require(!firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "transparent configured colors must keep every overlay guide-free");

    firstOverlay.setScreenshotSelection(QRectF(-10.0, -10.0, 40.0, 40.0), false, 0);
    secondOverlay.setScreenshotSelection(QRectF(-10.0, -10.0, 40.0, 40.0), false, 0);
    require(firstCanvas->setCanvasTool(SnowCanvasTool::Select), "activate Move tool");
    presenter.updateGuideLines(displays, &firstOverlay, QPointF(12.0, 14.0), true, Qt::transparent,
                               Qt::transparent, QColor(0x40, 0x96, 0xff));
    require(firstRenderer->guideLinesVisible() && secondRenderer->guideLinesVisible(),
            "selection-center guides must remain on affected overlays with Move active");
    presenter.updateGuideLines(displays, &firstOverlay, QPointF(12.0, 14.0), false, Qt::transparent,
                               Qt::transparent, QColor(0x40, 0x96, 0xff));
    require(!firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "hiding guides must clear selection-center lines on every overlay");
}

void guideLinesInitializeFromGlobalCursorPosition() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime firstCanvasRuntime;
    auto* firstCanvas = new SnowCanvasWidget(firstCanvasRuntime);
    SnowCanvasRuntime secondCanvasRuntime;
    auto* secondCanvas = new SnowCanvasWidget(secondCanvasRuntime);
    ScreenshotOverlayWindow firstOverlay(eventSink, firstCanvas);
    ScreenshotOverlayWindow secondOverlay(eventSink, secondCanvas);

    CapturedDisplayModel firstDisplay;
    firstDisplay.active = true;
    firstDisplay.logicalRect = QRect(100, 100, 80, 60);
    CapturedDisplayModel secondDisplay;
    secondDisplay.active = true;
    secondDisplay.logicalRect = QRect(180, 100, 80, 60);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(firstDisplay, &firstOverlay);
    displays.appendDisplay(secondDisplay, &secondOverlay);
    firstOverlay.setGeometry(firstDisplay.logicalRect);
    secondOverlay.setGeometry(secondDisplay.logicalRect);

    ScreenshotOverlayCanvasPresenter presenter({});
    auto* firstRenderer = firstOverlay.screenshotRendererForTesting();
    auto* secondRenderer = secondOverlay.screenshotRendererForTesting();
    require(firstRenderer != nullptr && secondRenderer != nullptr,
            "the initial guide test requires both overlay renderers");

    presenter.updateGuideLinesAtGlobalPosition(displays, QPoint(112, 114), true,
                                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "initial guide synchronization should choose the overlay under the cursor");

    presenter.updateGuideLinesAtGlobalPosition(displays, QPoint(192, 124), true,
                                               QColor(220, 30, 40), QColor(30, 80, 220));
    require(!firstRenderer->guideLinesVisible() && secondRenderer->guideLinesVisible(),
            "initial guide synchronization should use the cursor's current display");

    presenter.updateGuideLinesAtGlobalPosition(displays, QPoint(20, 20), true, QColor(220, 30, 40),
                                               QColor(30, 80, 220));
    require(!firstRenderer->guideLinesVisible() && !secondRenderer->guideLinesVisible(),
            "initial guide synchronization should clear guides outside captured displays");
}

void rendererCoversTheWidgetRectOnceAScreenshotFillsTheViewport() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(96, 72);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "coverage test should initialize a 1:1 screenshot camera");

    ScreenshotCanvasRenderer renderer(canvas);
    require(!renderer.coversWidgetRect(canvas.rect()),
            "an empty renderer must not claim to cover the viewport");

    QImage screenshot(96, 72, QImage::Format_RGBA8888);
    screenshot.fill(QColor(12, 34, 56));
    renderer.setImage(screenshot, QRectF(-48.0, -36.0, 96.0, 72.0));
    require(renderer.coversWidgetRect(canvas.rect()),
            "a 1:1 screenshot must cover every canvas pixel");
    require(!renderer.coversWidgetRect(QRect(-4, 0, 12, 12)),
            "coverage must not extend outside the canvas widget");

    renderer.setImage(screenshot, QRectF(-20.0, -10.0, 40.0, 20.0));
    require(!renderer.coversWidgetRect(canvas.rect()),
            "a screenshot that does not fill the viewport must not claim coverage");

    renderer.setImage(screenshot, QRectF(-48.0, -36.0, 96.0, 72.0));
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::PinnedResult);
    require(renderer.coversWidgetRect(canvas.rect()),
            "pinned-result mode Source-fills the viewport before the image blit");

    renderer.reset();
    require(!renderer.coversWidgetRect(canvas.rect()), "resetting the renderer must drop coverage");
}

void rendererCoveragePreservesAlphaAndDisplayGaps() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(96, 72);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "initialize coverage camera");
    ScreenshotCanvasRenderer renderer(canvas);
    const QRectF full(-48.0, -36.0, 96.0, 72.0);
    QImage opaque(96, 72, QImage::Format_RGBA8888);
    opaque.fill(QColor(12, 34, 56));
    QImage transparent = opaque;
    transparent.setPixelColor(42, 36, QColor(12, 34, 56, 0));

    renderer.setImage(transparent, full);
    require(!renderer.coversWidgetRect(canvas.rect()),
            "a restored image's alpha must retain the parent and canvas clears");
    renderer.setImageViewportPhysicalSize(opaque.size());
    require(!renderer.coversWidgetRect(canvas.rect()),
            "physical viewport sizing must not override the image's alpha");
    renderer.setImageViewportPhysicalSize({});

    const auto layer = [&](const QRectF& destination) {
        return ScreenshotImageLayer{opaque, full, destination};
    };
    renderer.setImageSource(
        ScreenshotImageSource::fromLayers({layer(full), ScreenshotImageLayer{}}));
    require(
        !renderer.coversWidgetRect(canvas.rect()),
        "an invalid sibling layer makes the entire source unpaintable and cannot prove coverage");

    const QRectF left(-48.0, -36.0, 48.0, 72.0);
    const QRectF right(0.0, -36.0, 48.0, 72.0);
    renderer.setImageSource(ScreenshotImageSource::fromLayers({layer(left), layer(right)}));
    require(renderer.coversWidgetRect(canvas.rect()),
            "adjacent opaque display layers must jointly replace the full viewport");
    require(renderer.coversWidgetRect(QRect(20, 20, 40, 30)),
            "opaque display coverage must also support damage crossing the seam");

    ScreenshotImageLayer cursor{transparent, full, full};
    cursor.smartEraseSource = false;
    renderer.setImageSource(ScreenshotImageSource::fromLayers({layer(left), layer(right), cursor}));
    require(renderer.coversWidgetRect(canvas.rect()),
            "alpha cursor layers over an opaque base cannot introduce uncovered pixels");

    renderer.setImageSource(
        ScreenshotImageSource::fromLayers({layer(left), layer(QRectF(1.0, -36.0, 47.0, 72.0))}));
    require(!renderer.coversWidgetRect(canvas.rect()),
            "a gap between display layers must remain uncovered");
    require(renderer.coversWidgetRect(QRect(10, 10, 20, 20)),
            "damage confined to a covering display must still skip clearing");
    require(!renderer.coversWidgetRect(QRect(47, 10, 3, 20)),
            "damage across a display gap must retain clearing");

    renderer.setImageSource(ScreenshotImageSource::fromLayers(
        {layer(QRectF(-48.0, -36.0, 48.25, 72.0)), layer(QRectF(0.5, -36.0, 47.5, 72.0))}));
    require(!renderer.coversWidgetRect(canvas.rect()),
            "outward rounding must not hide a fractional display gap");

    renderer.setImageSource(ScreenshotImageSource::fromLayers({layer(left), layer(right)}));
    require(canvas.setViewportCamera(0.0, 0.0, 0.5), "zoom out coverage camera");
    require(!renderer.coversWidgetRect(canvas.rect()),
            "camera changes must invalidate mapped opaque coverage");
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "restore coverage camera");
    require(renderer.coversWidgetRect(canvas.rect()),
            "restoring the camera must restore opaque coverage");
    renderer.reset();
    require(!renderer.coversWidgetRect(canvas.rect()),
            "capture teardown must release cached layered coverage");
}

void overlayPaintSkipsRedundantTransparentClearWhenRendererCoversTheRect() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(96, 72);
    overlay.show();
    QApplication::processEvents();
    require(canvas->setViewportCamera(0.0, 0.0, 1.0),
            "the overlay coverage test should initialize a 1:1 screenshot camera");

    QImage screenshot(96, 72, QImage::Format_RGBA8888);
    screenshot.fill(QColor(12, 34, 56));
    overlay.setScreenshotImage(screenshot, QRectF(-48.0, -36.0, 96.0, 72.0));
    overlay.setScreenshotMaskVisible(true);

    const quint64 coveredClearsBefore = overlay.transparentClearCountForTesting();
    overlay.repaint();
    require(overlay.transparentClearCountForTesting() == coveredClearsBefore,
            "a covering screenshot blit must not Source-clear the translucent overlay first");

    QImage rendered(overlay.size(), QImage::Format_ARGB32_Premultiplied);
    rendered.fill(QColor(255, 0, 255));
    {
        QPainter painter(&rendered);
        overlay.render(&painter);
    }
    require(rendered.pixelColor(8, 8) != QColor(255, 0, 255),
            "skipping the parent clear must still let the canvas cover the overlay");

    // Model the extra input row used on Cocoa, including on the offscreen platform.
    // Render just the parent so a later canvas blit cannot hide a redundant clear.
    overlay.layout()->setContentsMargins(0, 1, 0, 0);
    overlay.resize(96, 73);
    overlay.layout()->activate();
    require(canvas->geometry() == QRect(0, 1, 96, 72), "the input margin must surround the image");
    const auto parentPixels = [&] {
        QImage pixels(overlay.size(), QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::magenta);
        overlay.render(&pixels, {}, {}, QWidget::DrawWindowBackground);
        return pixels;
    };
    const QImage covered = parentPixels();
    require(covered.pixelColor(8, 0).alpha() == 0 && covered.pixelColor(8, 1) == Qt::magenta &&
                covered.pixelColor(95, 72) == Qt::magenta,
            "only the uncovered margin should be cleared around an opaque canvas");

    overlay.setScreenshotImage(screenshot, QRectF(-48.0, -36.0, 80.0, 72.0));
    const QImage partial = parentPixels();
    require(partial.pixelColor(8, 0).alpha() == 0 && partial.pixelColor(95, 72).alpha() == 0,
            "a gap beside the image and the input margin must both be transparent");

    overlay.resetScreenshotRendering();
    const quint64 uncoveredClearsBefore = overlay.transparentClearCountForTesting();
    overlay.repaint();
    require(overlay.transparentClearCountForTesting() > uncoveredClearsBefore,
            "an empty translucent overlay must still Source-clear its backing store");
}

void screenshotImageMaskAndSelectionRenderInTheirOwnedPasses() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    require(renderer.renderMode() == ScreenshotCanvasRenderer::RenderMode::Standard,
            "standard rendering should be the default");

    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-40.0, -40.0, 80.0, 80.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(20.0, 20.0, -40.0, -40.0), false);

    require(renderer.maskVisible(), "mask state should live in snow_shot");
    require(renderer.hasSelection(), "selection state should live in snow_shot");
    require(renderer.selection() == QRectF(-20.0, -20.0, 40.0, 40.0),
            "selection should be normalized");
    require(!renderer.selectionHandlesVisible(), "selection handle visibility should be retained");

    const QImage output = renderCanvas(canvas);
    const QColor outside = output.pixelColor(5, 5);
    const QColor inside = output.pixelColor(40, 40);
    require(outside.blue() < inside.blue() && outside.red() == 0,
            "mask should dim the screenshot outside the selection");
    require(inside == QColor(0, 80, 240),
            "selection hole should reveal the original screenshot image");
    require(output.pixelColor(20, 40).blue() > 150,
            "selection border should render over the screenshot and mask");

    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    require(renderer.renderMode() == ScreenshotCanvasRenderer::RenderMode::ScrollingCapture,
            "scrolling capture rendering should be selectable");
    const QImage scrollingOutput = renderCanvas(canvas);
    require(scrollingOutput.pixelColor(5, 5) == QColor(0, 0, 0, 128),
            "scrolling capture should retain only the dim mask outside the selection");
    require(scrollingOutput.pixelColor(40, 40).alpha() == 0,
            "scrolling capture should expose a transparent selection hole");
    require(scrollingOutput.pixelColor(19, 40) == QColor(0x40, 0x96, 0xff) &&
                scrollingOutput.pixelColor(20, 40).alpha() == 0,
            "the scrolling border must end at the first transparent pixel");
    require(renderer.hasSelection(), "scrolling capture should retain selection state");

    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::Standard);
    require(renderCanvas(canvas) == output,
            "standard rendering should restore the retained screenshot presentation");

    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    renderer.reset();
    require(renderer.renderMode() == ScreenshotCanvasRenderer::RenderMode::Standard,
            "reset should restore standard rendering");
    require(!renderer.maskVisible(), "reset should clear mask state");
    require(!renderer.hasSelection(), "reset should clear selection state");
    canvas.setCustomRenderer(nullptr);
}

void selectionBorderAndHandlesFollowTheConfiguredColor() {
    auto& themeManager = adqt::theme::ThemeManager::instance();
    const auto originalConfig = themeManager.config();
    auto themedConfig = originalConfig;
    themedConfig.primary = QColor(96, 128, 16);
    themeManager.setConfig(themedConfig);
    const QColor primary = themeManager.resolveTheme().colorPrimary;
    const QColor borderColor(184, 28, 136);
    require(primary.isValid() && primary != borderColor && primary != QColor(0, 80, 240),
            "the configured selection test requires a distinctive theme primary color");

    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "the configured selection test should initialize the camera");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-40.0, -40.0, 80.0, 80.0));
    renderer.setSelection(QRectF(-20.0, -20.0, 40.0, 40.0));

    const QImage themedOutput = renderCanvas(canvas);
    require(themedOutput.pixelColor(20, 40) == QColor(0x40, 0x96, 0xff),
            "the selection border must default to the configured border color, not the theme");

    renderer.setSelectionBorderColor(borderColor);
    const QImage output = renderCanvas(canvas);
    require(output.pixelColor(20, 40) == borderColor,
            "the selection border must paint the configured color on its left edge");
    require(output.pixelColor(40, 20) == borderColor,
            "the selection border must paint the configured color on its top edge");
    require(output.pixelColor(20, 20) == borderColor,
            "the selection corner handle must paint the configured color");
    require(output.pixelColor(40, 40) == QColor(0, 80, 240),
            "the configured border must leave the selection interior untouched");
    require(output.pixelColor(20, 40) != primary,
            "the selection border must not follow the theme primary color");

    renderer.setSelectionBorderColor(QColor());
    require(renderCanvas(canvas).pixelColor(20, 40) == QColor(0x40, 0x96, 0xff),
            "an invalid configured border color must fall back to the default border color");

    themeManager.setConfig(originalConfig);
    canvas.setCustomRenderer(nullptr);
}

void scrollingResultPreviewPreservesSourcePixelsAcrossDisplayDprs() {
    const QRectF selection(-40, -30, 80, 60);
    QImage source(80, 60, QImage::Format_RGBA8888);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            source.setPixelColor(
                x, y, QColor((x * 11 + y * 7) % 256, (x * 23 + 31) % 256, (y * 17 + 47) % 256));
        }
    }
    QImage desktop(source.size(), QImage::Format_RGBA8888);
    desktop.fill(QColor(12, 34, 56));
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setImage(desktop, selection);
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    renderer.setScrollingResultPreview(source, selection);
    require(renderer.hasScrollingResultPreview(), "scrolling preview should retain its image");
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        for (int display = 0; display < 2; ++display) {
            QImage output(40, 60, QImage::Format_RGBA8888);
            output.setDevicePixelRatio(dpr);
            output.fill(Qt::transparent);
            const QRect viewport(0, 0, qCeil(40 / dpr), qCeil(60 / dpr));
            const QTransform transform(1 / dpr, 0, 0, 1 / dpr, (display == 0 ? 40 : 0) / dpr,
                                       30 / dpr);
            const SnowCanvasRenderContext context{viewport, QRegion(viewport), transform, dpr};
            QPainter painter(&output);
            renderer.renderBeforeCanvas(painter, context);
            renderer.renderAfterCanvas(painter, context);
            painter.end();
            for (int y = 0; y < output.height(); ++y) {
                for (int x = 0; x < output.width(); ++x) {
                    require(output.pixel(x, y) == source.pixel(x + display * 40, y),
                            "scrolling previews must preserve source pixels across display DPI");
                }
            }
            renderer.clearScrollingResultPreview();
            QPainter clearing(&output);
            renderer.renderBeforeCanvas(clearing, context);
            clearing.end();
            require(output.pixelColor(0, 0).alpha() == 0 && output.pixelColor(39, 59).alpha() == 0,
                    "clearing the scrolling preview must restore transparency");
            renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::Standard);
            QPainter restored(&output);
            renderer.renderBeforeCanvas(restored, context);
            restored.end();
            require(output.pixelColor(20, 30) == QColor(12, 34, 56),
                    "previewing must preserve the original captured desktop image");
            renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
            renderer.setScrollingResultPreview(source, selection);
        }
    }
    renderer.setScrollingResultPreview({}, selection);
    require(!renderer.hasScrollingResultPreview(), "empty preview images must clear the preview");
    renderer.setScrollingResultPreview(source, selection);
    renderer.reset();
    require(!renderer.hasScrollingResultPreview(), "reset must discard the scrolling preview");
}

void scrollingCropGuidesTrackTrimAcrossDisplayDprs() {
    const QRectF selection(-40, -30, 80, 60);
    QImage source(80, 60, QImage::Format_RGBA8888);
    source.fill(QColor(13, 57, 91));
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < source.width(); ++x)
            source.setPixelColor(x, y, Qt::black);
    }
    const QImage original = source;
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
    for (const auto mode : {ScreenshotScrollingRecognitionMode::Vertical,
                            ScreenshotScrollingRecognitionMode::Horizontal}) {
        const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
        // Exercise an odd capture extent on each axis while keeping the display split fixed.
        const QImage preview = source.copy(0, 0, horizontal ? 79 : 80, horizontal ? 60 : 59);
        const QRectF target(selection.topLeft(), QSizeF(preview.size()));
        const int extent = horizontal ? preview.width() : preview.height();
        const QRect sourceViewport =
            preview.rect().translated(horizontal ? QPoint(100, 0) : QPoint(0, 100));
        const QSize resultSize =
            horizontal ? QSize(400, preview.height()) : QSize(preview.width(), 400);
        const auto cropGuides = [&](ScreenshotScrollingTrimRange trim,
                                    std::optional<int> draggedBoundary = std::nullopt) {
            return ScreenshotScrollingCropGuides::forPreview(mode, sourceViewport, resultSize, trim,
                                                             draggedBoundary);
        };
        for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
            for (int display = 0; display < 2; ++display) {
                const int offset = display * 40;
                const QSize pixelSize(std::min(40, preview.width() - offset), preview.height());
                const QRect viewport(0, 0, qCeil(pixelSize.width() / dpr),
                                     qCeil(pixelSize.height() / dpr));
                const QTransform transform(1 / dpr, 0, 0, 1 / dpr, (40 - offset) / dpr, 30 / dpr);
                const SnowCanvasRenderContext context{viewport, QRegion(viewport), transform, dpr};
                const auto paint = [&] {
                    QImage output(pixelSize, QImage::Format_RGBA8888);
                    output.setDevicePixelRatio(dpr);
                    output.fill(Qt::transparent);
                    QPainter painter(&output);
                    renderer.renderBeforeCanvas(painter, context);
                    renderer.renderAfterCanvas(painter, context);
                    painter.end();
                    output.setDevicePixelRatio(1.0);
                    return output;
                };
                const auto expectGuides = [&](const ScreenshotScrollingCropGuides& guides,
                                              int first, int second = -1) {
                    renderer.setScrollingResultPreview(preview, target, guides);
                    const QImage output = paint();
                    for (int y = 0; y < output.height(); ++y) {
                        for (int x = 0; x < output.width(); ++x) {
                            const int sourceX = x + offset;
                            const int position = horizontal ? sourceX : y;
                            const bool onGuide = position == first || position == second;
                            const QColor expected =
                                onGuide ? QColor(Qt::red) : preview.pixelColor(sourceX, y);
                            if (output.pixelColor(x, y) != expected) {
                                std::cerr << "Crop guide mismatch at " << sourceX << ", " << y
                                          << " with DPR " << dpr << " and axis " << horizontal
                                          << " (expected guide positions " << first << ", "
                                          << second << ")\n";
                                require(
                                    false,
                                    "crop guides must mark visible trim boundaries at one pixel");
                            }
                        }
                    }
                };
                const int head = extent / 4 - 1;
                const int tail = 3 * extent / 4 + 1;
                const ScreenshotScrollingTrimRange trim{100 + head, 100 + tail};
                const int draggedBoundary = 100 + extent / 2;
                expectGuides(cropGuides({draggedBoundary, trim.bottom}, draggedBoundary),
                             extent / 2);
                expectGuides(cropGuides(trim), head, tail);
                expectGuides(cropGuides({0, 100}), 0);
                expectGuides(cropGuides({100 + extent, 400}), extent - 1);
                expectGuides(cropGuides({1, 99}), -1);
                expectGuides(ScreenshotScrollingCropGuides::forPreview(mode, preview.rect(),
                                                                       preview.size(), {0, extent}),
                             -1);
                renderer.setScrollingResultPreview(preview, target, cropGuides(trim));
                renderer.clearScrollingResultPreview();
                require(paint().pixelColor(0, 30).alpha() == 0,
                        "clearing crop preview must remove its image and guides");
                renderer.setScrollingResultPreview(preview, target, cropGuides(trim));
                renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::Standard);
                renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
                renderer.setScrollingResultPreview(preview, target);
                require(paint() == preview.copy(QRect(QPoint(offset, 0), pixelSize)),
                        "leaving scrolling mode must discard the previous crop guide");
            }
        }
    }
    require(source == original, "the crop guide must not change the stitched source pixels");
}

void overlayWatermarkRendersOnlyInsideScreenshotSelection() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(120, 100);
    overlay.show();
    QApplication::processEvents();
    require(canvas->setViewportCamera(0.0, 0.0, 1.0),
            "the watermark area test should initialize the camera");

    SnowCanvasWatermarkConfig config;
    config.text = QStringLiteral("AREA");
    config.color = Qt::white;
    config.fontSize = 18.0;
    config.angle = 0.0;
    config.gap = 10.0;
    config.opacity = 1.0;
    require(canvas->setCanvasWatermarkConfig(config),
            "the watermark area test should configure a visible watermark");
    const QRectF selection(-30.0, -20.0, 60.0, 40.0);
    overlay.setScreenshotSelection(selection, false, 0);
    overlay.setScreenshotSelectionBorderVisible(false);
    require(canvas->decorationRenderAreas().watermark == selection,
            "the screenshot overlay should bind the watermark area to its selection");

    const QImage selectedOutput = renderCanvas(*canvas);
    const QRect selectionView = canvas->viewRectForCanvasRect(selection);
    bool visibleInside = false;
    for (int y = 0; y < selectedOutput.height(); ++y) {
        for (int x = 0; x < selectedOutput.width(); ++x) {
            const bool visible = selectedOutput.pixelColor(x, y).alpha() > 0;
            if (selectionView.contains(x, y)) {
                visibleInside = visibleInside || visible;
            } else {
                require(!visible,
                        "the overlay watermark must not render outside the screenshot selection");
            }
        }
    }
    require(visibleInside,
            "the overlay watermark should remain visible inside the screenshot selection");

    overlay.clearScreenshotSelection();
    require(canvas->decorationRenderAreas().watermark == QRectF(),
            "an overlay without a selection should retain an explicitly empty watermark area");
    const QImage clearedOutput = renderCanvas(*canvas);
    for (int y = 0; y < clearedOutput.height(); ++y) {
        for (int x = 0; x < clearedOutput.width(); ++x) {
            require(clearedOutput.pixelColor(x, y).alpha() == 0,
                    "an overlay without a selection must render no watermark");
        }
    }
}

void reusedRendererReplacesScreenshotImage() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QRectF canvasRect(-40.0, -40.0, 80.0, 80.0);

    QImage firstScreenshot(80, 80, QImage::Format_RGBA8888);
    firstScreenshot.fill(QColor(210, 30, 20));
    renderer.setImage(std::move(firstScreenshot), canvasRect);
    require(renderCanvas(canvas).pixelColor(40, 40) == QColor(210, 30, 20),
            "the first screenshot should be rendered");

    QImage secondScreenshot(80, 80, QImage::Format_RGBA8888);
    secondScreenshot.fill(QColor(20, 170, 70));
    renderer.setImage(std::move(secondScreenshot), canvasRect);
    require(renderCanvas(canvas).pixelColor(40, 40) == QColor(20, 170, 70),
            "reusing an overlay must replace the prior screenshot");
    canvas.setCustomRenderer(nullptr);
}

void bgraScreenshotImagesRenderWithCorrectColors() {
#if defined(Q_OS_WIN) || defined(_WIN32)
    QImage source(2, 1, QImage::Format_ARGB32);
    auto* pixels = source.bits();
    pixels[0] = 0;
    pixels[1] = 0;
    pixels[2] = 255;
    pixels[3] = 255;
    pixels[4] = 255;
    pixels[5] = 0;
    pixels[6] = 0;
    pixels[7] = 255;

    const QImage rendered =
        renderMaterializedImage(source, source.size(), QRegion(source.rect()), Qt::transparent);
    require(rendered.pixelColor(0, 0) == QColor(255, 0, 0, 255) &&
                rendered.pixelColor(1, 0) == QColor(0, 0, 255, 255),
            "BGRA screenshot pixels should render with their original colors");

    QImage rgb32(source.constBits(), source.width(), source.height(), source.bytesPerLine(),
                 QImage::Format_RGB32);
    require(!rgb32.hasAlphaChannel(),
            "opaque BGRA screenshot frames tagged as RGB32 must not report an alpha channel");
    const QImage renderedRgb32 =
        renderMaterializedImage(rgb32, rgb32.size(), QRegion(rgb32.rect()), Qt::transparent);
    require(renderedRgb32 == rendered,
            "opaque RGB32 screenshot pixels must blit to the same colors as ARGB32");
#endif
}

void borderPreviewUsesSolidExteriorAndInvalidatesTypeChanges() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(40, 40, 1), "border preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(80, 80, QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(0, 80, 240));
    renderer.setImage(capture, capture.rect());
    renderer.setMaskVisible(true);
    for (qreal dpr : {1.0, 1.25, 2.0}) {
        ScreenshotSelectionVisualState state;
        state.present = true;
        state.bounds = QRect(20, 20, 40, 40);
        state.toolbarHovered = true;
        state.effectWidth = 4;
        state.effectColor = Qt::red;
        renderer.applySelectionState(state);
        const auto shadow = renderCanvas(canvas, dpr);
        const auto previous = state;
        state.borderType = ScreenshotSelectionBorderType::Border;
        renderer.applySelectionState(state);
        const auto border = renderCanvas(canvas, dpr);
        require(border.pixelColor(qRound(17 * dpr), qRound(40 * dpr)) == QColor(Qt::red) &&
                    border.pixelColor(qRound(21 * dpr), qRound(40 * dpr)) == QColor(0, 80, 240),
                "border preview is solid outside and preserves selected pixels at every DPR");
        const auto damage = planScreenshotSelectionDamage(previous, state, canvas.rect(),
                                                          canvas.canvasToViewTransform(), true);
        requireChangedPixelsCoveredByDirtyRegion(
            shadow, border, damage, "changing only effect type must invalidate its entire rim");
        if (dpr == 1) {
            ScreenshotResultStyle style;
            style.borderType = ScreenshotSelectionBorderType::Border;
            style.borderWidth = 4;
            style.borderColor = Qt::red;
            const auto exported =
                ScreenshotResultCompositor::compose(capture.copy(20, 20, 40, 40), style);
            // Round exterior joins leave transparent corner pixels. Preview shows
            // those pixels over the same checkerboard as any other transparent result.
            QImage expected(canvas.size(), exported.format());
            expected.fill(Qt::transparent);
            {
                QPainter painter(&expected);
                painter.drawImage(QPoint(16, 16), exported);
                painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
                painter.fillRect(canvas.rect(), adqt::widgets::themedCheckerboardBrush(&canvas));
            }
            require(border.copy(16, 16, 48, 48).convertToFormat(expected.format()) ==
                        expected.copy(16, 16, 48, 48),
                    "selection preview must match the exported border over its transparency grid");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void offsetPreviewMatchesExportAndRepaintsBothFootprints() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(50, 50, 1), "offset preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(0, 80, 240));
    renderer.setImage(capture, capture.rect());
    renderer.setMaskVisible(true);
    const QRect selection(30, 30, 40, 40);
    for (const auto type :
         {ScreenshotSelectionBorderType::Shadow, ScreenshotSelectionBorderType::Border}) {
        ScreenshotSelectionVisualState state;
        state.present = true;
        state.bounds = selection;
        // The editor trigger can keep its selection outline and handles over the effect.
        // Compare the underlying preview independently of those editing controls.
        state.borderVisible = false;
        state.handlesVisible = false;
        state.borderType = type;
        state.effectWidth = 4;
        state.effectColor = Qt::red;
        renderer.applySelectionState(state);
        const auto idle = renderCanvas(canvas);
        const auto hidden = state;
        state.effectOffset = QPoint(12, -7);
        renderer.applySelectionState(state);
        require(planScreenshotSelectionDamage(hidden, state, canvas.rect(),
                                              canvas.canvasToViewTransform(), true)
                    .isEmpty(),
                "editing an invisible effect offset requires no repaint");
        require(renderCanvas(canvas) == idle, "an offset must not activate the preview");
        for (bool hover : {true, false}) {
            state.toolbarHovered = hover;
            state.effectPreviewVisible = !hover;
            renderer.applySelectionState(state);
            const auto before = renderCanvas(canvas);
            const auto previous = state;
            state.effectOffset = -state.effectOffset;
            renderer.applySelectionState(state);
            const auto preview = renderCanvas(canvas);
            const auto damage = planScreenshotSelectionDamage(previous, state, canvas.rect(),
                                                              canvas.canvasToViewTransform(), true);
            requireChangedPixelsCoveredByDirtyRegion(
                before, preview, damage,
                "changing offset must remove the previous effect and repaint the new one");

            ScreenshotResultStyle style;
            style.borderType = type;
            style.shadowWidth = style.borderWidth = state.effectWidth;
            style.shadowColor = style.borderColor = state.effectColor;
            style.shadowOffset = style.borderOffset = state.effectOffset;
            const auto exported =
                ScreenshotResultCompositor::compose(capture.copy(selection), style);
            const auto footprint = state.previewBounds().toRect();
            require(footprint.size() == exported.size(), "preview and export use the same padding");
            QImage expected(canvas.size(), exported.format());
            expected.fill(Qt::transparent);
            {
                QPainter painter(&expected);
                painter.drawImage(footprint.topLeft(), exported);
                painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
                painter.fillRect(canvas.rect(), adqt::widgets::themedCheckerboardBrush(&canvas));
            }
            require(
                preview.copy(footprint).convertToFormat(expected.format()) ==
                    expected.copy(footprint),
                "both preview triggers must show the shifted export over the transparency grid");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void hoveredSelectionToolbarHidesBorderAndRendersShadowPreview() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QColor screenshotColor(0, 80, 240);
    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(screenshotColor);
    renderer.setImage(std::move(screenshot), QRectF(-40.0, -40.0, 80.0, 80.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(-20.0, -20.0, 40.0, 40.0), true, 10, 4, QColor(0x59, 0x59, 0x59));

    const QImage bordered = renderCanvas(canvas);
    require(bordered.pixelColor(20, 40) != screenshotColor,
            "a normal selection should render its border");

    renderer.setSelectionToolbarHovered(true);
    require(renderer.selectionToolbarHovered(),
            "toolbar hover state should be retained by the renderer");
    require(renderer.selectionEffectWidth() == 4,
            "selection shadow width should be retained by the renderer");

    const QImage preview = renderCanvas(canvas);
    const QImage tile = adqt::widgets::themedCheckerboardTile(&canvas);
    const QColor checkerLight = tile.pixelColor(0, 7);
    const QColor checkerDark = tile.pixelColor(7, 7);
    require(preview.pixelColor(20, 40) == screenshotColor,
            "hovering the selection toolbar should hide the selection border");
    require(preview.pixelColor(17, 17) == checkerLight || preview.pixelColor(17, 17) == checkerDark,
            "the expanded shadow area should match the color picker checkerboard");

    const QColor shadow = preview.pixelColor(19, 26);
    require(shadow != checkerLight && shadow != checkerDark,
            "the shadow should composite over the transparency checkerboard");
    require(preview.pixelColor(12, 40).blue() < shadow.blue(),
            "pixels beyond the expanded mask should remain dimmed");

    auto& themeManager = adqt::theme::ThemeManager::instance();
    const auto originalScheme = themeManager.config().scheme;
    themeManager.setColorScheme(adqt::theme::ThemeScheme::Dark);
    const QImage darkTile = adqt::widgets::themedCheckerboardTile(&canvas);
    const QImage darkPreview = renderCanvas(canvas);
    require(darkPreview.pixelColor(17, 17) == darkTile.pixelColor(0, 7) ||
                darkPreview.pixelColor(17, 17) == darkTile.pixelColor(7, 7),
            "rounded shadow preview must use the dark checkerboard");
    require(darkPreview.pixelColor(17, 17).lightness() < preview.pixelColor(17, 17).lightness(),
            "dark rounded shadow preview must be darker than light preview");
    themeManager.setColorScheme(originalScheme);

    renderer.setSelectionToolbarHovered(false);
    require(!renderer.selectionToolbarHovered(),
            "leaving the selection toolbar should clear the hover state");
    require(renderCanvas(canvas).pixelColor(20, 40) != screenshotColor,
            "leaving the selection toolbar should restore the selection border");
    canvas.setCustomRenderer(nullptr);
}

void roundedSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(120, 120);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QColor screenshotColor(0, 80, 240);
    QImage screenshot(120, 120, QImage::Format_RGBA8888);
    screenshot.fill(screenshotColor);
    renderer.setImage(std::move(screenshot), QRectF(-60.0, -60.0, 120.0, 120.0));
    renderer.setMaskVisible(true);
    const QRectF selection(-30.0, -25.0, 60.0, 50.0);
    renderer.setSelection(selection, false, 18, 0);
    renderer.setSelectionToolbarHovered(true);

    const QImage withoutShadow = renderCanvas(canvas);
    QImage checkerboard(canvas.size(), QImage::Format_RGBA8888);
    {
        QPainter painter(&checkerboard);
        painter.fillRect(canvas.rect(), adqt::widgets::themedCheckerboardBrush(&canvas));
    }
    for (const QPoint& point : {QPoint(30, 35), QPoint(89, 84)}) {
        require(withoutShadow.pixelColor(point) == checkerboard.pixelColor(point),
                "the zero-shadow rounded preview must show checkerboard in transparent corners");
    }
    require(withoutShadow.pixelColor(38, 43) == screenshotColor,
            "the zero-shadow rounded preview should preserve content inside the corner curve");

    renderer.setSelection(selection, false, 18, 10);
    const QImage withShadow = renderCanvas(canvas);
    ScreenshotSelectionVisualState before;
    before.bounds = selection;
    before.present = true;
    before.handlesVisible = false;
    before.cornerRadius = 18;
    before.toolbarHovered = true;
    ScreenshotSelectionVisualState after = before;
    after.effectWidth = 10;
    requireChangedPixelsCoveredByDirtyRegion(
        withoutShadow, withShadow,
        planScreenshotSelectionDamage(before, after, canvas.rect(), canvas.canvasToViewTransform(),
                                      true),
        "rounded preview shadow-width damage must cover every changed pixel");
    const QColor changedShadowColor(200, 30, 30);
    renderer.setSelection(selection, false, 18, 10, changedShadowColor);
    const QImage recoloredShadow = renderCanvas(canvas);
    ScreenshotSelectionVisualState recolored = after;
    recolored.effectColor = changedShadowColor;
    requireChangedPixelsCoveredByDirtyRegion(
        withShadow, recoloredShadow,
        planScreenshotSelectionDamage(after, recolored, canvas.rect(),
                                      canvas.canvasToViewTransform(), true),
        "rounded preview shadow-color damage must cover every changed pixel");
    constexpr std::array<QPoint, 5> stableContentPoints = {
        QPoint(32, 60), QPoint(88, 60), QPoint(60, 37), QPoint(60, 83), QPoint(38, 43)};
    for (const QPoint& point : stableContentPoints) {
        require(withoutShadow.pixelColor(point) == screenshotColor &&
                    withShadow.pixelColor(point) == screenshotColor,
                "enabling shadow must not inset or shrink the rounded selection content");
    }
    canvas.setCustomRenderer(nullptr);
}

void changingRoundedSelectionShadowRepaintsCornerPixels() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(160, 140);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(160, 140, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-80.0, -70.0, 160.0, 140.0));
    renderer.setMaskVisible(true);
    const QRectF selection(-40.0, -30.0, 80.0, 60.0);
    renderer.setSelection(selection, false, 24, 0);
    renderer.setSelectionToolbarHovered(true);
    canvas.show();
    QApplication::processEvents();

    constexpr qreal devicePixelRatio = 1.5;
    QImage previous = renderCanvas(canvas, devicePixelRatio);
    const QColor initialShadowColor(0x33, 0x33, 0x33);
    const std::array<std::pair<int, QColor>, 5> shadowStates = {{
        {8, initialShadowColor},
        {1, initialShadowColor},
        {0, initialShadowColor},
        {12, initialShadowColor},
        {12, QColor(0x99, 0x22, 0x22)},
    }};
    for (const auto& [shadowWidth, shadowColor] : shadowStates) {
        CanvasPaintRegionObserver observer;
        canvas.installEventFilter(&observer);
        observer.begin();
        renderer.setSelection(selection, false, 24, shadowWidth, shadowColor);
        QApplication::processEvents();
        const QRegion dirty = observer.region();
        canvas.removeEventFilter(&observer);

        const QImage next = renderCanvas(canvas, devicePixelRatio);
        if (shadowWidth == 8) {
            require(previous.pixelColor(69, 69) != next.pixelColor(69, 69),
                    "enabling shadow should change a rounded selection corner pixel");
        }
        requireChangedPixelsCoveredByDirtyRegion(
            previous, next, dirty, "rounded shadow changes must repaint every changed pixel");
        require(!dirty.contains(QPoint(80, 70)),
                "shadow changes should preserve the stable selection center");
        previous = next;
    }
    canvas.setCustomRenderer(nullptr);
}

void squareSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(120, 120);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QColor screenshotColor(0, 80, 240);
    QImage screenshot(120, 120, QImage::Format_RGBA8888);
    screenshot.fill(screenshotColor);
    renderer.setImage(std::move(screenshot), QRectF(-60.0, -60.0, 120.0, 120.0));
    renderer.setMaskVisible(true);
    const QRectF selection(-30.0, -25.0, 60.0, 50.0);
    renderer.setSelection(selection, false, 0, 0);
    renderer.setSelectionToolbarHovered(true);

    const QImage withoutShadow = renderCanvas(canvas);
    renderer.setSelection(selection, false, 0, 10);
    const QImage withShadow = renderCanvas(canvas);
    constexpr std::array<QPoint, 5> stableContentPoints = {
        QPoint(32, 60), QPoint(87, 60), QPoint(60, 37), QPoint(60, 82), QPoint(60, 60)};
    for (const QPoint& point : stableContentPoints) {
        require(withoutShadow.pixelColor(point) == screenshotColor &&
                    withShadow.pixelColor(point) == screenshotColor,
                "enabling shadow at zero corner radius must not cover or inset the selection");
    }
    canvas.setCustomRenderer(nullptr);
}

void hoveredSelectionToolbarInvalidatesOnlyPreviewRing() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(500, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 2.0 / 3.0), "scaled camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(750, 600, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-375.0, -300.0, 750.0, 600.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(-225.0, -150.0, 450.0, 300.0), true, 64, 16,
                          QColor(0x59, 0x59, 0x59));

    canvas.show();
    QApplication::processEvents();
    constexpr qreal devicePixelRatio = 1.5;
    const QImage bordered = renderCanvas(canvas, devicePixelRatio);

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    renderer.setSelectionToolbarHovered(true);
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas.removeEventFilter(&observer);

    require(!dirty.isEmpty(), "hovering the toolbar should schedule a repaint");
    require(!dirty.contains(QPoint(250, 200)),
            "the stable selection interior should not be repainted for the shadow preview");

    qint64 dirtyArea = 0;
    for (const QRect& rect : dirty) {
        dirtyArea += static_cast<qint64>(rect.width()) * rect.height();
    }
    require(dirtyArea < 300LL * 200LL,
            "the shadow preview should repaint less than the full selection interior");

    const QImage preview = renderCanvas(canvas, devicePixelRatio);
    requireChangedPixelsCoveredByDirtyRegion(
        bordered, preview, dirty, "the preview dirty ring should cover every changed pixel");
    canvas.setCustomRenderer(nullptr);
}

void hiddenSelectionBorderRetainsSelectionAndMask() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    const QColor screenshotColor(0, 80, 240);
    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(screenshotColor);
    renderer.setImage(std::move(screenshot), QRectF(-40.0, -40.0, 80.0, 80.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(-20.0, -20.0, 40.0, 40.0), false);

    renderer.setSelectionBorderVisible(false);
    require(!renderer.selectionBorderVisible(), "selection border visibility should be retained");
    const QImage borderless = renderCanvas(canvas);
    require(borderless.pixelColor(20, 40) == screenshotColor,
            "hidden selection border should reveal the unmodified screenshot");
    require(borderless.pixelColor(5, 5).blue() < screenshotColor.blue(),
            "hiding the selection border should retain the dim mask");
    require(renderer.hasSelection(), "hiding the selection border should retain the selection");

    renderer.setSelectionBorderVisible(true);
    require(renderCanvas(canvas).pixelColor(20, 40) != screenshotColor,
            "restoring selection border visibility should redraw the border");
    canvas.setCustomRenderer(nullptr);
}

void changingSelectionCornerRadiusRepaintsRoundedMaskAndBorder() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(100, 100, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-50.0, -50.0, 100.0, 100.0));
    renderer.setMaskVisible(true);
    const QRectF selection(-30.0, -30.0, 60.0, 60.0);
    renderer.setSelection(selection, false);

    canvas.show();
    QApplication::processEvents();
    const QImage squareOutput = renderCanvas(canvas);

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    renderer.setSelection(selection, false, 18);
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas.removeEventFilter(&observer);

    require(renderer.selectionCornerRadius() == 18,
            "selection renderer should retain the current corner radius");
    require(dirty.contains(QPoint(20, 20)),
            "changing the corner radius should repaint the old square corner");
    require(!dirty.contains(QPoint(50, 50)),
            "changing the corner radius should not repaint the stable selection center");

    const QImage roundedOutput = renderCanvas(canvas);
    requireChangedPixelsCoveredByDirtyRegion(
        squareOutput, roundedOutput, dirty,
        "corner-radius dirty region should cover every changed pixel");
    require(roundedOutput.pixelColor(20, 20).blue() < squareOutput.pixelColor(20, 20).blue(),
            "rounded selection corners should be covered by the outside mask");
    require(roundedOutput.pixelColor(25, 25).blue() > roundedOutput.pixelColor(20, 20).blue() + 50,
            "selection border should follow the configured rounded corner");
    require(roundedOutput.pixelColor(50, 50) == QColor(0, 80, 240),
            "rounded selection should preserve pixels away from its corners");
    canvas.setCustomRenderer(nullptr);
}

void ocrPresentationSelectionBorderIgnoresRoundedCorners() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(100, 100, QImage::Format_RGBA8888);
    screenshot.fill(QColor(180, 40, 40));
    renderer.setImage(std::move(screenshot), QRectF(-50.0, -50.0, 100.0, 100.0));
    const QRectF selection(-30.0, -30.0, 60.0, 60.0);
    renderer.setSelection(selection, false);

    canvas.show();
    QApplication::processEvents();
    const QImage squareBorder = renderCanvas(canvas);

    renderer.setSelection(selection, false, 18);
    const QImage roundedBorder = renderCanvas(canvas);
    require(roundedBorder != squareBorder,
            "a configured corner radius should normally round the selection border");

    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = selection.toAlignedRect();
    renderer.setOcrPresentation(presentation);
    require(renderer.selectionCornerRadius() == 18,
            "displaying OCR should preserve the configured selection corner radius");
    require(renderCanvas(canvas) == squareBorder,
            "the selection border should be square while OCR results are displayed");

    renderer.clearOcrPresentation();
    require(renderCanvas(canvas) == roundedBorder,
            "clearing OCR should restore the configured rounded selection border");
    canvas.setCustomRenderer(nullptr);
}

void roundedSelectionHidesCornerHandlesButKeepsEdgeHandles() {
    const QColor borderColor(184, 28, 136);
    require(borderColor != QColor(0, 80, 240),
            "the rounded handle test requires a distinctive border color");

    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    renderer.setSelectionBorderColor(borderColor);
    QImage screenshot(100, 100, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-50.0, -50.0, 100.0, 100.0));
    renderer.setMaskVisible(true);
    const QRectF selection(-40.0, -40.0, 80.0, 80.0);

    renderer.setSelection(selection, true, 0);
    const QImage squareOutput = renderCanvas(canvas);
    require(squareOutput.pixelColor(10, 10) == borderColor &&
                squareOutput.pixelColor(90, 10) == borderColor &&
                squareOutput.pixelColor(90, 90) == borderColor &&
                squareOutput.pixelColor(10, 90) == borderColor,
            "a square selection should paint all four corner handles");

    renderer.setSelection(selection, true, 18);
    const QImage roundedOutput = renderCanvas(canvas);
    renderer.setSelection(selection, false, 18);
    const QImage hiddenHandlesOutput = renderCanvas(canvas);
    for (const QPoint& corner : {QPoint(10, 10), QPoint(90, 10), QPoint(90, 90), QPoint(10, 90)}) {
        require(roundedOutput.pixelColor(corner) == hiddenHandlesOutput.pixelColor(corner) &&
                    roundedOutput.pixelColor(corner) != borderColor,
                "rounded corners should hide the corner handles");
    }
    require(roundedOutput.pixelColor(50, 8) == borderColor &&
                hiddenHandlesOutput.pixelColor(50, 8) != borderColor,
            "rounded corners should keep the edge midpoint handles");

    canvas.setCustomRenderer(nullptr);
}

void movingSelectionInvalidatesOnlyChangedMaskAndDecorations() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(500, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(500, 400, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-250.0, -200.0, 500.0, 400.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(-150.0, -100.0, 300.0, 200.0), true);

    canvas.show();
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    renderer.setSelection(QRectF(-149.0, -100.0, 300.0, 200.0), true);
    QApplication::processEvents();

    const QRegion dirty = observer.region();
    require(!dirty.isEmpty(), "moving a selection should schedule a repaint");
    require(dirty.contains(QPoint(100, 200)), "the old selection edge should be repainted");
    require(dirty.contains(QPoint(400, 200)), "the new selection edge should be repainted");
    require(!dirty.contains(QPoint(250, 200)),
            "the unchanged selection interior should not be repainted");

    qint64 dirtyArea = 0;
    for (const QRect& rect : dirty) {
        dirtyArea += static_cast<qint64>(rect.width()) * rect.height();
    }
    require(dirtyArea < 300LL * 200LL / 2LL,
            "a one-pixel move should repaint less than half the selection area");
    canvas.removeEventFilter(&observer);
    canvas.setCustomRenderer(nullptr);
}

void overlaySelectionMoveDoesNotExpandForInactiveDecorations() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(500, 400);
    overlay.show();
    require(canvas->setViewportCamera(0.0, 0.0, 1.0),
            "the overlay damage test should initialize the camera");
    overlay.setScreenshotMaskVisible(true);
    const QRectF initialSelection(-150.0, -100.0, 300.0, 200.0);
    overlay.setScreenshotSelection(initialSelection, true, 12);
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas->installEventFilter(&observer);
    observer.begin();
    overlay.setScreenshotSelection(QRectF(-149.0, -100.0, 300.0, 200.0), true, 12);
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas->removeEventFilter(&observer);

    require(!dirty.isEmpty(), "an overlay selection move should repaint");
    require(dirty.contains(QPoint(100, 200)) && dirty.contains(QPoint(400, 200)),
            "an overlay selection move should repaint both changed selection edges");
    require(!dirty.contains(QPoint(250, 200)),
            "a rounded selection move should not repaint the stable selection interior");

    qint64 dirtyArea = 0;
    for (const QRect& rect : dirty) {
        dirtyArea += static_cast<qint64>(rect.width()) * rect.height();
    }
    require(dirtyArea < 300LL * 200LL / 2LL,
            "inactive overlay decorations must keep rounded-selection damage sparse");
}

void regionSnapGuidesRepaintIncrementally() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(400, 300);
    ScreenshotCanvasRenderer renderer(canvas);
    renderer.setMaskVisible(true);
    QImage source(400, 300, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(37, 83, 129));
    renderer.setImage(source, QRectF(source.rect()));
    const QRect viewport = source.rect();
    const QRect first(20, 30, 40, 40), moving(180, 30, 40, 40);
    ScreenshotSelectionVisualState base;
    base.present = true;
    base.handlesVisible = false;
    base.region = ScreenshotRegionGeometry(QRegion(first).united(moving));
    base.bounds = base.region->boundingRect();
    base.highlightedRegion = ScreenshotRegionGeometry(moving);
    base.stationaryRegions = ScreenshotRegionGeometry(first);
    auto guided = base;
    const auto snap = snowCanvasSnapMove(moving, {QRectF(first), QRectF(100, 30, 40, 40)}, 1);
    require(snap && !snap->guides.isEmpty(), "guide rendering fixture");
    guided.snapGuides = snap->guides;
    auto shifted = guided;
    shifted.highlightedRegion = ScreenshotRegionGeometry(moving.translated(0, 4));
    shifted.region = base.stationaryRegions->united(*shifted.highlightedRegion);
    shifted.bounds = shifted.region->boundingRect();
    const auto shiftedSnap = snowCanvasSnapMove(QRectF(180, 34, 40, 40), {QRectF(first)}, 1);
    require(shiftedSnap.has_value(), "shifted guide fixture");
    shifted.snapGuides = shiftedSnap->guides;
    const std::array<ScreenshotSelectionVisualState, 4> states{base, guided, shifted, base};
    for (qreal dpr : {1.0, 1.5, 2.0}) {
        for (qreal scale : {0.75, 1.0, 1.5}) {
            const QTransform transform(scale, 0, 0, scale, 7, 9);
            const auto paint = [&](QImage& image, const ScreenshotSelectionVisualState& state,
                                   const QRegion& exposed) {
                renderer.applySelectionState(state);
                QPainter painter(&image);
                painter.setClipRegion(exposed);
                painter.fillRect(viewport, Qt::white);
                const SnowCanvasRenderContext context{viewport, exposed, transform, dpr};
                renderer.renderBeforeCanvas(painter, context);
                renderer.renderAfterCanvas(painter, context);
            };
            QImage incremental(QSize(400, 300) * dpr, QImage::Format_ARGB32_Premultiplied);
            incremental.setDevicePixelRatio(dpr);
            incremental.fill(Qt::white);
            paint(incremental, states[0], QRegion(viewport));
            for (std::size_t i = 1; i < states.size(); ++i) {
                const auto damage = planScreenshotSelectionDamage(states[i - 1], states[i],
                                                                  viewport, transform, true);
                require(!damage.isEmpty() && damage != QRegion(viewport),
                        "region and guide changes retain localized damage");
                paint(incremental, states[i], damage);
                QImage fresh = incremental;
                paint(fresh, states[i], QRegion(viewport));
                require(incremental == fresh,
                        "guide appearance, movement and removal must match a fresh full frame");
            }
        }
    }
}

void selectionDamagePlannerAvoidsFullCanvasFallback() {
    const QRect viewport(0, 0, 640, 480);
    const QTransform transform;

    ScreenshotSelectionVisualState offscreenBefore;
    offscreenBefore.bounds = QRectF(-2000.0, -1600.0, 120.0, 80.0);
    offscreenBefore.present = true;
    ScreenshotSelectionVisualState offscreenAfter = offscreenBefore;
    offscreenAfter.bounds.moveLeft(-1999.0);
    require(
        planScreenshotSelectionDamage(offscreenBefore, offscreenAfter, viewport, transform, true)
            .isEmpty(),
        "off-screen selection changes must not fall back to a full-canvas repaint");

    const QTransform unavailable(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0);
    require(planScreenshotSelectionDamage(offscreenBefore, offscreenAfter, viewport, unavailable,
                                          true) == QRegion(viewport),
            "an unavailable canvas transform is the only full-viewport fallback");

    ScreenshotSelectionVisualState regionBefore = offscreenBefore;
    regionBefore.region = QRect(10, 10, 40, 40);
    ScreenshotSelectionVisualState regionAfter = regionBefore;
    regionAfter.region = QRect(11, 10, 40, 40);
    require(planScreenshotSelectionDamage(regionBefore, regionAfter, viewport, unavailable, true) ==
                QRegion(viewport),
            "compound damage needs a full repaint when the transform is unavailable");

    ScreenshotSelectionVisualState before;
    before.bounds = QRectF(120.2, 90.2, 240.4, 180.4);
    before.present = true;
    before.handlesVisible = false;
    before.cornerRadius = 18;
    ScreenshotSelectionVisualState after = before;
    after.bounds.moveTopLeft(QPointF(120.7, 90.7));
    const QRegion dirty = planScreenshotSelectionDamage(before, after, viewport, transform, true);
    require(!dirty.isEmpty(), "a subpixel selection move should produce damage");
    require(!dirty.contains(QPoint(240, 180)),
            "a subpixel selection move must preserve the stable selection interior");

    qint64 dirtyArea = 0;
    for (const QRect& rect : dirty) {
        dirtyArea += static_cast<qint64>(rect.width()) * rect.height();
    }
    require(dirtyArea < static_cast<qint64>(viewport.width()) * viewport.height() / 2,
            "subpixel selection damage must remain bounded by the changed perimeter");

    ScreenshotSelectionVisualState largeSquare;
    largeSquare.bounds = QRectF(960.0, 540.0, 1920.0, 1080.0);
    largeSquare.present = true;
    ScreenshotSelectionVisualState shiftedSquare = largeSquare;
    shiftedSquare.bounds.translate(1.0, 0.0);
    const QRegion squareDamage = planScreenshotSelectionDamage(
        largeSquare, shiftedSquare, QRect(0, 0, 3840, 2160), transform, true);
    qint64 squareDamageArea = 0;
    for (const QRect& rect : squareDamage) {
        squareDamageArea += static_cast<qint64>(rect.width()) * rect.height();
    }
    require(squareDamageArea < 70'000,
            "square selection damage should use the border width rather than a broad band");

    ScreenshotSelectionVisualState square = before;
    square.bounds = QRectF(100.0, 100.0, 200.0, 200.0);
    square.cornerRadius = 0;
    ScreenshotSelectionVisualState rounded = square;
    rounded.cornerRadius = 64;
    const QRegion roundedDamage =
        planScreenshotSelectionDamage(square, rounded, viewport, transform, true);
    require(roundedDamage.contains(QPoint(130, 130)) && !roundedDamage.contains(QPoint(200, 200)),
            "rounded-corner transitions must cover changed corner pixels without repainting the "
            "center");
}

void activeWatermarkAreaMovementUsesUnionDamage() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(320, 240);
    canvas.show();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    SnowCanvasWatermarkConfig config;
    config.text = QStringLiteral("VISIBLE");
    config.color = Qt::white;
    config.fontSize = 18.0;
    config.opacity = 1.0;
    require(canvas.setCanvasWatermarkConfig(config),
            "the watermark union test should configure a visible watermark");
    const QRectF first(-120.0, -80.0, 160.0, 120.0);
    const QRectF second(-40.0, -20.0, 160.0, 120.0);
    canvas.setDecorationRenderAreas(SnowCanvasDecorationRenderAreas{
        std::optional<QRectF>(first),
        std::nullopt,
    });
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    canvas.setDecorationRenderAreas(SnowCanvasDecorationRenderAreas{
        std::optional<QRectF>(second),
        std::nullopt,
    });
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas.removeEventFilter(&observer);

    const QPoint overlapView = canvas.viewRectForCanvasRect(first.intersected(second)).center();
    require(!dirty.isEmpty(), "moving an active watermark area should repaint");
    require(dirty.contains(overlapView),
            "an active watermark area move must invalidate the old/new union");
}

void unchangedActiveWatermarkAreaDoesNotRepaint() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(320, 240);
    canvas.show();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    SnowCanvasWatermarkConfig config;
    config.text = QStringLiteral("VISIBLE");
    config.color = Qt::white;
    config.fontSize = 18.0;
    config.opacity = 1.0;
    require(canvas.setCanvasWatermarkConfig(config), "the watermark should be visible");
    const QRectF area(-120.0, -80.0, 160.0, 120.0);
    canvas.setDecorationRenderAreas({std::optional<QRectF>(area), std::optional<QRectF>(QRectF())});
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    canvas.setDecorationRenderAreas({std::optional<QRectF>(area), std::optional<QRectF>(QRectF())});
    canvas.setDecorationRenderAreas({
        std::optional<QRectF>(QRectF(area.bottomRight(), area.topLeft())),
        std::optional<QRectF>(QRectF()),
    });
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas.removeEventFilter(&observer);
    require(dirty.isEmpty(), "an unchanged active watermark area must not repaint");
}

void activeSpotlightAreaMovementUsesSymmetricDifferenceDamage() {
    SnowCanvasRuntime runtime;
    require(runtime.isValid(), "the spotlight damage test runtime should initialize");
    SnowCanvasWidget canvas(runtime);
    canvas.resize(320, 240);
    canvas.show();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");
    require(canvas.setCanvasTool(SnowCanvasTool::Spotlight),
            "the spotlight damage test should activate the spotlight tool");

    const QPointF start(80.0, 60.0);
    const QPointF end(240.0, 180.0);
    QMouseEvent press(QEvent::MouseButtonPress, start, start, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(&canvas, &press);
    QMouseEvent move(QEvent::MouseMove, end, end, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&canvas, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, end, end, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&canvas, &release);
    QApplication::processEvents();
    require(canvas.setCanvasTool(SnowCanvasTool::Select),
            "the spotlight damage test should return to the selection tool");

    const QRectF first(-120.0, -80.0, 160.0, 120.0);
    const QRectF second(-40.0, -20.0, 160.0, 120.0);
    canvas.setDecorationRenderAreas(SnowCanvasDecorationRenderAreas{
        std::nullopt,
        std::optional<QRectF>(first),
    });
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    canvas.setDecorationRenderAreas(SnowCanvasDecorationRenderAreas{
        std::nullopt,
        std::optional<QRectF>(second),
    });
    QApplication::processEvents();
    const QRegion dirty = observer.region();
    canvas.removeEventFilter(&observer);

    const QPoint overlapView = canvas.viewRectForCanvasRect(first.intersected(second)).center();
    require(!dirty.isEmpty(), "moving an active spotlight area should repaint");
    require(!dirty.contains(overlapView),
            "an active spotlight area move must invalidate only the symmetric difference");
}

void selectionTransitionsCoverChangedPixelsAtFractionalDprs() {
    constexpr std::array<qreal, 4> devicePixelRatios = {1.0, 1.25, 1.5, 2.0};
    for (const qreal devicePixelRatio : devicePixelRatios) {
        SnowCanvasRuntime canvasRuntime;
        SnowCanvasWidget canvas{canvasRuntime};
        canvas.resize(240, 180);
        canvas.setClearBackgroundEnabled(false);
        require(canvas.setViewportCamera(0.0, 0.0, 1.0),
                "the fractional-DPR selection test should initialize the camera");

        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        QImage screenshot(240, 180, QImage::Format_RGBA8888);
        screenshot.fill(QColor(0, 80, 240));
        renderer.setImage(std::move(screenshot), QRectF(-120.0, -90.0, 240.0, 180.0));
        renderer.setMaskVisible(true);
        renderer.setSelection(QRectF(-80.25, -50.25, 160.5, 100.5), true, 18, 16,
                              QColor(0x59, 0x59, 0x59));
        canvas.show();
        QApplication::processEvents();

        QImage previous = renderCanvas(canvas, devicePixelRatio);
        const QList<QRectF> transitions = {
            QRectF(-79.75, -49.75, 160.5, 100.5),
            QRectF(-79.75, -49.75, 161.25, 101.25),
        };
        for (const QRectF& selection : transitions) {
            CanvasPaintRegionObserver observer;
            canvas.installEventFilter(&observer);
            observer.begin();
            renderer.setSelection(selection, true, 18, 16, QColor(0x59, 0x59, 0x59));
            QApplication::processEvents();
            const QRegion dirty = observer.region();
            canvas.removeEventFilter(&observer);

            const QImage next = renderCanvas(canvas, devicePixelRatio);
            requireChangedPixelsCoveredByDirtyRegion(
                previous, next, dirty,
                "fractional-DPR selection damage must cover every changed pixel");
            previous = next;
        }

        CanvasPaintRegionObserver observer;
        canvas.installEventFilter(&observer);
        observer.begin();
        renderer.setSelectionToolbarHovered(true);
        QApplication::processEvents();
        const QRegion dirty = observer.region();
        canvas.removeEventFilter(&observer);
        const QImage preview = renderCanvas(canvas, devicePixelRatio);
        requireChangedPixelsCoveredByDirtyRegion(
            previous, preview, dirty,
            "fractional-DPR shadow changes must cover every changed pixel");

        renderer.setSelectionToolbarHovered(false);
        renderer.setSelection(QRectF(-80.25, -50.25, 160.5, 100.5), true, 0, 16,
                              QColor(0x59, 0x59, 0x59));
        QApplication::processEvents();
        const QImage squareBefore = renderCanvas(canvas, devicePixelRatio);
        CanvasPaintRegionObserver squareObserver;
        canvas.installEventFilter(&squareObserver);
        squareObserver.begin();
        renderer.setSelection(QRectF(-79.75, -49.75, 160.5, 100.5), true, 0, 16,
                              QColor(0x59, 0x59, 0x59));
        QApplication::processEvents();
        const QRegion squareDirty = squareObserver.region();
        canvas.removeEventFilter(&squareObserver);
        requireChangedPixelsCoveredByDirtyRegion(
            squareBefore, renderCanvas(canvas, devicePixelRatio), squareDirty,
            "fractional-DPR square selection damage must cover every changed pixel");
        canvas.setCustomRenderer(nullptr);
    }
}

void sharedShadowPreviewMatchesExportAndCacheStaysBounded() {
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
    ScreenshotSelectionShadowRenderer::resetDiagnosticsForCurrentThread();
    const QColor shadowColor(0x59, 0x59, 0x59, 220);

    const auto renderPreview = [](int radius, int width, const QColor& color) {
        const QSize size(96 + width * 2, 72 + width * 2);
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        ScreenshotSelectionShadowRenderer::renderPreview(painter, QRectF(width, width, 96, 72),
                                                         radius, width, color, 1.0);
        painter.end();
        return image;
    };

    for (const int radius : {0, 18}) {
        for (const int width : {1, 16, 64}) {
            QImage content(96, 72, QImage::Format_ARGB32_Premultiplied);
            content.fill(QColor(24, 88, 160));
            const QImage exported = ScreenshotSelectionShadowRenderer::composeExport(
                content, radius, width, shadowColor);
            const QImage preview = renderPreview(radius, width, QColor(0x59, 0x59, 0x59, 220));
            const QImage checkerboard = renderPreview(radius, width, QColor(0x59, 0x59, 0x59, 0));
            const QPoint sample(std::max(0, width - 1), width + content.height() / 2);
            const QColor expected = sourceOverOpaqueBackground(exported.pixelColor(sample),
                                                               checkerboard.pixelColor(sample));
            const QColor actual = preview.pixelColor(sample);
            require(std::abs(actual.red() - expected.red()) <= 2 &&
                        std::abs(actual.green() - expected.green()) <= 2 &&
                        std::abs(actual.blue() - expected.blue()) <= 2,
                    "preview and export must use the same shadow falloff");
            require(exported.pixelColor(sample).alpha() > 0,
                    "each configured shadow width must produce an export shadow");
        }
    }

    const auto first = renderPreview(18, 16, QColor(0x59, 0x59, 0x59, 220));
    Q_UNUSED(first);
    const auto cold = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
    require(cold.cacheBuilds >= 1, "the first shadow preview must build an asset");
    require(cold.retainedEntries <= 8 && cold.retainedBytes <= 16u * 1024u * 1024u,
            "the shadow cache must stay within its entry and byte limits");

    ScreenshotSelectionShadowRenderer::resetDiagnosticsForCurrentThread();
    const auto warmed = renderPreview(18, 16, QColor(0x59, 0x59, 0x59, 220));
    Q_UNUSED(warmed);
    const auto warm = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
    require(
        warm.cacheHits >= 1 && warm.cacheBuilds == 0 &&
            warm.selectionSizedTransientAllocations == 0,
        "a warmed shadow preview must hit the compact cache without selection-sized allocation");

    for (int style = 0; style < 32; ++style) {
        const auto image =
            renderPreview(style % 32, 1 + (style % 64), QColor(0x59, 0x59, 0x59, 220));
        Q_UNUSED(image);
    }
    const auto bounded = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
    require(bounded.retainedEntries <= 8 && bounded.retainedBytes <= 16u * 1024u * 1024u,
            "repeated shadow style changes must keep retained memory bounded");

    // This is outside the persisted settings range. It must be rendered as a
    // transient style asset without allowing one entry to exceed the cache
    // byte budget.
    const auto oversized = renderPreview(0, 1025, QColor(0x59, 0x59, 0x59, 220));
    Q_UNUSED(oversized);
    const auto afterOversized = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
    require(afterOversized.retainedBytes <= 16u * 1024u * 1024u,
            "an oversized shadow asset must not exceed the retained byte cap");
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
}

void unchangedOverlaySelectionDoesNotScheduleRepaint() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(1920, 1080);
    overlay.show();
    require(canvas->setViewportCamera(0.0, 0.0, 1.0),
            "the stable selection test should initialize the camera");

    const QRectF selection(-800.0, -450.0, 1600.0, 900.0);
    overlay.setScreenshotSelection(selection, false, 0);
    QApplication::processEvents();

    CanvasPaintRegionObserver observer;
    canvas->installEventFilter(&observer);
    observer.begin();
    overlay.setScreenshotSelection(selection, false, 0);
    QApplication::processEvents();
    canvas->removeEventFilter(&observer);

    require(observer.region().isEmpty(),
            "an unchanged overlay selection must not schedule a repaint");
}

void selectionTransitionDirtyRegionCoversEveryChangedPixel() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(500, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 2.0 / 3.0), "scaled camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(750, 600, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-375.0, -300.0, 750.0, 600.0));
    renderer.setMaskVisible(true);
    renderer.setSelection(QRectF(-225.0, -150.0, 450.0, 300.0), true);

    canvas.show();
    QApplication::processEvents();

    constexpr qreal devicePixelRatio = 1.5;
    const QList<QRectF> selections = {
        QRectF(-224.0, -150.0, 450.0, 300.0),
        QRectF(-224.0, -150.0, 451.0, 300.0),
        QRectF(-223.0, -149.0, 450.0, 299.0),
        QRectF(-225.0, -151.0, 452.0, 302.0),
    };

    QImage previous = renderCanvas(canvas, devicePixelRatio);
    for (const QRectF& selection : selections) {
        CanvasPaintRegionObserver observer;
        canvas.installEventFilter(&observer);
        observer.begin();
        renderer.setSelection(selection, true);
        QApplication::processEvents();
        const QRegion dirty = observer.region();
        canvas.removeEventFilter(&observer);

        const QImage next = renderCanvas(canvas, devicePixelRatio);
        requireChangedPixelsCoveredByDirtyRegion(
            previous, next, dirty,
            "selection transition dirty region should cover every changed pixel");
        previous = next;
    }
    canvas.setCustomRenderer(nullptr);
}

QImage renderOcrSelectionLayer(ScreenshotOcrTextLayer& layer, qreal devicePixelRatio) {
    const QSize size(qCeil(layer.viewport()->width() * devicePixelRatio),
                     qCeil(layer.viewport()->height() * devicePixelRatio));
    QImage output(size, QImage::Format_ARGB32_Premultiplied);
    output.setDevicePixelRatio(devicePixelRatio);
    output.fill(Qt::white);
    QPainter painter(&output);
    layer.viewport()->render(&painter);
    return output;
}

std::shared_ptr<ScreenshotOcrPresentation> ocrLineBoxRenderingPresentation() {
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 300, 220);
    for (int lineIndex = 0; lineIndex < 4; ++lineIndex) {
        ScreenshotOcrLine line;
        line.text = QStringLiteral("  Preview text  ");
        const qreal y = 25.0 + lineIndex * 50.0;
        line.quad = {{30.0, y}, {250.0, y}, {250.0, y + 20.0}, {30.0, y + 20.0}};
        presentation->lines.push_back(std::move(line));
    }
    presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
    presentation->updateTextSelection(ScreenshotOcrTextPosition{1, 5});
    presentation->finishTextSelection();
    return presentation;
}

void ocrColorPublicationReusesGeometryAndUnaffectedGlyphs() {
    QWidget host;
    host.resize(400, 310);
    host.setAttribute(Qt::WA_DontShowOnScreen);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = ocrLineBoxRenderingPresentation();
    for (auto& line : presentation->lines)
        line.sourceTextColor = Qt::blue;
    layer.setPresentation(presentation);
    host.show();
    layer.synchronize(QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5), host.rect());
    QApplication::processEvents();
    const auto before = renderOcrSelectionLayer(layer, 1.5);
    const auto geometry = layer.geometrySynchronizationCount();
    const auto builds = layer.glyphRasterBuildCount();
    const auto selection = presentation->selectedText();
    auto worker = *presentation;
    worker.lines[2].sourceTextColor = Qt::red;
    worker.lines[3].backgroundFillColor = Qt::white; // Blue remains readable.
    QVector<int> changed;
    require(presentation->applyPreparedColors(worker, &changed) && changed == QVector<int>{2, 3},
            "color publication must identify only changed lines in display order");
    layer.updateTextColors(changed);
    const auto after = renderOcrSelectionLayer(layer, 1.5);
    require(before != after, "the changed visible ink should be repainted");
    require(layer.geometrySynchronizationCount() == geometry &&
                selection == presentation->selectedText(),
            "changing ink should preserve layout and selection");
    if (layer.glyphRasterBuildCount() != builds + 1)
        std::cerr << "glyph builds before=" << builds << " after=" << layer.glyphRasterBuildCount()
                  << " hits=" << layer.glyphRasterHitCount()
                  << " direct=" << layer.glyphDirectPaintCount() << '\n';
    require(layer.glyphRasterBuildCount() == builds + 1,
            "only the changed visible ink should rebuild a glyph raster");
    require(!presentation->applyPreparedColors(worker, &changed) && changed.isEmpty(),
            "a second identical publication should have no dirty lines");
    layer.updateLineText(2);
    require(renderOcrSelectionLayer(layer, 1.5) == after,
            "color-only updates must paint the same pixels as full configuration");
}

void ocrLineBoxPreviewMatchesEngineVisuals() {
    using Rendering = ScreenshotOcrTextLayer::RenderingMode;
    auto& themeManager = adqt::theme::ThemeManager::instance();
    const auto originalScheme = themeManager.config().scheme;
    themeManager.setColorScheme(adqt::theme::ThemeScheme::Light);
    for (const auto rendering : {Rendering::Normal, Rendering::SelectionOnly}) {
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            QWidget host;
            host.resize(400, 310);
            ScreenshotOcrTextLayer layer(&host);
            auto presentation = ocrLineBoxRenderingPresentation();
            layer.setPresentation(presentation, rendering);
            const QTransform transform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5);
            layer.synchronize(transform, host.rect());
            host.show();
            QApplication::processEvents();
            const QImage committed = renderOcrSelectionLayer(layer, dpr);
            const ScreenshotOcrPresentation committedState = *presentation;
            presentation->clearTextSelection();
            layer.updateSelection();
            const QImage unselected = renderOcrSelectionLayer(layer, dpr);
            presentation->copyCommittedSelectionFrom(committedState);
            layer.updateSelection();
            const auto originalItems = layer.scene()->items();
            const quint64 geometryCount = layer.geometrySynchronizationCount();

            presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
            layer.updateSelection();
            const QRectF box(10.0, 10.0, 260.0, 100.0);
            presentation->updateLineBoxSelection(box);
            layer.updateSelection();
            const QImage preview = renderOcrSelectionLayer(layer, dpr);
            const auto previewBuilds = layer.previewRasterBuildCount();
            const auto previewHits = layer.previewRasterHitCount();
            require(renderOcrSelectionLayer(layer, dpr) == preview &&
                        layer.previewRasterBuildCount() == previewBuilds &&
                        layer.previewRasterHitCount() > previewHits,
                    "a warm preview cache must reuse identical pixels without rebuilding quads");
            require(layer.geometrySynchronizationCount() == geometryCount,
                    "box selection must reuse shaped text and synchronized geometry");
            for (auto* item : originalItems) {
                require(layer.scene()->items().contains(item),
                        "box selection must preserve every original text graphics item");
            }

            QGraphicsItem* marquee = nullptr;
            for (auto* item : layer.scene()->items()) {
                if (item->zValue() == 1.0) {
                    marquee = item;
                }
            }
            for (const int lineIndex : {0, 1}) {
                const auto action = lineIndex == 0 ? ScreenshotOcrLineSelectionPreview::Deselect
                                                   : ScreenshotOcrLineSelectionPreview::Select;
                const QPolygonF polygon = transform.map(presentation->lines[lineIndex].quad);
                QPainterPath expectedPath;
                expectedPath.setFillRule(Qt::WindingFill);
                expectedPath.addPolygon(polygon);
                expectedPath.closeSubpath();
                require(layer.selectionPreviewPathForTesting(action) == expectedPath,
                        "batched preview paths must preserve fractional mapped line geometry");
                const QColor color =
                    lineIndex == 0 ? QColor(0xff, 0x4d, 0x4f) : QColor(0x52, 0xc4, 0x1a);
                QColor fill = color;
                fill.setAlpha(0x33);
                // Fitting uses glyph ink bounds, so whitespace does not identify a blank area at
                // a fixed offset. Use a glyph-free interior pixel from the unselected reference.
                const QRectF interior = polygon.boundingRect().adjusted(3.0, 3.0, -3.0, -3.0);
                const QRect interiorPixels = QRectF(interior.topLeft() * dpr, interior.size() * dpr)
                                                 .toAlignedRect()
                                                 .intersected(unselected.rect());
                std::optional<QPoint> sample;
                for (int y = interiorPixels.top(); y <= interiorPixels.bottom() && !sample; ++y) {
                    for (int x = interiorPixels.left(); x <= interiorPixels.right(); ++x) {
                        if (unselected.pixelColor(x, y) == QColor(Qt::white)) {
                            sample = QPoint(x, y);
                            break;
                        }
                    }
                }
                require(sample.has_value(),
                        "the preview test must find a glyph-free interior pixel");
                const QColor expected =
                    sourceOverOpaqueBackground(QColor(0x40, 0x96, 0xff, 0x33),
                                               sourceOverOpaqueBackground(fill, QColor(Qt::white)));
                const QColor actual = preview.pixelColor(*sample);
                if (qAbs(actual.red() - expected.red()) > 1 ||
                    qAbs(actual.green() - expected.green()) > 1 ||
                    qAbs(actual.blue() - expected.blue()) > 1) {
                    std::cerr << "OCR preview pixel: rendering=" << static_cast<int>(rendering)
                              << " dpr=" << dpr << " line=" << lineIndex << " point=" << sample->x()
                              << "," << sample->y() << " actual=" << actual.name().toStdString()
                              << " expected=" << expected.name().toStdString() << '\n';
                }
                require(actual == expected,
                        "preview fills must replace committed highlights under the blue marquee");
            }
            require(marquee != nullptr,
                    "mixed full and partial line selection must preview both actions and a box");
            require(layer.marqueeRectangleForTesting() == transform.mapRect(box) &&
                        marquee->boundingRect() == layer.sceneRect() && marquee->zValue() > 0.0,
                    "the box must retain its geometry above text within fixed viewport bounds");
            if (rendering == Rendering::SelectionOnly) {
                QImage expected(preview.size(), QImage::Format_ARGB32_Premultiplied);
                expected.setDevicePixelRatio(dpr);
                expected.fill(Qt::white);
                QPainter painter(&expected);
                painter.setRenderHint(QPainter::Antialiasing, true);
                for (const int lineIndex : {0, 1}) {
                    const QColor color =
                        lineIndex == 0 ? QColor(0xff, 0x4d, 0x4f) : QColor(0x52, 0xc4, 0x1a);
                    QPen pen(color, 1.0, Qt::SolidLine);
                    pen.setJoinStyle(Qt::MiterJoin);
                    painter.setPen(pen);
                    QColor fill = color;
                    fill.setAlpha(0x33);
                    painter.setBrush(fill);
                    painter.drawPolygon(transform.map(presentation->lines[lineIndex].quad));
                }
                QPen marqueePen(QColor(0x40, 0x96, 0xff), 1.0, Qt::SolidLine);
                marqueePen.setJoinStyle(Qt::MiterJoin);
                painter.setPen(marqueePen);
                painter.setBrush(QColor(0x40, 0x96, 0xff, 0x33));
                painter.drawRect(layer.marqueeRectangleForTesting());
                painter.end();
                QPainterPath outlines;
                for (const int lineIndex : {0, 1}) {
                    outlines.addPolygon(transform.map(presentation->lines[lineIndex].quad));
                    outlines.closeSubpath();
                }
                outlines.addRect(layer.marqueeRectangleForTesting());
                QPainterPathStroker edgeBand;
                edgeBand.setWidth(1.0 + 2.0 / dpr);
                edgeBand.setJoinStyle(Qt::MiterJoin);
                const QPainterPath antialiasBand = edgeBand.createStroke(outlines);
                bool matchesReference = true;
                if (preview != expected) {
                    qsizetype different = 0;
                    int maximumDifference = 0;
                    QPoint first;
                    for (int y = 0; y < preview.height(); ++y) {
                        for (int x = 0; x < preview.width(); ++x) {
                            const QColor a = preview.pixelColor(x, y);
                            const QColor b = expected.pixelColor(x, y);
                            if (a == b) {
                                continue;
                            }
                            if (different == 0) {
                                first = QPoint(x, y);
                            }
                            ++different;
                            const int difference =
                                std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()),
                                          qAbs(a.blue() - b.blue()), qAbs(a.alpha() - b.alpha())});
                            maximumDifference = std::max(maximumDifference, difference);
                            matchesReference &=
                                difference <= 1 &&
                                antialiasBand.contains(QPointF((x + 0.5) / dpr, (y + 0.5) / dpr));
                        }
                    }
                    if (!matchesReference) {
                        std::cerr << "OCR batched/reference mismatch: dpr=" << dpr
                                  << " pixels=" << different
                                  << " max_difference=" << maximumDifference
                                  << " first=" << first.x() << ',' << first.y()
                                  << " actual=" << preview.pixelColor(first).name().toStdString()
                                  << " expected=" << expected.pixelColor(first).name().toStdString()
                                  << '\n';
                    }
                }
                require(matchesReference, "batched fills must match exactly; antialiased outlines "
                                          "may round by one level");
            }

            const QRectF firstQuad = transform.mapRect(presentation->lines[0].quad.boundingRect());
            int darkPixels = 0;
            const QRect pixels =
                QRectF(firstQuad.topLeft() * dpr, firstQuad.size() * dpr).toAlignedRect();
            for (int y = pixels.top() + 2; y < pixels.bottom() - 2; ++y) {
                for (int x = pixels.left() + 2; x < pixels.right() - 2; ++x) {
                    darkPixels += preview.pixelColor(x, y).lightness() < 100;
                }
            }
            require(
                rendering == Rendering::Normal ? darkPixels > 20 : darkPixels == 0,
                "preview must retain readable normal glyphs and keep original-image glyphs hidden");

            presentation->cancelLineBoxSelection();
            layer.updateSelection();
            require(renderOcrSelectionLayer(layer, dpr) == committed,
                    "canceling must restore every committed selection pixel at fractional DPI");
            presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
            presentation->updateLineBoxSelection(box);
            layer.updateSelection();
            presentation->finishLineBoxSelection();
            layer.updateSelection();
            require(layer.marqueeRectangleForTesting().isEmpty() &&
                        !presentation->lineSelected(0) &&
                        presentation->textSelectionForLine(1).length ==
                            presentation->lines[1].text.size(),
                    "release must remove previews and render the committed line toggle");
            require(layer.geometrySynchronizationCount() == geometryCount,
                    "commit and cancel must never reshape the existing text geometry");
        }
    }
    themeManager.setColorScheme(originalScheme);
}

void ocrLineBoxSelectionUpdatesOnlyChangedItemsAndDamage() {
    QWidget host;
    host.resize(400, 310);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = ocrLineBoxRenderingPresentation();
    layer.setPresentation(presentation, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
    const QTransform transform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5);
    layer.synchronize(transform, host.rect());
    host.show();
    QApplication::processEvents();
    constexpr qreal dpr = 1.5;
    QImage previous = renderOcrSelectionLayer(layer, dpr);
    const QImage committed = previous;
    const quint64 geometryCount = layer.geometrySynchronizationCount();
    CanvasPaintRegionObserver observer;
    layer.viewport()->installEventFilter(&observer);
    const auto applyChange = [&](const QRectF& rectangle, quint64 expectedChangedLines) {
        const quint64 itemCount = layer.selectionItemUpdateCount();
        observer.begin();
        presentation->updateLineBoxSelection(rectangle);
        layer.updateSelection();
        QApplication::processEvents();
        QApplication::processEvents();
        const QRegion dirty = observer.region();
        const QImage next = renderOcrSelectionLayer(layer, dpr);
        requireChangedPixelsCoveredByDirtyRegion(
            previous, next, dirty,
            "box preview damage must cover all changed fractional-DPI pixels");
        require(layer.selectionItemUpdateCount() - itemCount == expectedChangedLines,
                "box preview updates must visit only lines whose appearance changed");
        require(!dirty.contains(transform.map(QPointF(140.0, 190.0)).toPoint()),
                "box selection must not repaint unrelated distant lines");
        previous = next;
        return dirty;
    };

    presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
    layer.updateSelection();
    applyChange(QRectF(10.0, 10.0, 260.0, 45.0), 1);
    const quint64 overlayCount = layer.overlayUpdateCount();
    const QRegion stationaryDamage = applyChange(QRectF(10.0, 10.0, 260.0, 45.0), 0);
    require(layer.overlayUpdateCount() == overlayCount && stationaryDamage.isEmpty(),
            "an unchanged drag position must not schedule any line or overlay repaint");
    applyChange(QRectF(10.0, 10.0, 260.0, 46.0), 0);
    applyChange(QRectF(10.0, 10.0, 260.0, 100.0), 1);
    applyChange(QRectF(10.0, 10.0, 260.0, 45.0), 1);
    applyChange(QRectF(10.0, 10.0, 260.0, 100.0), 1);
    // A reader can skip pointer revisions; line revisions must still restore every affected line.
    presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 45.0));
    presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 100.0));
    layer.updateSelection();
    require(renderOcrSelectionLayer(layer, dpr) == previous,
            "a skipped selection revision must resolve to the latest complete visual state");
    require(layer.geometrySynchronizationCount() == geometryCount,
            "sparse drag updates must preserve cached text geometry");
    observer.begin();
    presentation->cancelLineBoxSelection();
    layer.updateSelection();
    QApplication::processEvents();
    QApplication::processEvents();
    const QRegion canceledDamage = observer.region();
    const QImage canceled = renderOcrSelectionLayer(layer, dpr);
    require(canceled == committed,
            "explicit preview damage must restore every committed highlight on cancellation");
    requireChangedPixelsCoveredByDirtyRegion(
        previous, canceled, canceledDamage,
        "canceling a preview must repaint glyph highlights through explicit quad damage");
    observer.begin();
    presentation->beginTextSelection(ScreenshotOcrTextPosition{3, 0});
    presentation->updateTextSelection(ScreenshotOcrTextPosition{3, 2});
    presentation->finishTextSelection();
    layer.updateSelection();
    QApplication::processEvents();
    QApplication::processEvents();
    const QRegion characterDamage = observer.region();
    const QImage characters = renderOcrSelectionLayer(layer, dpr);
    require(characters != canceled && !characterDamage.isEmpty(),
            "ordinary character selection must still schedule graphics-item damage");
    requireChangedPixelsCoveredByDirtyRegion(
        canceled, characters, characterDamage,
        "ordinary character selection damage must cover every changed highlight pixel");
    require(layer.geometrySynchronizationCount() == geometryCount,
            "cancel and character selection must preserve the fitted glyph geometry");
    layer.viewport()->removeEventFilter(&observer);
}

void ocrMarqueeDamageRetainsInteriorsAndMatchesFullPainting() {
    using Rendering = ScreenshotOcrTextLayer::RenderingMode;
    for (const auto rendering : {Rendering::Normal, Rendering::SelectionOnly}) {
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            QWidget host;
            host.resize(400, 310);
            ScreenshotOcrTextLayer layer(&host);
            auto presentation = ocrLineBoxRenderingPresentation();
            layer.setPresentation(presentation, rendering);
            const QTransform transform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5);
            layer.synchronize(transform, host.rect());
            host.show();
            QApplication::processEvents();
            QImage previous = renderOcrSelectionLayer(layer, dpr);
            const QImage committed = previous;
            const auto originalItems = layer.scene()->items();
            const quint64 geometryCount = layer.geometrySynchronizationCount();
            QApplication::processEvents();
            QApplication::processEvents();
            (void)layer.takeSelectionDamageForTesting();
            CanvasPaintRegionObserver observer;
            layer.viewport()->installEventFilter(&observer);

            const auto verifyCurrent = [&](const char* operation, bool retainsInterior) {
                QApplication::processEvents();
                QApplication::processEvents();
                const QRegion paintedDamage = observer.region();
                const QImage full = renderOcrSelectionLayer(layer, dpr);
                // Full rendering must not consume the explicit selection damage journal.
                const QRegion damage = layer.takeSelectionDamageForTesting();
                require(layer.takeSelectionDamageForTesting().isEmpty(),
                        "taking selection damage must clear only the testing journal");
                require((damage - layer.viewport()->rect()).isEmpty(),
                        "selection damage must be clipped before integer conversion");
                QImage incremental = previous;
                if (!damage.isEmpty()) {
                    QPainter painter(&incremental);
                    painter.setClipRegion(damage);
                    painter.setCompositionMode(QPainter::CompositionMode_Source);
                    painter.fillRect(layer.viewport()->rect(), Qt::white);
                    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                    layer.viewport()->render(&painter, damage.boundingRect().topLeft(), damage);
                }
                if (incremental != full) {
                    qsizetype different = 0;
                    int maximumDifference = 0;
                    QPoint first;
                    for (int y = 0; y < full.height(); ++y) {
                        for (int x = 0; x < full.width(); ++x) {
                            const QColor a = incremental.pixelColor(x, y);
                            const QColor b = full.pixelColor(x, y);
                            if (a == b) {
                                continue;
                            }
                            if (different == 0) {
                                first = QPoint(x, y);
                            }
                            ++different;
                            maximumDifference = std::max(
                                maximumDifference,
                                std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()),
                                          qAbs(a.blue() - b.blue()), qAbs(a.alpha() - b.alpha())}));
                        }
                    }
                    std::cerr << "OCR incremental marquee: operation=" << operation
                              << " mode=" << static_cast<int>(rendering) << " dpr=" << dpr
                              << " pixels=" << different << " max_difference=" << maximumDifference
                              << " first=" << first.x() << ',' << first.y() << " incremental="
                              << incremental.pixelColor(first).name().toStdString()
                              << " full=" << full.pixelColor(first).name().toStdString() << '\n';
                }
                require(incremental == full,
                        "painting only selection damage must exactly match a fresh full frame");
                requireChangedPixelsCoveredByDirtyRegion(
                    previous, full, damage,
                    "the selection journal must cover every changed fractional-DPI pixel");
                if (retainsInterior) {
                    const QPoint center = transform.map(QPointF(140.0, 60.0)).toPoint();
                    require(!damage.contains(center) && !paintedDamage.contains(center),
                            "unchanged marquee fill must not invalidate its shared interior");
                }
                require(layer.scene()->items() == originalItems &&
                            layer.geometrySynchronizationCount() == geometryCount,
                        "every box operation must retain graphics items and fixed text geometry");
                previous = full;
                QApplication::processEvents();
                QApplication::processEvents();
                return damage;
            };
            const auto applyRectangle = [&](const QRectF& rectangle, const char* operation,
                                            bool retainsInterior = false) {
                observer.begin();
                presentation->updateLineBoxSelection(rectangle);
                layer.updateSelection();
                return verifyCurrent(operation, retainsInterior);
            };

            observer.begin();
            presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
            layer.updateSelection();
            require(verifyCurrent("press", false).isEmpty(),
                    "an empty marquee must retain its permanent item without repainting");
            applyRectangle(QRectF(10.0, 10.0, 260.0, 100.0), "initial box");
            applyRectangle(QRectF(10.0, 10.0, 261.0, 101.0), "grow", true);
            applyRectangle(QRectF(10.0, 10.0, 260.0, 100.0), "shrink", true);
            const QRectF fractional(10.1, 10.1, 259.9, 99.9);
            require(transform.mapRect(fractional).toAlignedRect() ==
                        layer.marqueeRectangleForTesting().toAlignedRect(),
                    "the fractional movement fixture must retain its aligned pixel bounds");
            const QImage beforeFractional = previous;
            applyRectangle(fractional, "fractional edges", true);
            require(previous != beforeFractional,
                    "fractional marquee edges must repaint even with equal aligned bounds");
            applyRectangle(QRectF(QPointF(270.0, 110.0), QPointF(10.0, 10.0)), "reversed", true);
            const quint64 overlayCount = layer.overlayUpdateCount();
            const quint64 itemCount = layer.selectionItemUpdateCount();
            require(
                applyRectangle(QRectF(10.0, 10.0, 260.0, 100.0), "stationary", true).isEmpty() &&
                    layer.overlayUpdateCount() == overlayCount &&
                    layer.selectionItemUpdateCount() == itemCount,
                "an unchanged rectangle must schedule no selection or marquee damage");
            applyRectangle(QRectF(-10.0, -8.0, 280.0, 118.0), "clipped edges", true);
            applyRectangle(QRectF(-1.0e12, -1.0e12, 2.0e12, 2.0e12), "huge clipped box");
            observer.begin();
            presentation->cancelLineBoxSelection();
            layer.updateSelection();
            verifyCurrent("cancel", false);
            require(previous == committed && layer.marqueeRectangleForTesting().isEmpty(),
                    "canceling must restore the committed frame and empty the permanent marquee");
            observer.begin();
            presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
            layer.updateSelection();
            verifyCurrent("second press", false);
            applyRectangle(QRectF(10.0, 10.0, 260.0, 100.0), "second box");
            observer.begin();
            presentation->finishLineBoxSelection();
            layer.updateSelection();
            verifyCurrent("commit", false);
            require(layer.marqueeRectangleForTesting().isEmpty() &&
                        !presentation->lineSelected(0) && presentation->lineSelected(1),
                    "commit must remove the marquee while retaining the toggled line selection");
            layer.viewport()->removeEventFilter(&observer);
        }
    }
}

void ocrRectangularPreviewCachesRetainOnlyEdgesAndExactInterior() {
    for (const qreal dpr : {1.0, 1.5, 2.0}) {
        QWidget host;
        host.resize(800, 450);
        ScreenshotOcrTextLayer layer(&host);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = host.rect();
        for (int index = 0; index < 12; ++index) {
            ScreenshotOcrLine line;
            line.text = QStringLiteral("Cache");
            QPolygonF quad(QRectF(12 + (index % 4) * 200, 12 + (index / 4) * 150, 175, 120));
            quad.removeLast();
            line.quad = quad;
            presentation->lines.push_back(std::move(line));
        }
        layer.setPresentation(presentation, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
        const QTransform transform(0.9, 0.0, 0.0, 0.9, 0.25, 0.5);
        layer.synchronize(transform, host.rect());
        host.ensurePolished();
        layer.viewport()->resize(host.size());
        const quint64 geometry = layer.geometrySynchronizationCount();
        presentation->beginLineBoxSelection(QPointF(-5, -5));
        presentation->updateLineBoxSelection(QRectF(-5, -5, 820, 470));
        layer.updateSelection();
        const QImage green = renderOcrSelectionLayer(layer, dpr);
        const auto builds = layer.previewRasterBuildCount();
        const auto hits = layer.previewRasterHitCount();
        const qsizetype fullInteriorBytes =
            static_cast<qsizetype>(12.0 * 175 * 120 * 0.9 * 0.9 * dpr * dpr * 4);
        require(builds == 12 && layer.previewRasterBytes() < fullInteriorBytes / 2,
                "axis-aligned preview caches must retain thin edges instead of solid interiors");
        require(renderOcrSelectionLayer(layer, dpr) == green &&
                    layer.previewRasterBuildCount() == builds &&
                    layer.previewRasterHitCount() > hits,
                "compressed preview rasters must reuse exact pixels on a stationary frame");
        const QPoint sample = (transform.map(QPointF(80, 70)) * dpr).toPoint();
        const QColor marquee(0x40, 0x96, 0xff, 0x33);
        require(green.pixelColor(sample) ==
                    sourceOverOpaqueBackground(
                        marquee, sourceOverOpaqueBackground(QColor(0x52, 0xc4, 0x1a, 0x33),
                                                            QColor(Qt::white))),
                "compressed interiors must retain exact twenty-percent green compositing");
        presentation->finishLineBoxSelection();
        layer.updateSelection();
        const QImage committed = renderOcrSelectionLayer(layer, dpr);
        presentation->beginLineBoxSelection(QPointF(-5, -5));
        presentation->updateLineBoxSelection(QRectF(-5, -5, 820, 470));
        layer.updateSelection();
        const QImage red = renderOcrSelectionLayer(layer, dpr);
        require(layer.previewRasterBuildCount() == builds + 12 &&
                    layer.previewRasterBytes() < fullInteriorBytes,
                "both green and red edge caches must remain smaller than one full solid surface");
        require(red.pixelColor(sample) ==
                    sourceOverOpaqueBackground(
                        marquee, sourceOverOpaqueBackground(QColor(0xff, 0x4d, 0x4f, 0x33),
                                                            QColor(Qt::white))),
                "compressed interiors must retain exact twenty-percent red compositing");
        presentation->cancelLineBoxSelection();
        layer.updateSelection();
        require(renderOcrSelectionLayer(layer, dpr) == committed &&
                    layer.geometrySynchronizationCount() == geometry,
                "compressed preview cancellation must restore committed pixels without layout");
        layer.clearPresentation();
        require(layer.previewRasterBytes() == 0,
                "presentation teardown must release every compressed edge strip");
    }
}

void ocrLineBoxBatchRetainsOverlappingReversedQuads() {
    QWidget host;
    host.resize(300, 200);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(0, 0, 300, 200);
    for (const QPolygonF& quad :
         {QPolygonF{{40.0, 40.0}, {160.0, 40.0}, {160.0, 80.0}, {40.0, 80.0}},
          QPolygonF{{100.0, 80.0}, {220.0, 80.0}, {220.0, 40.0}, {100.0, 40.0}}}) {
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Overlapping text");
        line.quad = quad;
        presentation->lines.push_back(std::move(line));
    }
    layer.setPresentation(presentation, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
    layer.synchronize(QTransform(), host.rect());
    host.show();
    QApplication::processEvents();
    presentation->beginLineBoxSelection(QPointF(5.0, 5.0));
    presentation->updateLineBoxSelection(QRectF(5.0, 5.0, 240.0, 110.0));
    layer.updateSelection();
    const QPainterPath path =
        layer.selectionPreviewPathForTesting(ScreenshotOcrLineSelectionPreview::Select);
    require(path.fillRule() == Qt::WindingFill && path.contains(QPointF(130.0, 60.0)),
            "reversed overlapping OCR quads must retain filled preview coverage");
    const QImage preview = renderOcrSelectionLayer(layer, 1.5);
    const QColor expected = sourceOverOpaqueBackground(
        QColor(0x40, 0x96, 0xff, 0x33),
        sourceOverOpaqueBackground(QColor(0x52, 0xc4, 0x1a, 0x33), QColor(Qt::white)));
    require(preview.pixelColor(195, 90) == expected,
            "overlapping previews must retain one consistent twenty-percent green fill");
    presentation->updateLineBoxSelection(QRectF(5.0, 5.0, 80.0, 110.0));
    layer.updateSelection();
    const QImage shrunk = renderOcrSelectionLayer(layer, 1.5);
    require(shrunk.pixelColor(285, 90) == QColor(Qt::white),
            "shrinking a batch must remove the deselected block's previous pixels");
}

void ocrLineBoxDamageClampsHugeGeometryAndRejectsNonfiniteQuads() {
    QWidget host;
    host.resize(300, 200);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = host.rect();
    ScreenshotOcrLine giant;
    giant.text = QStringLiteral("X");
    giant.quad = {{-1.0e12, 40.0}, {1.0e12, 40.0}, {1.0e12, 80.0}, {-1.0e12, 80.0}};
    presentation->lines.push_back(giant);
    ScreenshotOcrLine invalid = giant;
    invalid.quad[0].setX(std::numeric_limits<qreal>::quiet_NaN());
    presentation->lines.push_back(invalid);
    layer.setPresentation(presentation, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly);
    layer.synchronize(QTransform(), host.rect());
    host.show();
    QApplication::processEvents();
    CanvasPaintRegionObserver observer;
    layer.viewport()->installEventFilter(&observer);
    observer.begin();
    presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
    presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 100.0, 100.0));
    layer.updateSelection();
    QApplication::processEvents();
    QApplication::processEvents();
    const QRegion visibleStrip(QRect(0, 38, 300, 44));
    require(visibleStrip.subtracted(observer.region()).isEmpty() &&
                !observer.region().contains(QPoint(150, 180)),
            "giant quad damage must clamp to the viewport before integer conversion");
    const QPainterPath path =
        layer.selectionPreviewPathForTesting(ScreenshotOcrLineSelectionPreview::Select);
    require(!path.isEmpty(), "a visible giant quad must retain its selection preview");
    for (int index = 0; index < path.elementCount(); ++index) {
        const auto element = path.elementAt(index);
        require(std::isfinite(element.x) && std::isfinite(element.y),
                "nonfinite OCR geometry must never enter prepared preview paths");
    }
    observer.begin();
    presentation->cancelLineBoxSelection();
    layer.updateSelection();
    QApplication::processEvents();
    QApplication::processEvents();
    require(visibleStrip.subtracted(observer.region()).isEmpty() &&
                layer.selectionPreviewPathForTesting(ScreenshotOcrLineSelectionPreview::Select)
                    .isEmpty(),
            "cancelling a giant preview repaints the entire visible strip");
    layer.viewport()->removeEventFilter(&observer);
}

void ocrLineBoxSelectionPreservesRendererBackgroundCaches() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(400, 310);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(150.0, 110.0, 1.0),
            "the OCR cache fixture initializes its camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage screenshot(300, 220, QImage::Format_ARGB32_Premultiplied);
    screenshot.fill(Qt::white);
    const QRectF imageRect(screenshot.rect());
    renderer.setImage(screenshot, imageRect);
    auto presentation = ocrLineBoxRenderingPresentation();
    renderer.setOcrPresentation(presentation);
    QRectF filteredRect;
    renderer.setOcrFilteredImage(
        testRenderOcrFilteredImage(screenshot, imageRect, *presentation, Qt::white, &filteredRect),
        filteredRect);
    canvas.show();
    QApplication::processEvents();
    const QImage committed = renderCanvas(canvas);
    const auto contentRevision = renderer.contentRevision();
    const auto originalRevision = renderer.originalBackgroundRevision();
    const auto filteredKey = renderer.ocrFilteredImage().cacheKey();
    const auto geometryCount = renderer.ocrGeometrySynchronizationCountForTesting();
    require(!renderer.ocrFilteredImage().isNull() && geometryCount == 4,
            "the OCR cache fixture prepares a filtered background and each text layout");
    const auto requireStableCaches = [&]() {
        require(renderer.contentRevision() == contentRevision &&
                    renderer.originalBackgroundRevision() == originalRevision &&
                    renderer.ocrFilteredImage().cacheKey() == filteredKey &&
                    renderer.ocrGeometrySynchronizationCountForTesting() == geometryCount,
                "box preview, commit and cancel must preserve background caches and text geometry");
    };
    presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
    renderer.updateOcrSelection();
    for (const qreal height : {45.0, 46.0, 100.0, 45.0}) {
        presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, height));
        renderer.updateOcrSelection();
        require(renderCanvas(canvas) != committed,
                "the cache fixture must display each box selection preview");
        requireStableCaches();
    }
    presentation->cancelLineBoxSelection();
    renderer.updateOcrSelection();
    require(renderCanvas(canvas) == committed,
            "renderer-hosted cancellation must restore the original committed pixels");
    requireStableCaches();
    presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
    presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 100.0));
    renderer.updateOcrSelection();
    presentation->finishLineBoxSelection();
    renderer.updateOcrSelection();
    static_cast<void>(renderCanvas(canvas));
    requireStableCaches();
    canvas.setCustomRenderer(nullptr);
}

void ocrGlyphDeviceCachesMatchDirectPaintingAndInvalidate() {
    using Rendering = ScreenshotOcrTextLayer::RenderingMode;
    auto& themeManager = adqt::theme::ThemeManager::instance();
    const auto originalScheme = themeManager.config().scheme;
    const QFont originalFont = QApplication::font();
    themeManager.setColorScheme(adqt::theme::ThemeScheme::Light);
    for (const auto rendering : {Rendering::Normal, Rendering::SelectionOnly}) {
        QWidget host;
        host.resize(400, 310);
        ScreenshotOcrTextLayer layer(&host);
        auto presentation = ocrLineBoxRenderingPresentation();
        layer.setPresentation(presentation, rendering);
        host.show();
        const auto compareWithDirect = [&](qreal dpr, bool cacheEligible = true) {
            const auto buildsBeforePaint = layer.glyphRasterBuildCount();
            const auto hitsBeforePaint = layer.glyphRasterHitCount();
            const QImage cached = renderOcrSelectionLayer(layer, dpr);
            const auto builds = layer.glyphRasterBuildCount();
            const auto hits = layer.glyphRasterHitCount();
            const auto backgroundBuilds = layer.backgroundRasterBuildCount();
            const bool usedCache = builds > buildsBeforePaint || hits > hitsBeforePaint;
            require(renderOcrSelectionLayer(layer, dpr) == cached &&
                        layer.glyphRasterBuildCount() == builds &&
                        layer.backgroundRasterBuildCount() == backgroundBuilds &&
                        (usedCache ? layer.glyphRasterHitCount() > hits
                                   : layer.glyphRasterHitCount() == hits),
                    "warm affine caches and direct perspective painting must retain exact pixels");
            layer.setGlyphCachingEnabledForTesting(false);
            const QImage direct = renderOcrSelectionLayer(layer, dpr);
            layer.setGlyphCachingEnabledForTesting(true);
            const auto solidPixel = [](QColor foreground, QColor background) {
                QImage sample(1, 1, QImage::Format_ARGB32_Premultiplied);
                sample.fill(background);
                QPainter painter(&sample);
                painter.fillRect(sample.rect(), foreground);
                painter.end();
                return sample.pixelColor(0, 0);
            };
            std::vector<QColor> backgrounds{QColor(Qt::white)};
            for (const QColor fill :
                 {QColor(0x52, 0xc4, 0x1a, 0x33), QColor(0xff, 0x4d, 0x4f, 0x33)}) {
                backgrounds.push_back(solidPixel(fill, Qt::white));
            }
            for (std::size_t index = 0, count = backgrounds.size(); index < count; ++index) {
                backgrounds.push_back(
                    solidPixel(QColor(0x40, 0x96, 0xff, 0x33), backgrounds[index]));
            }
            std::vector<QColor> solidColors;
            const QPalette palette = layer.palette();
            QColor highlight = palette.highlight().color();
            if (rendering == Rendering::SelectionOnly) {
                highlight.setAlphaF(0.4F);
            }
            for (const QColor background : backgrounds) {
                solidColors.push_back(background);
                solidColors.push_back(solidPixel(layer.textColor(), background));
                const QColor selectedBackground = solidPixel(highlight, background);
                solidColors.push_back(selectedBackground);
                solidColors.push_back(
                    solidPixel(palette.highlightedText().color(), selectedBackground));
            }
            bool matchesDirect = true;
            if (cached != direct) {
                qsizetype differingPixels = 0;
                int maximumDifference = 0;
                QPoint first;
                for (int y = 0; y < cached.height(); ++y) {
                    for (int x = 0; x < cached.width(); ++x) {
                        const QColor a = cached.pixelColor(x, y);
                        const QColor b = direct.pixelColor(x, y);
                        if (a == b) {
                            continue;
                        }
                        if (differingPixels == 0) {
                            first = QPoint(x, y);
                        }
                        ++differingPixels;
                        const int difference =
                            std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()),
                                      qAbs(a.blue() - b.blue()), qAbs(a.alpha() - b.alpha())});
                        maximumDifference = std::max(maximumDifference, difference);
                        const bool solid = std::find(solidColors.begin(), solidColors.end(), b) !=
                                           solidColors.end();
                        bool edge = false;
                        for (int dy = -1; dy <= 1 && !edge; ++dy) {
                            for (int dx = -1; dx <= 1; ++dx) {
                                if (direct.rect().contains(x + dx, y + dy)) {
                                    const QColor adjacent = direct.pixelColor(x + dx, y + dy);
                                    edge |= qAbs(adjacent.red() - b.red()) > 1 ||
                                            qAbs(adjacent.green() - b.green()) > 1 ||
                                            qAbs(adjacent.blue() - b.blue()) > 1 ||
                                            qAbs(adjacent.alpha() - b.alpha()) > 1;
                                }
                            }
                        }
                        matchesDirect &= difference <= 1 && !solid && edge;
                    }
                }
                if (!matchesDirect) {
                    std::cerr << "OCR cached/direct mismatch: mode=" << static_cast<int>(rendering)
                              << " dpr=" << dpr << " pixels=" << differingPixels
                              << " max_channel_difference=" << maximumDifference
                              << " first=" << first.x() << ',' << first.y() << " cached="
                              << cached.pixelColor(first).name(QColor::HexArgb).toStdString()
                              << " direct="
                              << direct.pixelColor(first).name(QColor::HexArgb).toStdString()
                              << '\n';
                    const auto items = layer.scene()->items();
                    const auto glyph =
                        std::find_if(items.begin(), items.end(),
                                     [](const auto* item) { return item->zValue() == 0.0; });
                    if (glyph != items.end()) {
                        const auto transform = (*glyph)->sceneTransform();
                        std::cerr << "OCR glyph transform: " << transform.m11() << ','
                                  << transform.m12() << ',' << transform.m13() << ','
                                  << transform.m21() << ',' << transform.m22() << ','
                                  << transform.m23() << ',' << transform.m31() << ','
                                  << transform.m32() << ',' << transform.m33() << '\n';
                    }
                }
            }
            require(
                usedCache ? matchesDirect : cached == direct,
                "glyph caches must retain exact solids and permit only one-level AA edge rounding");
            require((cacheEligible || !usedCache) && (!usedCache || layer.glyphRasterBytes() > 0) &&
                        layer.glyphRasterBytes() + layer.previewRasterBytes() +
                                layer.backgroundRasterBytes() <=
                            64 * 1024 * 1024,
                    "glyph and preview rasters must share the surface's bounded local budget");
        };
        for (const auto& transform :
             {QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5),
              QTransform(1.12, 0.13, -0.09, 1.15, 22.25, 6.75),
              QTransform(1.12, 0.13, 0.00008, -0.09, 1.15, 0.00012, 22.25, 6.75, 1.0)}) {
            layer.synchronize(transform, host.rect());
            QApplication::processEvents();
            for (const qreal dpr : {1.0, 1.5, 2.0}) {
                compareWithDirect(dpr, transform.isAffine());
            }
        }
        layer.synchronize(QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5), host.rect());
        presentation->selectAll();
        layer.updateSelection();
        compareWithDirect(1.5);
        const auto selectedBuilds = layer.glyphRasterBuildCount();
        QPalette palette = layer.palette();
        palette.setColor(QPalette::Highlight, QColor(71, 29, 137));
        palette.setColor(QPalette::HighlightedText, QColor(255, 230, 110));
        layer.setPalette(palette);
        compareWithDirect(1.5);
        require(layer.glyphRasterBuildCount() > selectedBuilds,
                "a selection palette change must invalidate cached selected pixels");
        presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
        presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 100.0));
        layer.updateSelection();
        compareWithDirect(1.5);
        const auto previewBuilds = layer.glyphRasterBuildCount();
        presentation->cancelLineBoxSelection();
        layer.updateSelection();
        compareWithDirect(1.5);
        require(layer.glyphRasterBuildCount() == previewBuilds,
                "entering and leaving a box preview must reuse cached committed glyph pixels");

        // A whole-line highlight can cover the same quad after text replacement.
        // Select a prefix so its changed width is visible in SelectionOnly as well.
        presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 0});
        presentation->updateTextSelection(ScreenshotOcrTextPosition{1, 5});
        presentation->finishTextSelection();
        layer.updateSelection();
        const QImage beforeTextReplacement = renderOcrSelectionLayer(layer, 1.5);
        const auto textBuilds = layer.glyphRasterBuildCount();
        const auto textGeometry = layer.geometrySynchronizationCount();
        const auto textBytes = layer.glyphRasterBytes();
        presentation->setLineText(1, QStringLiteral("Changed translated text"));
        layer.updateLineText(1);
        require(layer.geometrySynchronizationCount() == textGeometry + 1 &&
                    layer.glyphRasterBuildCount() == textBuilds &&
                    layer.glyphRasterBytes() < textBytes,
                "a streaming replacement must reconfigure only its glyph and discard its cached "
                "pixels before painting");
        compareWithDirect(1.5);
        require(renderOcrSelectionLayer(layer, 1.5) != beforeTextReplacement,
                "streaming replacement must update visible glyphs and partial selection geometry");
        presentation->selectAll();
        layer.updateSelection();
        presentation->setLineText(
            0, QStringLiteral("A long original OCR line constrained by the source box width"));
        const auto sourceLines = presentation->lines;
        QVector<QVector<int>> sourceIndices;
        for (int index = 0; index < sourceLines.size(); ++index)
            sourceIndices.push_back({index});
        prepareScreenshotOcrTranslationLayout(presentation->lines, sourceLines, sourceIndices,
                                              QApplication::font());
        presentation->setLineText(0, QStringLiteral("M"));
        layer.updateLineText(0);
        compareWithDirect(1.5);
        const auto fontCap = presentation->lines[0].fontSizeCapRatio;
        require(fontCap.has_value(), "live translation must retain its source font cap");
        const auto cappedRaster = renderOcrSelectionLayer(layer, 1.5);
        presentation->lines[0].fontSizeCapRatio.reset();
        layer.updateLineText(0);
        require(renderOcrSelectionLayer(layer, 1.5) != cappedRaster,
                "removing the cap must reveal the short-text enlargement regression");
        presentation->lines[0].fontSizeCapRatio = fontCap;
        layer.updateLineText(0);
        require(renderOcrSelectionLayer(layer, 1.5) == cappedRaster,
                "cap-only changes must invalidate both shaping and device glyph caches");
        const auto fontBuilds = layer.glyphRasterBuildCount();
        QFont boldFont = originalFont;
        boldFont.setBold(!originalFont.bold());
        QApplication::setFont(boldFont);
        QApplication::processEvents();
        compareWithDirect(1.5);
        require(layer.glyphRasterBuildCount() > fontBuilds,
                "an application font change must rebuild text appearance and device rasters");
        const auto themeBuilds = layer.glyphRasterBuildCount();
        themeManager.setColorScheme(adqt::theme::ThemeScheme::Dark);
        compareWithDirect(1.5);
        require(layer.glyphRasterBuildCount() > themeBuilds &&
                    layer.textColor() == themeManager.resolveTheme(&layer).colorText,
                "a theme change must refresh cached text colors");
        presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
        presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 100.0));
        layer.updateSelection();
        const QImage beforeEviction = renderOcrSelectionLayer(layer, 1.5);
        // Natural tracking can make all visible entries fit below a fixed budget. Evict them
        // explicitly before checking that a bounded cache rebuilds exactly the same pixels.
        constexpr qsizetype evictionBudget = 128 * 1024;
        layer.setRasterCacheBudgetForTesting(0);
        require(layer.glyphRasterBytes() + layer.previewRasterBytes() +
                        layer.backgroundRasterBytes() ==
                    0,
                "a zero shared budget must immediately evict every raster entry");
        layer.setRasterCacheBudgetForTesting(evictionBudget);
        const auto buildsBeforeEviction = layer.glyphRasterBuildCount() +
                                          layer.previewRasterBuildCount() +
                                          layer.backgroundRasterBuildCount();
        require(renderOcrSelectionLayer(layer, 1.5) == beforeEviction,
                "evicted glyph and preview rasters must rebuild identical pixels");
        require(layer.glyphRasterBuildCount() + layer.previewRasterBuildCount() +
                        layer.backgroundRasterBuildCount() >
                    buildsBeforeEviction,
                "eviction must force a visible glyph or preview raster to rebuild");
        require(layer.glyphRasterBytes() + layer.previewRasterBytes() +
                        layer.backgroundRasterBytes() <=
                    evictionBudget,
                "rebuilt glyph and preview rasters must respect the reduced budget");
        layer.clearPresentation();
        require(layer.glyphRasterBytes() == 0 && layer.previewRasterBytes() == 0 &&
                    layer.backgroundRasterBytes() == 0,
                "clearing recognition must release all locally retained glyph and preview rasters");

        layer.setRasterCacheBudgetForTesting(64 * 1024 * 1024);
        auto paragraph = std::make_shared<ScreenshotOcrPresentation>();
        paragraph->selection = host.rect();
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Translated source rows retain their exact selected backgrounds "
                                   "and preserve the shorter final row");
        line.paragraph = true;
        line.quad = {QPointF(30.0, 25.0), QPointF(250.0, 25.0), QPointF(250.0, 120.0),
                     QPointF(30.0, 120.0)};
        for (const QRectF row : {QRectF(30.0, 25.0, 220.0, 20.0), QRectF(30.0, 60.0, 220.0, 20.0),
                                 QRectF(30.0, 100.0, 145.0, 20.0)}) {
            QPolygonF quad(row);
            quad.removeLast();
            line.sourceLineQuads.push_back(quad);
        }
        paragraph->lines.push_back(line);
        paragraph->prepareForRendering();
        paragraph->selectAll();
        ScreenshotOcrTextLayout paragraphLayout;
        QTransform paragraphTransform;
        require(configureScreenshotOcrTextLayout(
                    paragraphLayout, line, QTransform(), QApplication::font(), layer.textColor(),
                    paragraph->textSelectionForLine(0), &paragraphTransform) &&
                    !paragraphLayout.usesSourceRows(),
                "the longer translated paragraph must exercise ordinary paragraph reflow");
        layer.setPresentation(paragraph, rendering);
        const auto paragraphBuilds = layer.glyphRasterBuildCount();
        for (const auto& transform :
             {QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5),
              QTransform(1.12, 0.13, -0.09, 1.15, 22.25, 6.75),
              QTransform(1.12, 0.13, 0.00008, -0.09, 1.15, 0.00012, 22.25, 6.75, 1.0)}) {
            layer.synchronize(transform, host.rect());
            QApplication::processEvents();
            for (const qreal dpr : {1.0, 1.5, 2.0}) {
                compareWithDirect(dpr, transform.isAffine());
            }
        }
        require(layer.glyphRasterBuildCount() > paragraphBuilds,
                "the selected reflowed paragraph fixture must exercise device raster painting");

        paragraph->setLineText(
            0, QStringLiteral("These words should fill the original rows with readable spacing"));
        layer.updateLineText(0);
        require(configureScreenshotOcrTextLayout(
                    paragraphLayout, paragraph->lines.constFirst(), QTransform(),
                    QApplication::font(), layer.textColor(), paragraph->textSelectionForLine(0),
                    &paragraphTransform) &&
                    paragraphLayout.usesSourceRows(),
                "the shorter translation must exercise fitted source-row clipping");
        const auto sourceRowBuilds = layer.glyphRasterBuildCount();
        for (const auto& transform :
             {QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5),
              QTransform(1.12, 0.13, -0.09, 1.15, 22.25, 6.75),
              QTransform(1.12, 0.13, 0.00008, -0.09, 1.15, 0.00012, 22.25, 6.75, 1.0)}) {
            layer.synchronize(transform, host.rect());
            QApplication::processEvents();
            for (const qreal dpr : {1.0, 1.5, 2.0}) {
                compareWithDirect(dpr, transform.isAffine());
            }
        }
        require(layer.glyphRasterBuildCount() > sourceRowBuilds,
                "the selected source-row paragraph fixture must exercise device raster painting");
        layer.clearPresentation();
        require(layer.glyphRasterBytes() == 0 && layer.previewRasterBytes() == 0 &&
                    layer.backgroundRasterBytes() == 0,
                "clearing fitted source rows must also release their device rasters");
        QApplication::setFont(originalFont);
        themeManager.setColorScheme(adqt::theme::ThemeScheme::Light);
    }
    themeManager.setColorScheme(originalScheme);
}

void ocrGlyphCachesCropTransparentMarginsWithoutChangingPhase() {
    const QFont originalFont = QApplication::font();
    QFont trueTypeFont = originalFont;
#ifdef Q_OS_WIN
    trueTypeFont.setFamily(QStringLiteral("Segoe UI"));
#endif
    require(!QRawFont::fromFont(trueTypeFont).fontTable("glyf").isEmpty(),
            "the glyph margin fixture must use verified TrueType outlines");
    QApplication::setFont(trueTypeFont);
    for (const qreal dpr : {1.0, 1.5, 2.0}) {
        QWidget host;
        host.resize(360, 230);
        ScreenshotOcrTextLayer layer(&host);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = host.rect();
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Margin glyphs with room");
        line.backgroundFillColor = Qt::white;
        line.quad = {{20.0, 20.0}, {320.0, 20.0}, {320.0, 110.0}, {20.0, 110.0}};
        presentation->lines.push_back(line);
        layer.setPresentation(presentation);
        layer.synchronize(QTransform(1.0, 0.03, 0.05, 1.0, 0.25, 0.5), host.rect());
        host.ensurePolished();
        layer.viewport()->resize(host.size());
        QGraphicsItem* glyph = nullptr;
        for (QGraphicsItem* item : layer.scene()->items()) {
            if (item->zValue() == 0.0) {
                glyph = item;
            }
        }
        require(glyph != nullptr, "the margin fixture must contain one fitted glyph item");
        const QTransform device =
            glyph->sceneTransform() * layer.viewportTransform() * QTransform::fromScale(dpr, dpr);
        const QRect fullBounds =
            device.mapRect(glyph->boundingRect()).adjusted(-1, -1, 1, 1).toAlignedRect();
        const qsizetype fullBytes = qsizetype(fullBounds.width()) * fullBounds.height() * 4;
        QImage first(QSize(qCeil(host.width() * dpr), qCeil(host.height() * dpr)),
                     QImage::Format_ARGB32_Premultiplied);
        first.setDevicePixelRatio(dpr);
        first.fill(Qt::white);
        {
            QPainter painter(&first);
            const QPointF center =
                layer.viewportTransform().map(glyph->sceneBoundingRect().center());
            painter.setClipRect(QRectF(center - QPointF(2, 2), QSizeF(4, 4)));
            layer.viewport()->render(&painter);
        }
        require(layer.glyphRasterBuildCount() == 1 && layer.glyphRasterBytes() < fullBytes,
                "a clipped cold paint must retain only the glyph's nontransparent image extent");
        const auto builds = layer.glyphRasterBuildCount();
        const auto hits = layer.glyphRasterHitCount();
        const auto geometry = layer.geometrySynchronizationCount();
        const QImage whole = renderOcrSelectionLayer(layer, dpr);
        require(layer.glyphRasterBuildCount() == builds && layer.glyphRasterHitCount() > hits,
                "cropped rasters must reuse their complete glyph pixels on whole exposure");
        for (int y = 0; y < whole.height(); ++y) {
            for (int x = 0; x < whole.width(); ++x) {
                const QColor pixel = whole.pixelColor(x, y);
                require(pixel.red() == pixel.green() && pixel.green() == pixel.blue(),
                        "transformed black glyphs must retain portable grayscale coverage");
            }
        }
        const auto trimmedBytes = layer.glyphRasterBytes();
        layer.setRasterMarginTrimmingEnabledForTesting(false);
        require(renderOcrSelectionLayer(layer, dpr) == whole &&
                    layer.glyphRasterBytes() > trimmedBytes,
                "cropped and freshly untrimmed cached glyphs must match bit-for-bit");
        layer.setGlyphCachingEnabledForTesting(false);
        const QImage direct = renderOcrSelectionLayer(layer, dpr);
        if (direct != whole) {
            qsizetype differences = 0;
            int maximum = 0;
            QPoint firstDifference;
            for (int y = 0; y < direct.height(); ++y) {
                for (int x = 0; x < direct.width(); ++x) {
                    const QColor cached = whole.pixelColor(x, y);
                    const QColor actual = direct.pixelColor(x, y);
                    if (cached == actual) {
                        continue;
                    }
                    if (differences++ == 0) {
                        firstDifference = QPoint(x, y);
                    }
                    maximum =
                        std::max(maximum, std::max({std::abs(cached.red() - actual.red()),
                                                    std::abs(cached.green() - actual.green()),
                                                    std::abs(cached.blue() - actual.blue()),
                                                    std::abs(cached.alpha() - actual.alpha())}));
                }
            }
            std::cerr << "OCR margin dpr=" << dpr << " direct_difference_pixels=" << differences
                      << " max_difference=" << maximum << " first=" << firstDifference.x() << ','
                      << firstDifference.y() << " cached="
                      << whole.pixelColor(firstDifference).name(QColor::HexArgb).toStdString()
                      << " direct="
                      << direct.pixelColor(firstDifference).name(QColor::HexArgb).toStdString()
                      << " image_dpi=" << whole.logicalDpiX() << ',' << whole.logicalDpiY()
                      << " viewport_dpi=" << layer.viewport()->logicalDpiX() << ','
                      << layer.viewport()->logicalDpiY()
                      << " viewport_dpr=" << layer.viewport()->devicePixelRatioF()
                      << " font=" << QApplication::font().toString().toStdString()
                      << " geometry_delta=" << layer.geometrySynchronizationCount() - geometry
                      << '\n';
        }
        require(direct == whole,
                "integer image offsets must preserve the direct black-glyph pixels exactly");
        require(layer.geometrySynchronizationCount() == geometry,
                "cropping cached image margins must never reshape the glyph layout");
        layer.clearPresentation();
        require(layer.glyphRasterBytes() == 0,
                "teardown must release all cropped glyph image bytes");
    }
    QApplication::setFont(originalFont);
}

void ocrGlyphCachingPreservesOriginalAndCffFontCoverage() {
    const QFont originalFont = QApplication::font();
    const QString text = QStringLiteral("Margin glyphs with room");
    const auto verify = [&](const QString& sample, ScreenshotOcrTextDirection direction,
                            bool sourceRows, bool expectCff) {
        QWidget host;
        host.resize(360, 230);
        ScreenshotOcrTextLayer layer(&host);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = host.rect();
        ScreenshotOcrLine line;
        line.text = sample;
        line.direction = direction;
        line.backgroundFillColor = Qt::white;
        line.quad = {{20.0, 20.0}, {320.0, 20.0}, {320.0, 110.0}, {20.0, 110.0}};
        line.paragraph = sourceRows;
        if (sourceRows) {
            for (const QRectF row :
                 {QRectF(20, 20, 300, 24), QRectF(20, 53, 300, 24), QRectF(20, 86, 300, 24)}) {
                QPolygonF quad(row);
                quad.removeLast();
                line.sourceLineQuads.push_back(quad);
            }
        }
        ScreenshotOcrTextLayout prepared;
        QTransform fit;
        require(configureScreenshotOcrTextLayout(prepared, line, QTransform(), QApplication::font(),
                                                 Qt::black, {}, &fit),
                "the font coverage fixture must shape its fitted text");
        require(prepared.glyphRasterBounds().contains(prepared.boundingRect()),
                "prepared raster geometry must retain the original ink clipping bounds");
        if (expectCff) {
            require(!prepared.glyphRasterCacheable(),
                    "actual CFF glyph runs must prepare destination-dependent direct painting");
        }
        presentation->lines.push_back(line);
        layer.setPresentation(presentation);
        layer.synchronize(QTransform(1.0, 0.03, 0.05, 1.0, 0.25, 0.5), host.rect());
        host.ensurePolished();
        layer.viewport()->resize(host.size());
        const auto geometry = layer.geometrySynchronizationCount();
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            layer.setGlyphCachingEnabledForTesting(true);
            const QImage cached = renderOcrSelectionLayer(layer, dpr);
            layer.setGlyphCachingEnabledForTesting(false);
            const QImage direct = renderOcrSelectionLayer(layer, dpr);
            if (cached != direct) {
                int maximum = 0;
                qsizetype differingPixels = 0;
                for (int y = 0; y < cached.height(); ++y) {
                    for (int x = 0; x < cached.width(); ++x) {
                        const QColor a = cached.pixelColor(x, y);
                        const QColor b = direct.pixelColor(x, y);
                        if (a != b) {
                            ++differingPixels;
                            maximum = std::max(maximum, std::max({std::abs(a.red() - b.red()),
                                                                  std::abs(a.green() - b.green()),
                                                                  std::abs(a.blue() - b.blue())}));
                        }
                    }
                }
                std::cerr << "OCR original coverage dpr=" << dpr
                          << " cacheable=" << prepared.glyphRasterCacheable()
                          << " differing_pixels=" << differingPixels
                          << " max_difference=" << maximum << '\n';
            }
            require(cached == direct,
                    "the original font and destination-dependent runs must retain exact pixels");
        }
        require(layer.geometrySynchronizationCount() == geometry,
                "font coverage decisions must remain prepared during painting");
        layer.synchronize(QTransform(1.0, 0.03, 0.05, 1.0, -60.25, -12.5), host.rect());
        const auto negativeGeometry = layer.geometrySynchronizationCount();
        const auto negativeBuilds = layer.glyphRasterBuildCount();
        layer.setGlyphCachingEnabledForTesting(true);
        const QImage negativeCached = renderOcrSelectionLayer(layer, 2.0);
        layer.setGlyphCachingEnabledForTesting(false);
        require(negativeCached == renderOcrSelectionLayer(layer, 2.0) &&
                    layer.glyphRasterBuildCount() == negativeBuilds &&
                    layer.geometrySynchronizationCount() == negativeGeometry,
                "negative device baselines must retain direct pixels without cache re-centering");
        if (!prepared.glyphRasterCacheable()) {
            require(layer.glyphRasterBuildCount() == 0 && layer.glyphRasterBytes() == 0 &&
                        layer.glyphDirectPaintCount() > 0,
                    "CFF foregrounds must retain direct painting without hidden raster work");
        }
    };
    verify(text, ScreenshotOcrTextDirection::Horizontal, false, false);
    for (const QString& family : QFontDatabase::families()) {
        QFont font(family);
        const QRawFont raw = QRawFont::fromFont(font);
        if (raw.fontTable("CFF ").isEmpty() && raw.fontTable("CFF2").isEmpty()) {
            continue;
        }
        char32_t character = 0;
        for (const char32_t candidate :
             {U'A', U'a', char32_t(0xf000), char32_t(0xe600), char32_t(0xe000)}) {
            if (raw.supportsCharacter(candidate)) {
                character = candidate;
                break;
            }
        }
        if (character == 0) {
            continue;
        }
        QApplication::setFont(font);
        const QString glyph = QString::fromUcs4(&character, 1);
        verify(glyph.repeated(4), ScreenshotOcrTextDirection::Horizontal, false, true);
        verify((glyph + QLatin1Char(' ')).repeated(12), ScreenshotOcrTextDirection::Horizontal,
               true, true);
        verify(glyph.repeated(4), ScreenshotOcrTextDirection::Vertical, false, true);
        break;
    }
    QApplication::setFont(originalFont);
}

void ocrDeviceCachesRetainWholeQuadsAfterClippedFirstPaint() {
    QWidget host;
    host.resize(400, 310);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = ocrLineBoxRenderingPresentation();
    layer.setPresentation(presentation);
    const QTransform transform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5);
    layer.synchronize(transform, host.rect());
    presentation->beginLineBoxSelection(QPointF(10.0, 10.0));
    presentation->updateLineBoxSelection(QRectF(10.0, 10.0, 260.0, 100.0));
    layer.updateSelection();
    host.ensurePolished();
    layer.viewport()->resize(host.size());
    require(layer.glyphRasterBuildCount() == 0 && layer.previewRasterBuildCount() == 0,
            "the clipped-first fixture must begin with cold device caches");

    constexpr qreal dpr = 1.5;
    QImage clipped(QSize(600, 465), QImage::Format_ARGB32_Premultiplied);
    clipped.setDevicePixelRatio(dpr);
    clipped.fill(Qt::white);
    {
        QPainter painter(&clipped);
        painter.setClipRect(QRectF(60.0, 46.0, 4.0, 4.0));
        layer.viewport()->render(&painter);
    }
    const QRect physicalClip(90, 69, 6, 6);
    for (int y = 0; y < clipped.height(); ++y) {
        for (int x = 0; x < clipped.width(); ++x) {
            require(physicalClip.contains(x, y) || clipped.pixelColor(x, y) == QColor(Qt::white),
                    "cached blits must retain the caller's tiny external paint clip");
        }
    }
    require(layer.glyphRasterBuildCount() > 0 && layer.previewRasterBuildCount() > 0,
            "a clipped first paint must populate both glyph and preview device caches");
    const auto glyphBuilds = layer.glyphRasterBuildCount();
    const auto previewBuilds = layer.previewRasterBuildCount();
    const QImage full = renderOcrSelectionLayer(layer, dpr);
    require(layer.glyphRasterBuildCount() == glyphBuilds &&
                layer.previewRasterBuildCount() == previewBuilds,
            "expanding exposure must reuse complete cached rasters without rebuilding them");

    QWidget referenceHost;
    referenceHost.resize(host.size());
    ScreenshotOcrTextLayer reference(&referenceHost);
    reference.setPresentation(presentation);
    reference.synchronize(transform, referenceHost.rect());
    // Hidden child layouts have not received their first resize yet. Match both viewport sizes
    // before allocating the reference image, while retaining entirely cold device rasters.
    referenceHost.ensurePolished();
    reference.viewport()->resize(layer.viewport()->size());
    const QImage fresh = renderOcrSelectionLayer(reference, dpr);
    if (full != fresh) {
        qsizetype differingPixels = 0;
        int maximumDifference = 0;
        QPoint first;
        const QSize common = full.size().boundedTo(fresh.size());
        for (int y = 0; y < common.height(); ++y) {
            for (int x = 0; x < common.width(); ++x) {
                const QColor a = full.pixelColor(x, y);
                const QColor b = fresh.pixelColor(x, y);
                if (a == b) {
                    continue;
                }
                if (differingPixels == 0) {
                    first = QPoint(x, y);
                }
                ++differingPixels;
                maximumDifference =
                    std::max(maximumDifference,
                             std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()),
                                       qAbs(a.blue() - b.blue()), qAbs(a.alpha() - b.alpha())}));
            }
        }
        std::cerr << "OCR clipped-first/full mismatch: full=" << full.width() << 'x'
                  << full.height() << " fresh=" << fresh.width() << 'x' << fresh.height()
                  << " pixels=" << differingPixels
                  << " max_channel_difference=" << maximumDifference << " first=" << first.x()
                  << ',' << first.y()
                  << " populated=" << full.pixelColor(first).name(QColor::HexArgb).toStdString()
                  << " fresh=" << fresh.pixelColor(first).name(QColor::HexArgb).toStdString()
                  << '\n';
    }
    require(full == fresh,
            "caches populated through tiny exposure must match a fresh full-frame paint exactly");
}

void ocrBackgroundRastersPreserveSourceRowExposureAndDpi() {
    QWidget host;
    host.resize(400, 310);
    ScreenshotOcrTextLayer layer(&host);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = host.rect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("These words should fill the original rows with readable spacing");
    line.paragraph = true;
    line.quad = {QPointF(30.0, 25.0), QPointF(250.0, 25.0), QPointF(250.0, 120.0),
                 QPointF(30.0, 120.0)};
    for (const QRectF row : {QRectF(30.0, 25.0, 220.0, 20.0), QRectF(30.0, 60.0, 220.0, 20.0),
                             QRectF(30.0, 100.0, 145.0, 20.0)}) {
        QPolygonF quad(row);
        quad.removeLast();
        line.sourceLineQuads.push_back(quad);
    }
    presentation->lines.push_back(line);
    presentation->prepareForRendering();
    presentation->selectAll();
    layer.setPresentation(presentation);
    layer.synchronize(QTransform(1.25, 0.0, 0.0, 1.25, 7.25, 9.5), host.rect());
    host.ensurePolished();
    layer.viewport()->resize(host.size());
    ScreenshotOcrTextLayout layout;
    QTransform textTransform;
    require(configureScreenshotOcrTextLayout(
                layout, line, QTransform(), QApplication::font(), layer.textColor(),
                presentation->textSelectionForLine(0), &textTransform) &&
                layout.usesSourceRows() && layer.backgroundRasterBuildCount() == 0,
            "the background exposure fixture must start with fitted rows and cold rasters");

    const auto render = [&](bool clipped, bool customDpi = false) {
        QImage output(QSize(600, 465), QImage::Format_ARGB32_Premultiplied);
        output.setDevicePixelRatio(1.5);
        if (customDpi) {
            output.setDotsPerMeterX(output.dotsPerMeterX() * 5 / 4);
            output.setDotsPerMeterY(output.dotsPerMeterY() * 5 / 4);
        }
        output.fill(Qt::white);
        QPainter painter(&output);
        painter.setRenderHints(layer.renderHints());
        if (clipped) {
            painter.setClipRect(QRectF(60.0, 46.0, 12.0, 8.0));
        }
        if (customDpi) {
            // QWidget paint events report the widget's logical DPI even when redirected into
            // an image. Paint the actual glyph item to exercise a non-default target device.
            for (QGraphicsItem* item : layer.scene()->items()) {
                if (item->zValue() == 0.0) {
                    painter.save();
                    painter.setWorldTransform(item->sceneTransform());
                    QStyleOptionGraphicsItem option;
                    item->paint(&painter, &option, layer.viewport());
                    painter.restore();
                }
            }
        } else {
            layer.viewport()->render(&painter);
        }
        return output;
    };
    const QImage clipped = render(true);
    const QRect exposure(90, 69, 18, 12);
    for (int y = 0; y < clipped.height(); ++y) {
        for (int x = 0; x < clipped.width(); ++x) {
            require(exposure.contains(x, y) || clipped.pixelColor(x, y) == QColor(Qt::white),
                    "source-row restores must never clear an external clip on later rows");
        }
    }
    require(layer.backgroundRasterBuildCount() > 0 && layer.backgroundRasterBytes() > 0,
            "a clipped first paint must prepare complete source-row background rasters");
    const auto builds = layer.backgroundRasterBuildCount();
    const auto hits = layer.backgroundRasterHitCount();
    const QImage whole = render(false);
    require(layer.backgroundRasterBuildCount() == builds && layer.backgroundRasterHitCount() > hits,
            "whole exposure must reuse the independently prepared source-row rasters");
    layer.setBackgroundRasterCachingEnabledForTesting(false);
    const QImage directWhole = render(false);
    const QImage directClipped = render(true);
    if (directWhole != whole || directClipped != clipped) {
        const QImage& expected = directWhole != whole ? directWhole : directClipped;
        const QImage& actual = directWhole != whole ? whole : clipped;
        qsizetype differences = 0;
        int maximum = 0;
        QPoint first;
        for (int y = 0; y < actual.height(); ++y) {
            for (int x = 0; x < actual.width(); ++x) {
                const QColor left = actual.pixelColor(x, y);
                const QColor right = expected.pixelColor(x, y);
                if (left == right) {
                    continue;
                }
                if (differences++ == 0) {
                    first = QPoint(x, y);
                }
                maximum = std::max(maximum, std::max({std::abs(left.red() - right.red()),
                                                      std::abs(left.green() - right.green()),
                                                      std::abs(left.blue() - right.blue()),
                                                      std::abs(left.alpha() - right.alpha())}));
            }
        }
        std::cerr << "OCR background pixels=" << differences << " max_difference=" << maximum
                  << " first=" << first.x() << ',' << first.y()
                  << " cached=" << actual.pixelColor(first).name(QColor::HexArgb).toStdString()
                  << " direct=" << expected.pixelColor(first).name(QColor::HexArgb).toStdString()
                  << '\n';
    }
    require(directWhole == whole && directClipped == clipped,
            "prepared and direct source-row backgrounds must match exactly for whole and clipped "
            "exposure");
    layer.setBackgroundRasterCachingEnabledForTesting(true);
    const auto dpiHits = layer.backgroundRasterHitCount();
    const auto dpiBuilds = layer.backgroundRasterBuildCount();
    const QImage differentDpi = render(false, true);
    require(layer.backgroundRasterHitCount() > dpiHits &&
                layer.backgroundRasterBuildCount() == dpiBuilds,
            "non-default logical DPI must reuse physical background pixels without logical DPI "
            "scaling");
    layer.setBackgroundRasterCachingEnabledForTesting(false);
    require(render(false, true) == differentDpi,
            "logical-DPI fallback must match direct source-row background pixels exactly");
    const qsizetype glyphBytes = layer.glyphRasterBytes();
    require(glyphBytes > 0, "the background eviction fixture must retain its current glyph raster");
    layer.setRasterCacheBudgetForTesting(glyphBytes);
    layer.setBackgroundRasterCachingEnabledForTesting(true);
    const auto glyphBuilds = layer.glyphRasterBuildCount();
    require(render(false) == whole && layer.glyphRasterBuildCount() == glyphBuilds &&
                layer.glyphRasterBytes() == glyphBytes && layer.backgroundRasterBytes() == 0,
            "background-raster admission must never evict the glyph being painted when only "
            "that glyph fits the cache budget");
    require(layer.glyphRasterBytes() + layer.previewRasterBytes() + layer.backgroundRasterBytes() <=
                64 * 1024 * 1024,
            "prepared backgrounds must share the bounded raster cache budget");
    layer.clearPresentation();
    require(layer.glyphRasterBytes() == 0 && layer.previewRasterBytes() == 0 &&
                layer.backgroundRasterBytes() == 0,
            "teardown must release source-row backgrounds and glyphs together");
}

void rendererResetReleasesOcrFilteredImages() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(64, 48);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "initialize OCR cleanup camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    canvas.show();
    QApplication::processEvents();

    for (const bool hasPresentation : {false, true}) {
        for (const bool visible : {true, false}) {
            std::weak_ptr<ScreenshotOcrPresentation> presentation;
            if (hasPresentation) {
                auto current = std::make_shared<ScreenshotOcrPresentation>();
                presentation = current;
                renderer.setOcrPresentation(std::move(current));
            }
            renderer.setOcrVisible(visible);

            int releasedImages = 0;
            auto* pixels = new uchar[16 * 12 * 4]{};
            auto* cleanupInfo = new std::pair<int*, uchar*>(&releasedImages, pixels);
            QImage filtered(
                pixels, 16, 12, 16 * 4, QImage::Format_RGBA8888,
                [](void* info) {
                    const auto* state = static_cast<std::pair<int*, uchar*>*>(info);
                    ++*state->first;
                    delete[] state->second;
                    delete state;
                },
                cleanupInfo);
            renderer.setOcrFilteredImage(std::move(filtered), QRectF(-8.0, -6.0, 16.0, 12.0));
            require(!renderer.ocrFilteredImage().isNull() && releasedImages == 0,
                    "the renderer must own filtered OCR pixels before capture cleanup");
            QApplication::processEvents();
            const auto contentRevision = renderer.contentRevision();
            const auto originalRevision = renderer.originalBackgroundRevision();
            observer.begin();

            renderer.reset();

            require(releasedImages == 1 && renderer.ocrFilteredImage().isNull(),
                    "renderer reset must release filtered OCR pixels before reuse");
            require(renderer.ocrFilteredCanvasRect().isEmpty(),
                    "renderer reset must discard the filtered OCR image geometry");
            require(presentation.expired(), "renderer reset must release its OCR presentation");
            require(renderer.contentRevision() > contentRevision &&
                        renderer.originalBackgroundRevision() > originalRevision,
                    "resetting image-only OCR state must invalidate cached canvas content");
            QApplication::processEvents();
            require(observer.region().contains(canvas.rect()),
                    "resetting image-only OCR state must repaint the cleared canvas");

            const auto clearedRevision = renderer.contentRevision();
            renderer.reset();
            require(releasedImages == 1 && renderer.contentRevision() == clearedRevision,
                    "an already empty renderer reset must not release or invalidate content twice");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void originalImageVisibilityPreservesLatestOcrRendering() {
    using Renderer = ScreenshotCanvasRenderer;
    for (const bool pinned : {false, true}) {
        for (const auto mode : {Renderer::OcrPresentationMode::BackgroundOnly,
                                Renderer::OcrPresentationMode::BackgroundAndText}) {
            SnowCanvasRuntime canvasRuntime;
            SnowCanvasWidget canvas{canvasRuntime};
            canvas.resize(100, 60);
            canvas.setClearBackgroundEnabled(false);
            require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera updates");
            Renderer renderer(canvas);
            canvas.setCustomRenderer(&renderer);
            canvas.show();
            QApplication::processEvents();
            const QRectF rect(-50, -30, 100, 60);
            QImage original(100, 60, QImage::Format_ARGB32_Premultiplied);
            original.fill(Qt::blue);
            renderer.setImage(original, rect);
            if (pinned) {
                renderer.setPinnedResultSurface(rect);
            }
            const auto baseline = renderCanvas(canvas);
            auto presentation = std::make_shared<ScreenshotOcrPresentation>();
            presentation->selection = rect.toRect();
            presentation->lines.push_back({QStringLiteral("OCR"), 0.99,
                                           QPolygonF{QPointF(-40, -10), QPointF(40, -10),
                                                     QPointF(40, 10), QPointF(-40, 10)}});
            renderer.setOcrPresentation(presentation, mode);
            QImage filtered(original.size(), original.format());
            filtered.fill(Qt::red);
            renderer.setOcrFilteredImage(filtered, rect);
            require(renderCanvas(canvas) != baseline, "recognition changes the displayed pixels");
            renderer.setOcrVisible(false);
            require(renderCanvas(canvas) == baseline,
                    "original-image mode restores every source pixel");
            renderer.setOcrPresentation(presentation, mode);
            filtered.fill(Qt::green);
            renderer.setOcrFilteredImage(filtered, rect);
            require(renderCanvas(canvas) == baseline, "asynchronous updates remain invisible");
            require(!renderer.ocrTextPositionAt(QPointF(0, 0), true).valid(),
                    "hidden OCR does not participate in text hit testing");
            renderer.setOcrVisible(true);
            require(renderCanvas(canvas).pixelColor(5, 5) == QColor(Qt::green),
                    "revealing OCR restores the latest filtered image");
            canvas.setCustomRenderer(nullptr);
        }
    }
}

void ocrPresentationRendersWhileCanvasContentIsHidden() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 80);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();
    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    const QRectF screenshotCanvasRect(-40.0, -40.0, 80.0, 80.0);
    renderer.setImage(screenshot, screenshotCanvasRect);

    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(-20, -10, 40, 20);
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Wj");
    line.quad = QPolygonF({
        QPointF(-16.0, -8.0),
        QPointF(16.0, -8.0),
        QPointF(16.0, 8.0),
        QPointF(-16.0, 8.0),
    });
    presentation->lines.push_back(line);
    renderer.setOcrPresentation(presentation,
                                ScreenshotCanvasRenderer::OcrPresentationMode::BackgroundOnly);
    QRectF filteredCanvasRect;
    renderer.setOcrFilteredImage(testRenderOcrFilteredImage(screenshot, screenshotCanvasRect,
                                                            *presentation, QColor(Qt::white),
                                                            &filteredCanvasRect),
                                 filteredCanvasRect);
    require(canvas.findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer")) == nullptr,
            "background-only OCR should not create a text layer on the screenshot canvas");
    renderer.clearOcrPresentation();
    renderer.setOcrPresentation(presentation);
    renderer.setOcrFilteredImage(testRenderOcrFilteredImage(screenshot, screenshotCanvasRect,
                                                            *presentation, QColor(Qt::white),
                                                            &filteredCanvasRect),
                                 filteredCanvasRect);
    require(ocrTextItemCount(canvas) == 1,
            "each OCR line should use one layout-backed graphics item");
    canvas.setCanvasContentVisible(false);

    const QImage output = renderCanvas(canvas);
    const quint64 initialGeometrySynchronizationCount =
        renderer.ocrGeometrySynchronizationCountForTesting();
    require(initialGeometrySynchronizationCount == 1,
            "the initial OCR frame should synchronize each text item once");
    require(renderCanvas(canvas) == output &&
                renderer.ocrGeometrySynchronizationCountForTesting() ==
                    initialGeometrySynchronizationCount,
            "a stable OCR frame should reuse text geometry without resynchronizing it");
    require(output.pixelColor(20, 31) == QColor(0, 80, 240),
            "OCR fill must preserve pixels beyond the expanded erase margin");
    require(output.pixelColor(10, 10) == QColor(0, 80, 240),
            "OCR fill should preserve screenshot pixels outside the selected region");
    bool foundRegionFilter = false;
    for (int y = 32; y < 49 && !foundRegionFilter; ++y) {
        for (int x = 31; x < 58; ++x) {
            const QColor color = output.pixelColor(x, y);
            if (color.red() > 20 && color.green() > 100 && color.blue() > 200) {
                foundRegionFilter = true;
                break;
            }
        }
    }
    require(foundRegionFilter,
            "OCR regions should be blurred and blended toward the theme background inside "
            "recognized quads");
    const QRect paintedTextBounds = paintedInkBounds(output, QRect(24, 32, 32, 16), 80);
    require(!paintedTextBounds.isEmpty(),
            "OCR graphics items should render text over the region fill");
    require(paintedTextBounds.width() >= 30 && paintedTextBounds.height() >= 13,
            "source OCR text must fill the detected width at its fitted height");
    require(std::abs(paintedTextBounds.left() - 24) <= 1,
            "fitted source OCR text must remain left-aligned");
    auto* textLayer = canvas.findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
    require(textLayer != nullptr && textLayer->isVisible(),
            "OCR text widgets should live in a visible layer above the canvas");
    require(!textLayer->scene()->items().isEmpty() &&
                textLayer->scene()->items().constFirst()->sceneBoundingRect().width() >= 31.0,
            "fitted source glyphs must preserve the original recognition region for hit testing");

    const ScreenshotOcrTextPosition lineStart = renderer.ocrTextPositionAt(QPointF(-15.5, 0.0));
    const ScreenshotOcrTextPosition lineMiddle =
        renderer.ocrTextPositionAt(QPointF(paintedTextBounds.center().x() - 40.0, 0.0));
    require(lineStart.lineIndex == 0 && lineStart.characterIndex == 0 &&
                lineMiddle.lineIndex == 0 && lineMiddle.characterIndex > 0 &&
                lineMiddle.characterIndex < line.text.size(),
            "OCR hit testing should resolve character positions from the rendered text layout");
    presentation->beginTextSelection(lineMiddle);
    require(!presentation->hasTextSelection(),
            "pressing OCR text should not create a whole-line selection");
    const QImage pressedOutput = renderCanvas(canvas);
    require(pressedOutput == output,
            "pressing OCR text should not horizontally shift its rendered content");
    presentation->finishTextSelection();

    presentation->beginTextSelection(lineStart);
    presentation->updateTextSelection(lineMiddle);
    presentation->finishTextSelection();
    require(!presentation->selectedText().isEmpty() && presentation->selectedText() != line.text,
            "a drag over part of a rendered OCR line should not select the entire line");
    renderer.updateOcrSelection();
    require(renderer.ocrGeometrySynchronizationCountForTesting() ==
                initialGeometrySynchronizationCount,
            "an OCR selection update should not resynchronize text geometry");
    const QImage partialSelectionOutput = renderCanvas(canvas);
    bool foundPartialSelection = false;
    for (int y = 32; y < 49 && !foundPartialSelection; ++y) {
        for (int x = 24; x < 42; ++x) {
            const QColor color = partialSelectionOutput.pixelColor(x, y);
            if (color != output.pixelColor(x, y) && color.blue() > color.red() + 30) {
                foundPartialSelection = true;
                break;
            }
        }
    }
    require(foundPartialSelection,
            "the OCR graphics item should paint the model's partial character range");

    presentation->selectAll();
    const QImage selectedOutput = renderCanvas(canvas);
    bool foundWidgetSelection = false;
    for (int y = 32; y < 49 && !foundWidgetSelection; ++y) {
        for (int x = 24; x < 57; ++x) {
            const QColor color = selectedOutput.pixelColor(x, y);
            if (color != output.pixelColor(x, y) && color.blue() > color.red() + 40 &&
                color.blue() > color.green() + 20) {
                foundWidgetSelection = true;
                break;
            }
        }
    }
    require(foundWidgetSelection,
            "OCR selection highlighting should be painted by the text widgets");

    renderer.clearOcrPresentation();
    require(ocrTextItemCount(canvas) == 0 && textLayer != nullptr && textLayer->isHidden(),
            "clearing OCR should destroy its graphics text items");
    renderer.setOcrPresentation(presentation,
                                ScreenshotCanvasRenderer::OcrPresentationMode::BackgroundOnly);
    renderer.setOcrFilteredImage(testRenderOcrFilteredImage(screenshot, screenshotCanvasRect,
                                                            *presentation, QColor(Qt::white),
                                                            &filteredCanvasRect),
                                 filteredCanvasRect);
    const QImage backgroundOnlyOutput = renderCanvas(canvas);
    require(ocrTextItemCount(canvas) == 0 && textLayer->isHidden(),
            "background-only OCR should not create or show text widgets");
    const QColor backgroundOnlyPixel = backgroundOnlyOutput.pixelColor(40, 40);
    require(backgroundOnlyPixel.red() > 20 && backgroundOnlyPixel.green() > 100 &&
                backgroundOnlyPixel.blue() > 200,
            "background-only OCR should still apply the region filter without text widgets");
    renderer.clearOcrPresentation();
    canvas.setCanvasContentVisible(true);
    require(renderCanvas(canvas).pixelColor(40, 40) == QColor(0, 80, 240),
            "clearing OCR should restore the immutable screenshot presentation");
    canvas.setCustomRenderer(nullptr);
}

void ocrBackgroundFillSamplesRobustlyAndChoosesContrastingText() {
    QImage source(100, 100, QImage::Format_ARGB32_Premultiplied);
    const QColor background(32, 48, 64);
    source.fill(background);
    // Real flat panel with foreground strokes and isolated perimeter contamination.
    {
        QPainter painter(&source);
        painter.fillRect(30, 25, 3, 30, QColor(200, 10, 150));
        painter.fillRect(40, 25, 3, 30, QColor(200, 10, 150));
    }
    const QVector<QPoint> samples{{18, 18}, {40, 18}, {62, 18}, {62, 40},
                                  {62, 62}, {40, 62}, {18, 62}, {18, 40}};
    source.setPixelColor(samples[0], Qt::white);
    source.setPixelColor(samples[5], Qt::red);
    ScreenshotOcrPresentation presentation;
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Text");
    line.quad = QPolygonF({QPointF(20, 20), QPointF(60, 20), QPointF(60, 60), QPointF(20, 60)});
    presentation.lines.push_back(line);
    prepareScreenshotOcrFillColors(presentation, source, QRectF(0, 0, 100, 100), true);
    require(presentation.lines[0].backgroundFillColor == background,
            "the surrounding flat panel must determine the color despite text and outliers");
    require(screenshotOcrContrastingTextColor(background) == QColor(Qt::white) &&
                screenshotOcrContrastingTextColor(QColor(240, 230, 210)) == QColor(Qt::black) &&
                screenshotOcrContrastingTextColor(QColor(0, 0, 255)) == QColor(Qt::white) &&
                screenshotOcrContrastingTextColor(QColor(0, 255, 0)) == QColor(Qt::black),
            "text contrast must use luminance for dark, light, and saturated fills");
    QRect crop;
    const QImage filled = renderScreenshotOcrFilteredImage(source, QRectF(0, 0, 100, 100),
                                                           presentation, Qt::white, 1.0, &crop);
    require(filled.pixelColor(QPoint(40, 40) - crop.topLeft()) == background,
            "the text region must be replaced with an opaque solid fill");
    require(source.pixelColor(40, 40) == QColor(200, 10, 150),
            "background filling must preserve the source image");
    const QRegion region =
        screenshotOcrFilterRegion(presentation, QRectF(0, 0, 100, 100), source.size());
    for (int y = 0; y < filled.height(); ++y) {
        for (int x = 0; x < filled.width(); ++x) {
            const QPoint point = QPoint(x, y) + crop.topLeft();
            require(filled.pixelColor(x, y) ==
                        (region.contains(point) ? background : source.pixelColor(point)),
                    "solid filling must affect only the expanded text polygon");
        }
    }
    // The same pixels must be sampled with a translated canvas at fractional scale.
    for (QPointF& point : presentation.lines[0].quad) {
        point = point / 1.5 + QPointF(-80, 25);
    }
    QImage uniform = source.copy();
    uniform.fill(background);
    prepareScreenshotOcrFillColors(presentation, uniform, QRectF(-80, 25, 100 / 1.5, 100 / 1.5),
                                   true);
    require(presentation.lines[0].backgroundFillColor == background,
            "fill sampling must support translated canvas coordinates and fractional scale");
    presentation.lines[0].quad =
        QPolygonF({QPointF(-4, -4), QPointF(104, -4), QPointF(104, 104), QPointF(-4, 104)});
    prepareScreenshotOcrFillColors(presentation, uniform, QRectF(0, 0, 100, 100), true);
    require(presentation.lines[0].backgroundFillColor == background,
            "a clipped region must use valid interior evidence when its perimeter is outside");
    prepareScreenshotOcrFillColors(presentation, uniform, QRectF(0, 0, 100, 100), false);
    require(!presentation.lines[0].backgroundFillColor.isValid(),
            "returning to Blur must clear adaptive fill colors");
    prepareScreenshotOcrFillColors(presentation, {}, QRectF(0, 0, 100, 100), true);
    require(!presentation.lines[0].backgroundFillColor.isValid(),
            "an absent source must leave the sampled color unset");
}

void ocrSolidFillRendersAdaptiveTextPerBlock() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(160, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();
    QImage source(160, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(25, 25, 25));
    {
        QPainter painter(&source);
        painter.fillRect(QRect(80, 0, 80, 100), QColor(235, 235, 235));
    }
    const QRectF canvasRect(-80, -50, 160, 100);
    renderer.setImage(source, canvasRect);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = canvasRect.toAlignedRect();
    for (const qreal left : {-60.0, 20.0}) {
        ScreenshotOcrLine line;
        line.text = QStringLiteral("Text");
        line.quad = QPolygonF({QPointF(left, -15), QPointF(left + 40, -15), QPointF(left + 40, 15),
                               QPointF(left, 15)});
        presentation->lines.push_back(line);
    }
    prepareScreenshotOcrFillColors(*presentation, source, canvasRect, true);
    renderer.setOcrPresentation(presentation);
    QRectF filteredCanvasRect;
    const QImage background = testRenderOcrFilteredImage(source, canvasRect, *presentation,
                                                         QColor(Qt::white), &filteredCanvasRect);
    renderer.setOcrFilteredImage(background, filteredCanvasRect);
    const QImage rendered = renderCanvas(canvas);
    bool whiteText = false;
    bool blackText = false;
    for (int y = 36; y < 64; ++y) {
        for (int x = 21; x < 59; ++x) {
            whiteText = whiteText || rendered.pixelColor(x, y).red() > 245;
            blackText = blackText || rendered.pixelColor(x + 80, y).red() < 10;
        }
    }
    require(
        whiteText && blackText,
        "the same OCR presentation must render white text on dark fill and black on light fill");
    canvas.setCustomRenderer(nullptr);
}

void ocrFilteredImageBlendsTowardTheSuppliedThemeBackground() {
    QImage source(20, 20, QImage::Format_RGBA8888);
    const QColor screenshotColor(0, 80, 240);
    const QColor themeBackground(20, 30, 40);
    source.fill(screenshotColor);

    ScreenshotOcrPresentation presentation;
    presentation.selection = QRect(0, 0, 20, 20);
    ScreenshotOcrLine line;
    line.text = QStringLiteral("OCR");
    line.quad =
        QPolygonF({QPointF(5.0, 5.0), QPointF(15.0, 5.0), QPointF(15.0, 15.0), QPointF(5.0, 15.0)});
    presentation.lines.push_back(line);

    const QRectF canvasRect(0.0, 0.0, 20.0, 20.0);
    QRectF filteredCanvasRect;
    const QImage filtered = testRenderOcrFilteredImage(source, canvasRect, presentation,
                                                       themeBackground, &filteredCanvasRect);
    require(!filtered.isNull(), "OCR filtering should produce an image for a valid source");
    require(filteredCanvasRect.isValid() && canvasRect.contains(filteredCanvasRect),
            "the filtered crop should report a canvas rect inside the source rect");
    const QPoint center(10, 10);
    require(filteredCanvasRect.contains(QPointF(center)),
            "the filtered crop should cover the recognized quad");
    const QColor blended = filtered.pixelColor(center.x() - qFloor(filteredCanvasRect.left()),
                                               center.y() - qFloor(filteredCanvasRect.top()));
    require(blended.red() < 30 && blended.green() < 60 && blended.blue() < 160,
            "OCR filtering should blend toward the supplied theme background color");
    require(blended != QColor(127, 167, 247),
            "OCR filtering should not use the former white blend destination");
}

void ocrFilteredCropMatchesFullFrameReference() {
    const QRectF canvasRect(0.0, 0.0, 260.0, 200.0);
    QImage source(260, 200, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < source.height(); ++y) {
        for (int x = 0; x < source.width(); ++x) {
            source.setPixel(x, y,
                            qRgba((x * 37 + y * 11) % 256, (x * 7 + y * 53) % 256,
                                  (x * 97 + y * 29) % 256, 255));
        }
    }

    ScreenshotOcrPresentation presentation;
    presentation.selection = canvasRect.toAlignedRect();
    auto addLine = [&presentation](const QRectF& quadRect) {
        ScreenshotOcrLine line;
        line.text = QStringLiteral("text");
        line.quad =
            QPolygonF({quadRect.topLeft(), QPointF(quadRect.right(), quadRect.top()),
                       QPointF(quadRect.right(), quadRect.bottom()), quadRect.bottomLeft()});
        presentation.lines.push_back(line);
    };
    // Two distant lines form independent clusters that share one crop.
    addLine(QRectF(20.0, 14.0, 28.0, 10.0));
    addLine(QRectF(196.0, 160.0, 24.0, 10.0));

    // Reference: the pre-crop pipeline — one full-size copy, one region filter
    // over the union, one clipped blend fill.
    const QRegion region = screenshotOcrFilterRegion(presentation, canvasRect, source.size());
    QImage reference = source.copy();
    SnowCanvasRegionFilterParameters parameters;
    parameters.type = SnowCanvasFilterType::GaussianBlur;
    parameters.strength = 1.0;
    parameters.logicalSigma = 8.0;
    parameters.devicePixelRatio = 1.0;
    require(applySnowCanvasRegionFilter(source, reference, region, parameters),
            "the reference full-frame filter should succeed");
    QPainter referencePainter(&reference);
    referencePainter.setRenderHint(QPainter::Antialiasing, false);
    referencePainter.setClipRegion(region);
    QColor blend(Qt::white);
    blend.setAlpha(128);
    referencePainter.fillRect(reference.rect(), blend);
    referencePainter.end();

    QRect filteredPixels;
    const QImage filtered = renderScreenshotOcrFilteredImage(
        source, canvasRect, presentation, QColor(Qt::white), 1.0, &filteredPixels);
    require(!filtered.isNull() && filtered.size() == filteredPixels.size(),
            "the filtered result should be sized to its reported crop");
    require(filteredPixels.contains(region.boundingRect()),
            "the crop should cover every recognized region");
    require(filteredPixels.width() < source.width() && filteredPixels.height() < source.height(),
            "scattered text should render into a strict crop of the source");
    const QRectF mappedCanvasRect =
        screenshotOcrFilteredImageCanvasRect(canvasRect, source.size(), filteredPixels);
    require(mappedCanvasRect.width() >= region.boundingRect().width() &&
                mappedCanvasRect.height() >= region.boundingRect().height(),
            "the mapped canvas rect should cover the recognized regions");

    for (int y = 0; y < filteredPixels.height(); ++y) {
        for (int x = 0; x < filteredPixels.width(); ++x) {
            const QPoint cropPosition(x, y);
            const QPoint imagePosition = cropPosition + filteredPixels.topLeft();
            if (filtered.pixel(cropPosition) != reference.pixel(imagePosition)) {
                std::cerr << "crop mismatch at "
                          << qPrintable(QString("%1,%2 (image %3,%4)")
                                            .arg(x)
                                            .arg(y)
                                            .arg(imagePosition.x())
                                            .arg(imagePosition.y()))
                          << ": crop " << filtered.pixel(cropPosition) << " reference "
                          << reference.pixel(imagePosition) << '\n';
                require(false, "the cropped clustered render must match the full-frame reference");
            }
        }
    }
}

void ocrPresentationRendersTextInPinnedResultMode() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 60);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();

    const QRectF contentRect(-50.0, -30.0, 100.0, 60.0);
    QImage screenshot(100, 60, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), contentRect);
    renderer.setPinnedResultSurface(contentRect);

    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = contentRect.toAlignedRect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Pinned OCR");
    line.quad = QPolygonF({
        QPointF(-40.0, -10.0),
        QPointF(40.0, -10.0),
        QPointF(40.0, 10.0),
        QPointF(-40.0, 10.0),
    });
    presentation->lines.push_back(line);
    renderer.setOcrPresentation(presentation);
    canvas.setCanvasContentVisible(false);

    const QImage output = renderCanvas(canvas);
    const QRect paintedTextBounds = paintedInkBounds(output, QRect(10, 20, 80, 20), 80);
    require(!paintedTextBounds.isEmpty(),
            "pinned-result OCR should paint recognized text over its filled background");
    auto* textLayer = canvas.findChild<QGraphicsView*>(QStringLiteral("snowShotOcrTextLayer"));
    require(textLayer != nullptr && textLayer->isVisible(),
            "pinned-result mode should keep the OCR text layer visible");

    renderer.clearOcrPresentation();
    canvas.setCanvasContentVisible(true);
    canvas.setCustomRenderer(nullptr);
}

void ocrTextAspectFitUsesWidthConstraintWithoutVerticalStretch() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 60);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();

    QImage screenshot(100, 60, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-50.0, -30.0, 100.0, 60.0));

    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(-40, -20, 80, 40);
    ScreenshotOcrLine line;
    line.text = QStringLiteral("MMMMMM");
    line.quad = QPolygonF({
        QPointF(-35.0, -10.0),
        QPointF(35.0, -10.0),
        QPointF(35.0, 10.0),
        QPointF(-35.0, 10.0),
    });
    presentation->lines.push_back(line);
    renderer.setOcrPresentation(presentation);

    const QImage output = renderCanvas(canvas);
    const QRect inkBounds = paintedInkBounds(output, QRect(15, 20, 70, 20), 80);
    require(inkBounds.width() >= 67 && inkBounds.height() <= 15,
            "wide OCR text should use the width-limited uniform fit without vertical stretching");
    require(std::abs(inkBounds.center().y() - 29.5) <= 1.0,
            "width-limited OCR text should remain vertically centered");
    canvas.setCustomRenderer(nullptr);
}

void mergedParagraphUsesSourceRows() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(360, 160);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0, 0, 1), "set source row test camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();
    QImage screenshot(360, 160, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(screenshot, QRectF(-180, -80, 360, 160));
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(-180, -80, 360, 160);
    ScreenshotOcrLine line;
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
    presentation->lines.push_back(line);
    renderer.setOcrPresentation(presentation);
    for (const QString& sample :
         {QString(25, QChar(0x7530)), QString(31, QChar(0x7530)),
          QStringLiteral("e\u0301\u7530").repeated(15),
          QStringLiteral("These words should fill the original rows with readable spacing")}) {
        presentation->setLineText(0, sample);
        renderer.setOcrPresentation(presentation);
        const QImage output = renderCanvas(canvas);
        int previousPosition = -1;
        for (const QRect& row :
             {QRect(30, 30, 300, 24), QRect(30, 66, 300, 24), QRect(30, 102, 180, 24)}) {
            const QRect ink = paintedInkBounds(output, row, 80);
            if (ink.isEmpty() || ink.height() < row.height() * 0.65) {
                std::cerr << "Source row " << row.y() << " for " << sample.toStdString()
                          << " painted " << ink.width() << 'x' << ink.height() << '\n';
            }
            require(!ink.isEmpty() && ink.width() <= row.width() &&
                        ink.height() >= row.height() * 0.65 &&
                        std::abs(ink.left() - row.left()) <= 2,
                    "merged OCR must retain readable, naturally spaced, left-aligned source rows");
            const auto position =
                renderer.ocrTextPositionAt(QPointF(ink.left() + 1 - 180, ink.center().y() - 80));
            require(position.valid() && position.characterIndex > previousPosition,
                    "source row hit testing must follow the rendered text");
            previousPosition = position.characterIndex;
            QTextBoundaryFinder boundaries(QTextBoundaryFinder::Grapheme, sample);
            for (int x = row.left(); x <= row.right(); x += 3) {
                const auto cursor =
                    renderer.ocrTextPositionAt(QPointF(x - 180, ink.center().y() - 80));
                boundaries.setPosition(cursor.characterIndex);
                require(cursor.valid() && boundaries.isAtBoundary(),
                        "fitted row cursor positions must not split a grapheme");
            }
        }
        require(paintedInkBounds(output, QRect(30, 56, 300, 8), 80).isEmpty() &&
                    paintedInkBounds(output, QRect(30, 92, 300, 8), 80).isEmpty(),
                "source row fitting must preserve the OCR line gaps");
        require(paintedInkBounds(output, QRect(212, 102, 118, 24), 80).isEmpty(),
                "the short final row must not expand to the paragraph width");
    }

    presentation->setLineText(0, line.text);
    renderer.setOcrPresentation(presentation);
    const auto original = renderCanvas(canvas);
    // Same-row fragments and input order must not change the visual row count or text placement.
    auto& quads = presentation->lines[0].sourceLineQuads;
    quads.removeFirst();
    for (const QRectF& box : {QRectF(-150, -50, 140, 24), QRectF(0, -50, 150, 24)}) {
        QPolygonF quad(box);
        quad.removeLast();
        quads.push_back(quad);
    }
    std::reverse(quads.begin(), quads.end());
    renderer.setOcrPresentation(presentation);
    require(renderCanvas(canvas) == original,
            "source word boxes must reconstruct the same visual rows regardless of input order");
    presentation->selectAll();
    renderer.setOcrPresentation(presentation);
    const auto selected = renderCanvas(canvas);
    require(presentation->selectedText() == line.text && selected != original,
            "fitted rows must paint selection without changing the selected paragraph text");
    require(selected.copy(QRect(30, 55, 300, 10)) == original.copy(QRect(30, 55, 300, 10)),
            "selection backgrounds must stay within the source rows");
    presentation->clearTextSelection();
    renderer.setOcrPresentation(presentation);
    require(renderCanvas(canvas) == original, "clearing selection must restore fitted text");

    require(canvas.setViewportCamera(0, 0, 0.75), "zoom source row test");
    const auto zoomed = renderCanvas(canvas);
    const auto zoomedInk = paintedInkBounds(zoomed, QRect(68, 43, 224, 17), 80);
    require(!zoomedInk.isEmpty() && zoomedInk.height() >= 11 && zoomedInk.left() <= 70,
            "source rows must retain readable size and left alignment at fractional zoom");
    const auto last = renderer.ocrTextPositionAt(QPointF(29, 34));
    require(last.valid() && last.characterIndex == line.text.size(),
            "zoomed final row hit testing must reach the end of the text");
    require(canvas.setViewportCamera(0, 0, 1), "restore source row test zoom");
    presentation->lines[0].sourceLineQuads = line.sourceLineQuads;
    auto indented = QPolygonF(QRectF(-120, -14, 270, 24));
    indented.removeLast();
    presentation->lines[0].sourceLineQuads[1] = indented;
    renderer.setOcrPresentation(presentation);
    const auto shifted = renderCanvas(canvas);
    require(paintedInkBounds(shifted, QRect(30, 66, 28, 24), 80).isEmpty() &&
                !paintedInkBounds(shifted, QRect(60, 66, 270, 24), 80).isEmpty(),
            "updated source geometry must preserve a row's indentation");

    presentation->lines[0].sourceLineQuads.clear();
    renderer.setOcrPresentation(presentation);
    const auto fallback = renderCanvas(canvas);
    presentation->lines[0].sourceLineQuads = {line.quad, line.sourceLineQuads[1]};
    renderer.setOcrPresentation(presentation);
    require(renderCanvas(canvas) == fallback,
            "ambiguous overlapping source rows must use the ordinary paragraph fallback");
    canvas.setCustomRenderer(nullptr);
}

void mergedParagraphWrapsAndFillsAnalyzedRegion() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(240, 160);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0, 0, 1), "set paragraph test camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();
    QImage screenshot(240, 160, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    const QRectF canvasRect(-120, -80, 240, 160);
    renderer.setImage(screenshot, canvasRect);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = canvasRect.toRect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("This translated paragraph must wrap into several readable lines "
                               "inside its original image region");
    line.paragraph = true;
    line.quad = {QPointF(-100, -60), QPointF(100, -60), QPointF(100, 60), QPointF(-100, 60)};
    line.sourceLineQuads = {
        {QPointF(-100, -60), QPointF(100, -60), QPointF(100, -40), QPointF(-100, -40)},
        {QPointF(-100, 40), QPointF(100, 40), QPointF(100, 60), QPointF(-100, 60)}};
    presentation->lines.push_back(line);
    presentation->prepareForRendering();
    renderer.setOcrPresentation(presentation);
    const auto output = renderCanvas(canvas);
    const auto ink = paintedInkBounds(output, QRect(20, 20, 200, 120), 80);
    require(ink.height() > 60, "merged paragraph must occupy multiple visual rows");
    require(std::abs(ink.center().y() - 79.5) <= 2.0,
            "painted paragraph text must be vertically centered within its merged background");
    for (const QString& sample :
         {QStringLiteral("Mixed text with a short final line"),
          QStringLiteral("AAA BBB CCC DDD EEE"), QStringLiteral("ggg ppp qqq yyy jjj"),
          QStringLiteral("\u5408\u5e76\u540e\u7684\u591a\u884c\u7ffb\u8bd1\u6587\u5b57\u5e94\u5bf9"
                         "\u9f50\u80cc\u666f")}) {
        presentation->setLineText(0, sample);
        renderer.setOcrPresentation(presentation);
        const auto sampleImage = renderCanvas(canvas);
        const auto sampleInk = paintedInkBounds(sampleImage, QRect(20, 20, 200, 120), 80);
        require(!sampleInk.isEmpty() && std::abs(sampleInk.center().y() - 79.5) <= 2.0 &&
                    std::abs(sampleInk.left() - 20) <= 2.0,
                "paragraph ink must stay left-aligned and vertically centered across scripts");
    }
    presentation->setLineText(0, line.text);
    renderer.setOcrPresentation(presentation);
    static_cast<void>(renderCanvas(canvas));
    const auto first =
        renderer.ocrTextPositionAt(QPointF(ink.left() + 2 - 120, ink.top() + 2 - 80));
    const auto last =
        renderer.ocrTextPositionAt(QPointF(ink.left() + 2 - 120, ink.bottom() - 2 - 80));
    require(first.valid() && last.valid() && last.characterIndex > first.characterIndex,
            "paragraph selection must advance through wrapped rows");
    const auto region = screenshotOcrFilterRegion(*presentation, canvasRect, screenshot.size());
    require(region.contains(QPoint(120, 30)) && region.contains(QPoint(120, 130)) &&
                region.contains(QPoint(120, 80)) && !region.contains(QPoint(5, 80)),
            "layout-processed background must cover the paragraph, including source line gaps");
    const auto renderBackground = [&](const ScreenshotOcrPresentation& layout) {
        QRect filteredPixels;
        const auto crop = renderScreenshotOcrFilteredImage(screenshot, canvasRect, layout,
                                                           QColor(Qt::white), 1.0, &filteredPixels);
        QImage result = screenshot.copy();
        QPainter painter(&result);
        painter.drawImage(filteredPixels.topLeft(), crop);
        return result;
    };
    const auto filtered = renderBackground(*presentation);
    require(filtered.pixelColor(120, 80) != screenshot.pixelColor(120, 80) &&
                filtered.pixelColor(5, 80) == screenshot.pixelColor(5, 80),
            "raster background must fill the analyzed region without changing outside pixels");
    ScreenshotOcrPresentation original;
    original.selection = presentation->selection;
    for (const auto& sourceQuad : line.sourceLineQuads) {
        ScreenshotOcrLine sourceLine;
        sourceLine.quad = sourceQuad;
        original.lines.push_back(sourceLine);
    }
    const auto originalRegion = screenshotOcrFilterRegion(original, canvasRect, screenshot.size());
    require(!originalRegion.contains(QPoint(120, 80)),
            "Original layout retains separate OCR line fill regions");
    const auto originalFiltered = renderBackground(original);
    require(originalFiltered.pixelColor(120, 80) == screenshot.pixelColor(120, 80),
            "returning to Original layout restores the unfilled gap");
    canvas.setCustomRenderer(nullptr);
}

void verticalOcrTextKeepsCjkGraphemesUprightAndSelectable() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(80, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(0.0, 0.0, 1.0), "camera should update");

    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    canvas.show();
    QApplication::processEvents();

    QImage screenshot(80, 100, QImage::Format_RGBA8888);
    screenshot.fill(QColor(0, 80, 240));
    renderer.setImage(std::move(screenshot), QRectF(-40.0, -50.0, 80.0, 100.0));

    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = QRect(-20, -40, 40, 80);
    ScreenshotOcrLine line;
    line.text = QString::fromUcs4(U"\u4e00\u4e00");
    line.direction = ScreenshotOcrTextDirection::Vertical;
    line.quad = QPolygonF({
        QPointF(-12.0, -30.0),
        QPointF(12.0, -30.0),
        QPointF(12.0, 30.0),
        QPointF(-12.0, 30.0),
    });
    presentation->lines.push_back(line);
    renderer.setOcrPresentation(presentation);

    const QImage output = renderCanvas(canvas);
    const QRect upperInk = paintedInkBounds(output, QRect(28, 20, 24, 30), 80);
    const QRect lowerInk = paintedInkBounds(output, QRect(28, 50, 24, 30), 80);
    require(!upperInk.isEmpty() && !lowerInk.isEmpty(),
            "vertical OCR should paint every CJK grapheme in its own cell");
    require(upperInk.width() > upperInk.height() * 2 && lowerInk.width() > lowerInk.height() * 2,
            "vertical OCR should keep upright CJK glyphs upright instead of rotating the line");

    const ScreenshotOcrTextPosition start = renderer.ocrTextPositionAt(QPointF(0.0, -29.0));
    const ScreenshotOcrTextPosition middle = renderer.ocrTextPositionAt(QPointF(0.0, 0.0));
    const ScreenshotOcrTextPosition end = renderer.ocrTextPositionAt(QPointF(0.0, 29.0));
    require(start.characterIndex == 0 && middle.characterIndex == 1 && end.characterIndex == 2,
            "rendered vertical OCR hit testing should advance from top to bottom");

    presentation->beginTextSelection(start);
    presentation->updateTextSelection(middle);
    presentation->finishTextSelection();
    require(presentation->selectedText() == QString::fromUcs4(U"\u4e00"),
            "vertical OCR selection should retain exact source-text offsets");
    const QImage selected = renderCanvas(canvas);
    bool upperCellChanged = false;
    bool lowerCellChanged = false;
    for (int y = 20; y < 50; ++y) {
        for (int x = 28; x < 52; ++x) {
            upperCellChanged = upperCellChanged || selected.pixel(x, y) != output.pixel(x, y);
            lowerCellChanged =
                lowerCellChanged || selected.pixel(x, y + 30) != output.pixel(x, y + 30);
        }
    }
    require(upperCellChanged && !lowerCellChanged,
            "vertical OCR selection highlighting should cover only selected cells");
    canvas.setCustomRenderer(nullptr);
}

void requireViewportMask(const QImage& image, const QRect& capturePixels, const QColor& border) {
    const int solid = qFloor(image.devicePixelRatio());
    const int extent = qCeil(image.devicePixelRatio());
    const QRect solidBounds = capturePixels.adjusted(-solid, -solid, solid, solid);
    const QRect outerBounds = capturePixels.adjusted(-extent, -extent, extent, extent);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const auto pixel = image.pixel(x, y);
            if (capturePixels.contains(x, y)) {
                require(pixel == qRgba(0, 0, 0, 0), "every capture pixel must stay transparent");
            } else if (solidBounds.contains(x, y)) {
                require(pixel == border.rgba(), "the border must touch all four edges and corners");
            } else if (outerBounds.contains(x, y)) {
                require(qAlpha(pixel) > 128 && qAlpha(pixel) < 255,
                        "fractional border widths must blend evenly into the mask");
            } else {
                require(pixel == qRgba(0, 0, 0, 128), "only the mask may extend beyond the border");
            }
        }
    }
}

void captureViewportsSharePixelAlignedBorders() {
    using Mode = ScreenshotCanvasRenderer::RenderMode;
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    ScreenshotCanvasRenderer renderer(canvas);
    const QRect viewport(0, 0, 80, 80);
    const QRect bounds(9, 9, 62, 42);
    const QColor border(184, 28, 136);
    renderer.setMaskVisible(true);
    renderer.setSelectionBorderColor(border);
    renderer.setSelection(bounds, false);
    renderer.applySelectionState(ScreenshotSelectionVisualState::rectangularViewport(bounds));
    const auto render = [&](Mode mode, qreal dpr) {
        renderer.setRenderMode(mode);
        require(renderer.selectionBorderVisible() && !renderer.selectionHandlesVisible(),
                "capture viewports keep a border without resize handles");
        QImage image(viewport.size() * dpr, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        renderer.renderAfterCanvas(painter, {viewport, viewport, {}, dpr});
        painter.end();
        return image;
    };
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        const QImage recognition = render(Mode::Standard, dpr);
        const auto pixels = QTransform::fromScale(dpr, dpr).mapRect(QRectF(bounds));
        requireViewportMask(recognition, pixels.toAlignedRect(), border);
        require(render(Mode::ScrollingCapture, dpr) == recognition,
                "recognition and scrolling must expose the same physical pixels");
    }

    renderer.setMaskVisible(false);
    const QColor translucent(255, 0, 255, 128);
    renderer.setSelectionBorderColor(translucent);
    for (const auto mode : {Mode::Standard, Mode::ScrollingCapture}) {
        const QImage image = render(mode, 1.0);
        require(image.pixelColor(0, 0).alpha() == 0 &&
                    image.pixelColor(bounds.topLeft()).alpha() == 0 &&
                    image.pixelColor(8, 20) == translucent && image.pixelColor(8, 8) == translucent,
                "an undimmed viewport paints the border exactly once at edges and corners");
    }
}

void captureBorderReachesAdjacentDisplay() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    CapturedDisplayModel display;
    display.canvasRect = QRect(160, 0, 160, 160);
    display.logicalToPhysicalScale = 2.0;
    display.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    ScreenshotOverlayCanvasPresenter presenter({});
    overlay.setCaptureGeometry(QRect(160, 0, 80, 80));
    require(canvas->setViewportCamera(240, 80, 0.5), "set the adjacent display camera");
    overlay.setScreenshotSelectionBorderColor(Qt::magenta);
    const QRect capture(100, 20, 60, 80);
    const auto state = ScreenshotSelectionVisualState::rectangularViewport(capture);
    const auto crossing =
        ScreenshotSelectionVisualState::rectangularViewport(capture.adjusted(0, 0, 1, 0));
    const auto present = [&](const ScreenshotSelectionVisualState& selection) {
        presenter.updateOverlayState(displays, selection, false, false, false);
        presenter.updateGuideLines(displays, &overlay, {}, true, Qt::transparent, Qt::cyan,
                                   Qt::green);
    };
    present(crossing);
    overlay.show();
    QApplication::processEvents();
    const QImage spanning = renderCanvas(*canvas, 2.0);
    require(overlay.selectionGuideCenter() == crossing.bounds.center() &&
                imageRectContainsColor(spanning, spanning.rect(), Qt::green),
            "one captured column on the adjacent display must retain the horizontal center guide");
    CanvasPaintRegionObserver observer;
    canvas->installEventFilter(&observer);
    for (const bool scrolling : {false, true}) {
        overlay.setScrollingCaptureMode(scrolling, capture);
        observer.begin();
        present(state);
        QApplication::processEvents();
        const QRegion damage = observer.region();
        const QImage image = renderCanvas(*canvas, 2.0);
        if (!scrolling)
            requireChangedPixelsCoveredByDirtyRegion(
                spanning, image, damage, "leaving the display must erase the entire center guide");
        require(
            overlay.screenshotSelection() == capture && image.pixelColor(0, 40) == Qt::magenta &&
                image.pixelColor(1, 40) == Qt::magenta && image.pixelColor(2, 40) != Qt::magenta,
            "an outside border may reach the next display without extending the capture");
        require(!overlay.selectionGuideCenter() &&
                    !imageRectContainsColor(image, image.rect(), Qt::green),
                "a display touched only by the border must not show a selection center guide");
        require(imageRectContainsColor(image, image.rect(), Qt::cyan) == !scrolling,
                "the monitor guide remains independent of the capture border");
    }
    canvas->removeEventFilter(&observer);
}

void scrollingModeRendersTransparentSelectionWithoutWindowMask() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.setCaptureGeometry(QRect(0, 0, 80, 80));
    canvas->setViewportCamera(40, 40, 1.0);
    canvas->setInteractionEnabled(true);
    QImage screenshot(80, 80, QImage::Format_RGBA8888);
    screenshot.fill(QColor(30, 90, 180));
    overlay.setScreenshotImage(screenshot, QRectF(0, 0, 80, 80));
    overlay.setScreenshotMaskVisible(true);
    const QColor border(184, 28, 136);
    overlay.setScreenshotSelectionBorderColor(border);
    overlay.show();
    QApplication::processEvents();

    for (const QRectF selection : {QRectF(20, 20, 40, 40), QRectF(21, 19, 38, 42),
                                   QRectF(21.75, 19.25, 36.5, 41.5), QRectF(0, 0, 80, 80)}) {
        overlay.setScreenshotSelection(selection, false, 0);
        const QImage standard = renderCanvas(*canvas);
        CanvasPaintObserver paintObserver(overlay);
        canvas->installEventFilter(&paintObserver);
        paintObserver.begin();
        overlay.setScrollingCaptureMode(true);
        require(paintObserver.sawPaint() && paintObserver.maskWasEmpty() &&
                    overlay.mask().isEmpty(),
                "entering scrolling must repaint transparently without a native window mask");
        require(!canvas->interactionEnabled() && !canvas->canvasContentVisible(),
                "scrolling must disable canvas interaction and annotation content");
        const QRectF capture = ScreenshotHalfOpenRect::fromRectF(selection).toAlignedQRect();
        for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
            const auto pixels = QTransform::fromScale(dpr, dpr).mapRect(capture);
            requireViewportMask(renderCanvas(*canvas, dpr),
                                ScreenshotHalfOpenRect::fromRectF(pixels).toAlignedQRect(), border);
        }
        paintObserver.begin();
        overlay.setScrollingCaptureMode(false);
        require(paintObserver.sawPaint() && paintObserver.maskWasEmpty() &&
                    overlay.mask().isEmpty(),
                "leaving scrolling must restore standard rendering synchronously without a mask");
        require(canvas->interactionEnabled() && canvas->canvasContentVisible() &&
                    renderCanvas(*canvas) == standard,
                "leaving scrolling must restore the screenshot and canvas interaction");
        canvas->removeEventFilter(&paintObserver);
    }

    ScreenshotSelectionVisualState editor;
    editor.bounds = QRect(10, 10, 60, 40);
    editor.present = true;
    editor.region = QRegion(QRect(10, 10, 20, 40)).united(QRect(50, 10, 20, 40));
    editor.confirmedRegion = *editor.region;
    editor.highlightedRegion = ScreenshotRegionGeometry(QRect(10, 10, 20, 40));
    overlay.setScreenshotSelectionState(editor);
    const auto standard = renderCanvas(*canvas);
    const QRect capture(9, 9, 62, 42);
    overlay.setScrollingCaptureMode(true, capture);
    require(!overlay.screenshotSelectionHandlesVisible() &&
                overlay.screenshotSelectionBorderVisible() &&
                overlay.screenshotSelection() == capture,
            "scrolling must outline the capture bounds without editor handles");
    requireViewportMask(renderCanvas(*canvas), capture, border);
    const auto moved = capture.translated(0, 20);
    overlay.setScreenshotSelectionState(ScreenshotSelectionVisualState::rectangularViewport(moved));
    requireViewportMask(renderCanvas(*canvas), moved, border);
    overlay.setScrollingCaptureMode(false);
    require(overlay.screenshotSelection() == editor.bounds && renderCanvas(*canvas) == standard,
            "the first standard frame must retain the untouched editor mask and highlights");

    // A pixel-based desktop keeps the capture size even when the display scale is fractional.
    overlay.setCaptureGeometry(QRect(0, 0, 81, 80));
    const QPoint origin(121, 1);
    for (const qreal dpr : {1.25, 1.5, 1.75, 2.0, 2.25}) {
        const QPointF center = QPointF(origin) + QPointF(40.5, 40) * dpr;
        require(canvas->setViewportCamera(center.x(), center.y(), 1.0 / dpr),
                "set the camera for the offset display");
        for (const auto& local : {capture, capture.translated(-21, 0), capture.translated(-80, 0),
                                  capture.adjusted(0, 0, 120, 0)}) {
            overlay.setScrollingCaptureMode(true, local.translated(origin));
            const int extent = qRound(80 * dpr);
            requireViewportMask(renderCanvas(*canvas, dpr).copy(0, 0, extent, extent), local,
                                border);
            overlay.setScrollingCaptureMode(false);
        }
    }
}

void scrollingThumbnailHasAnIndependentInputWindow() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    require(overlay.scrollingThumbnailWindow() == nullptr,
            "ordinary screenshots should not create a scrolling thumbnail");
    overlay.resize(180, 240);
    overlay.show();
    QApplication::processEvents();

    const QRect selection(8, 20, 20, 160);
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(selection);

    auto* thumbnail = dynamic_cast<ScreenshotScrollingThumbnailWidget*>(overlay.findChild<QWidget*>(
        QStringLiteral("screenshot-scrolling-thumbnail"), Qt::FindDirectChildrenOnly));
    require(thumbnail != nullptr, "screenshot window should own the thumbnail widget");
    require(thumbnail->parentWidget() == &overlay,
            "thumbnail should be a direct child of the screenshot window");
    require(thumbnail->isWindow() && thumbnail->window() == thumbnail,
            "thumbnail must own an input surface independent of the click-through overlay");
    require(overlay.scrollingThumbnailWindow() == thumbnail,
            "capture exclusion must use the active preview window");

    QImage preview(128, 384, QImage::Format_RGBA8888);
    preview.fill(QColor(30, 90, 180));
    overlay.updateScrollingThumbnail({QSize(100, 300), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 300});
    QApplication::processEvents();

    require(overlay.scrollingThumbnailTrim() == ScreenshotScrollingTrimRange{0, 300},
            "the thumbnail should display the session trim range");
    require(thumbnail->isVisible(), "thumbnail should become visible after a frame");
    require(overlay.captureGeometry().contains(thumbnail->geometry()),
            "thumbnail should stay within the screenshot display");
    require(!thumbnail->windowFlags().testFlag(Qt::WindowTransparentForInput),
            "thumbnail must remain interactive while the overlay passes input through");
    require(overlay.mask().isEmpty(),
            "the independent thumbnail must not require a native overlay mask");
    overlay.hide();
    require(thumbnail->isHidden(), "hiding the overlay must also hide the preview");
    overlay.show();
    require(thumbnail->isVisible(), "showing an active session must restore its preview");

    const WId thumbnailId = thumbnail->winId();
    overlay.beginScrollingThumbnail(selection, ScreenshotScrollingRecognitionMode::Horizontal);
    require(overlay.scrollingThumbnailWindow() == thumbnail && thumbnail->winId() == thumbnailId,
            "direction changes should retain the session window and its capture exclusion");
    require(!overlay.scrollingThumbnailTrim().isValid(),
            "direction changes should clear the displayed trim range");

    QPointer<QWidget> previousThumbnail(thumbnail);
    overlay.setScrollingCaptureMode(false);
    require(previousThumbnail.isNull() && overlay.scrollingThumbnailWindow() == nullptr,
            "leaving scrolling mode should destroy the thumbnail");
    require(!overlay.scrollingThumbnailTrim().isValid(),
            "leaving scrolling mode should clear thumbnail trim state");
    overlay.updateScrollingThumbnail({QSize(100, 300), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 300});
    require(overlay.scrollingThumbnailWindow() == nullptr,
            "late previews must not recreate a thumbnail after scrolling exits");
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(selection);
    require(overlay.scrollingThumbnailWindow() != nullptr,
            "entering scrolling again should create a thumbnail");
    require(!overlay.scrollingThumbnailTrim().isValid(),
            "a new thumbnail should start without stale trim state");
    overlay.clearScrollingThumbnail();
    overlay.clearScrollingThumbnail();
    require(overlay.scrollingThumbnailWindow() == nullptr,
            "clearing the thumbnail should be safe when already cleared");
}

void scrollingThumbnailKeepsOwnerAcrossPopupAndSurfaceLifecycles() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(60, 70, 400, 400));
    QPushButton trigger(QStringLiteral("Tools"), &overlay);
    trigger.setGeometry(20, 320, 80, 30);
    adqt::widgets::AdPopover popover;
    popover.setSourceWidget(&trigger);
    popover.setText(QStringLiteral("Options"));
    popover.setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    adqt::widgets::AdTooltip tooltip;
    tooltip.setTargetWidget(&trigger);
    tooltip.setText(QStringLiteral("Tip"));
    tooltip.setLayerMode(adqt::widgets::AdTooltip::LayerMode::TopLevelTransient);
    QImage preview(128, 256, QImage::Format_RGBA8888);
    preview.fill(Qt::blue);
    for (int session = 0; session < 3; ++session) {
        overlay.show();
        trigger.show();
        overlay.setScrollingCaptureMode(true);
        overlay.beginScrollingThumbnail(QRect(20, 20, 180, 240));
        overlay.updateScrollingThumbnail(
            {preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 256});
        auto* thumbnail = overlay.scrollingThumbnailWindow();
        const QPointer<QWidget> thumbnailGuard(thumbnail);
        const auto check = [&]() {
            QApplication::processEvents();
            require(thumbnail->isVisible() && thumbnail->windowHandle() != nullptr,
                    "active scrolling preview must have a visible native surface");
            require(thumbnail->windowHandle()->transientParent() == overlay.windowHandle(),
                    "preview must retain its current overlay as transient owner");
#ifdef Q_OS_WIN
            if (QGuiApplication::platformName() == QStringLiteral("windows")) {
                const auto previewHwnd = reinterpret_cast<HWND>(thumbnail->internalWinId());
                const auto overlayHwnd = reinterpret_cast<HWND>(overlay.internalWinId());
                require(GetWindow(previewHwnd, GW_OWNER) == overlayHwnd,
                        "preview native owner must be the current overlay");
                bool above = false;
                for (HWND window = GetTopWindow(nullptr); window;
                     window = GetWindow(window, GW_HWNDNEXT)) {
                    if (window == previewHwnd) {
                        above = true;
                        break;
                    }
                    if (window == overlayHwnd)
                        break;
                }
                require(above, "preview must remain above the overlay after popup activity");
            }
#endif
        };
        check();
        popover.show();
        require(popover.isVisible(), "toolbar popover must open during the stacking check");
        check();
        popover.hide();
        check();
        tooltip.setVisible(true);
        require(tooltip.isVisible(), "toolbar tooltip must open during the stacking check");
        check();
        tooltip.setVisible(false);
        check();
        overlay.raise();
        check();
        overlay.hide();
        require(thumbnail->isHidden(), "hiding the owner must hide its preview");
        overlay.show();
        check();
        overlay.releasePresentationBuffers();
        require(thumbnailGuard && thumbnail->internalWinId() == 0 &&
                    thumbnail->windowHandle() == nullptr,
                "overlay teardown must release the owned preview surface as well");
        overlay.restoreNativeSurface();
        overlay.setScrollingCaptureMode(false);
        require(thumbnailGuard.isNull(), "ending scrolling capture must destroy its thumbnail");
    }
}

void scrollingThumbnailStaysWithinHostDisplayWhenNeitherSideFits() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(180, 240);
    overlay.show();
    QApplication::processEvents();

    const QRect selection(8, 20, 164, 160);
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(selection);

    auto* thumbnail = dynamic_cast<ScreenshotScrollingThumbnailWidget*>(overlay.findChild<QWidget*>(
        QStringLiteral("screenshot-scrolling-thumbnail"), Qt::FindDirectChildrenOnly));
    require(thumbnail != nullptr, "screenshot window should own the thumbnail widget");

    QImage preview(128, 384, QImage::Format_RGBA8888);
    preview.fill(QColor(30, 90, 180));
    overlay.updateScrollingThumbnail({QSize(100, 300), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 300});
    QApplication::processEvents();

    require(thumbnail->isVisible(), "thumbnail should become visible after a frame");
    require(overlay.captureGeometry().contains(thumbnail->geometry()),
            "thumbnail should stay within the display that hosts the capture selection");

    const QPoint hoverPosition(thumbnail->width() / 2, thumbnail->height() / 2);
    QMouseEvent hover(QEvent::MouseMove, QPointF(hoverPosition),
                      QPointF(thumbnail->mapToGlobal(hoverPosition)), Qt::NoButton, Qt::NoButton,
                      Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &hover);
    require(!thumbnail->hoverSourceRectForTesting().isEmpty(),
            "the clamped thumbnail should show a hover crop before selection movement");
    const QPoint thumbnailPosition = thumbnail->pos();
    overlay.setScrollingResultPreview(preview, selection);
    overlay.reanchorScrollingThumbnail(selection.translated(1, 0));
    require(thumbnail->pos() == thumbnailPosition,
            "screen-edge clamping should keep the thumbnail stationary during this move");
    require(thumbnail->hoverSourceRectForTesting().isEmpty() &&
                !overlay.screenshotRendererForTesting()->hasScrollingResultPreview(),
            "capture-area changes must clear hover even when the thumbnail does not move");
}

void scrollingThumbnailAlignsWithTopEdgeSelection() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(300, 240);
    overlay.show();
    QApplication::processEvents();

    const QRect selection(20, 0, 100, 160);
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(selection);

    auto* thumbnail = dynamic_cast<ScreenshotScrollingThumbnailWidget*>(overlay.findChild<QWidget*>(
        QStringLiteral("screenshot-scrolling-thumbnail"), Qt::FindDirectChildrenOnly));
    require(thumbnail != nullptr, "screenshot window should own the thumbnail widget");

    QImage preview(128, 384, QImage::Format_RGBA8888);
    preview.fill(QColor(30, 90, 180));
    overlay.updateScrollingThumbnail({QSize(100, 300), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 300});
    QApplication::processEvents();

    require(thumbnail->geometry().top() == overlay.captureGeometry().top() + selection.top(),
            "a thumbnail beside a top-edge selection should align with its top edge");
}

void scrollingThumbnailCropHandlesUseVerticalResizeCursor() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    QImage preview(128, 100, QImage::Format_RGBA8888);
    preview.fill(QColor(30, 90, 180));
    thumbnail.applyPreview({QSize(100, 100), 0, ScreenshotScrollingPreviewPatch{preview}},
                           {0, 100});

    const QPoint handlePosition(64, 0);
    QMouseEvent hoverHandle(QEvent::MouseMove, QPointF(handlePosition),
                            QPointF(thumbnail.mapToGlobal(handlePosition)), Qt::NoButton,
                            Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&thumbnail, &hoverHandle);
    require(thumbnail.cursor().shape() == Qt::SizeVerCursor,
            "hovering a thumbnail crop handle should show the vertical resize cursor");

    const QPoint previewPosition(64, 50);
    QMouseEvent hoverPreview(QEvent::MouseMove, QPointF(previewPosition),
                             QPointF(thumbnail.mapToGlobal(previewPosition)), Qt::NoButton,
                             Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&thumbnail, &hoverPreview);
    require(thumbnail.cursor().shape() == Qt::ArrowCursor,
            "leaving a thumbnail crop handle should restore the default cursor");
}

void scrollingThumbnailCropHandlesStayInsidePaintBounds() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    QImage preview(128, 100, QImage::Format_RGBA8888);
    preview.fill(QColor(30, 90, 180));
    thumbnail.applyPreview({QSize(100, 100), 0, ScreenshotScrollingPreviewPatch{preview}},
                           {0, 100});

    QImage rendered(thumbnail.size(), QImage::Format_ARGB32_Premultiplied);
    rendered.fill(Qt::transparent);
    thumbnail.render(&rendered);

    const QColor handleColor(QStringLiteral("#faad14"));
    require(rendered.pixelColor(64, 0) == handleColor &&
                rendered.pixelColor(64, 1) == handleColor &&
                rendered.pixelColor(64, 2) == handleColor &&
                rendered.pixelColor(64, 3) == handleColor &&
                rendered.pixelColor(64, rendered.height() - 4) == handleColor &&
                rendered.pixelColor(64, rendered.height() - 3) == handleColor &&
                rendered.pixelColor(64, rendered.height() - 2) == handleColor &&
                rendered.pixelColor(64, rendered.height() - 1) == handleColor,
            "thumbnail crop handles should remain fully visible without an edge gap");
    require(rendered.pixelColor(64, 4) != handleColor &&
                rendered.pixelColor(64, rendered.height() - 5) != handleColor,
            "thumbnail crop handles should have symmetric edge geometry");
}

void scrollingThumbnailHighlightUsesCaptureImageHeight() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    QImage initialPreview(128, 100, QImage::Format_RGBA8888);
    initialPreview.fill(QColor(30, 90, 180));
    thumbnail.applyPreview({QSize(100, 100), 0, ScreenshotScrollingPreviewPatch{initialPreview}},
                           {0, 100});

    QImage appendedPreview(128, 50, QImage::Format_RGBA8888);
    appendedPreview.fill(QColor(30, 90, 180));
    thumbnail.applyPreview(
        {QSize(100, 150), 50,
         ScreenshotScrollingPreviewPatch{appendedPreview, ScreenshotScrollingStitchChange::Append}},
        {0, 150});
    require(thumbnail.highlightedRowsForTesting() == QRect(0, 50, 100, 100),
            "downward scrolling should highlight a full captured image, not only added rows");

    QImage prependedPreview(128, 25, QImage::Format_RGBA8888);
    prependedPreview.fill(QColor(30, 90, 180));
    thumbnail.applyPreview({QSize(100, 175), 0,
                            ScreenshotScrollingPreviewPatch{
                                prependedPreview, ScreenshotScrollingStitchChange::Prepend}},
                           {0, 175});
    require(thumbnail.highlightedRowsForTesting() == QRect(0, 0, 100, 100),
            "upward scrolling should highlight a full captured image at the top");
}

void scrollingThumbnailTilesPreserveRowsAndBoundStorage() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);

    QImage initial(128, 300, QImage::Format_RGBA8888);
    initial.fill(QColor(20, 40, 60));
    thumbnail.applyPreview({QSize(128, 300), 0, ScreenshotScrollingPreviewPatch{initial}},
                           {0, 300});

    QImage appended(128, 300, QImage::Format_RGBA8888);
    appended.fill(QColor(80, 100, 120));
    thumbnail.applyPreview(
        {QSize(128, 600), 300,
         ScreenshotScrollingPreviewPatch{appended, ScreenshotScrollingStitchChange::Append}},
        {0, 600});

    QImage prepended(128, 100, QImage::Format_RGBA8888);
    prepended.fill(QColor(140, 160, 180));
    thumbnail.applyPreview(
        {QSize(128, 700), 0,
         ScreenshotScrollingPreviewPatch{prepended, ScreenshotScrollingStitchChange::Prepend}},
        {0, 700});

    QImage expected(128, 700, QImage::Format_RGBA8888);
    QPainter painter(&expected);
    painter.drawImage(QPoint(0, 0), prepended);
    painter.drawImage(QPoint(0, 100), initial);
    painter.drawImage(QPoint(0, 400), appended);
    painter.end();
    require(thumbnail.previewImageForTesting() == expected,
            "preview tiles should preserve prepended and appended row order");

    constexpr qsizetype tileBytes = 128 * 256 * 4;
    require(thumbnail.previewAllocatedBytesForTesting() <=
                thumbnail.previewLogicalBytesForTesting() + tileBytes,
            "preview tile allocation should stay within one tile of logical bytes");
}

void scrollingThumbnailReplacementDiscardsStaleTiles() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);

    QImage initial(128, 520, QImage::Format_RGBA8888);
    initial.fill(QColor(20, 40, 60));
    thumbnail.applyPreview({QSize(640, 2600), 0, ScreenshotScrollingPreviewPatch{initial}},
                           {0, 2600});

    QImage replacement(128, 650, QImage::Format_RGBA8888);
    for (int row = 0; row < replacement.height(); ++row) {
        std::fill(replacement.scanLine(row), replacement.scanLine(row) + replacement.bytesPerLine(),
                  static_cast<uchar>(row & 0xff));
    }
    thumbnail.applyPreview({QSize(640, 3250), 650, ScreenshotScrollingPreviewPatch{replacement}},
                           {0, 3250});

    require(thumbnail.previewImageForTesting() == replacement,
            "a complete stitch snapshot should replace every stale preview tile");
}

void scrollingThumbnailEdgePatchesRefreshOverlap() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);

    QImage initial(128, 520, QImage::Format_RGBA8888);
    initial.fill(QColor(20, 40, 60));
    thumbnail.applyPreview({QSize(128, 520), 0, ScreenshotScrollingPreviewPatch{initial}},
                           {0, 520});

    QImage appendedPatch(128, 180, QImage::Format_RGBA8888);
    appendedPatch.fill(QColor(80, 100, 120));
    thumbnail.applyPreview({QSize(128, 600), 80,
                            ScreenshotScrollingPreviewPatch{
                                appendedPatch, ScreenshotScrollingStitchChange::Append, 100}},
                           {0, 600});
    QImage expected(128, 600, QImage::Format_RGBA8888);
    QPainter appendPainter(&expected);
    appendPainter.drawImage(QPoint(0, 0), initial, QRect(0, 0, 128, 420));
    appendPainter.drawImage(QPoint(0, 420), appendedPatch);
    appendPainter.end();
    require(thumbnail.previewImageForTesting() == expected,
            "an appended edge patch should refresh its rewritten overlap");

    QImage prependedPatch(128, 150, QImage::Format_RGBA8888);
    prependedPatch.fill(QColor(140, 160, 180));
    thumbnail.applyPreview({QSize(128, 660), 0,
                            ScreenshotScrollingPreviewPatch{
                                prependedPatch, ScreenshotScrollingStitchChange::Prepend, 90}},
                           {0, 660});
    QImage prependedExpected(128, 660, QImage::Format_RGBA8888);
    QPainter prependPainter(&prependedExpected);
    prependPainter.drawImage(QPoint(0, 0), prependedPatch);
    prependPainter.drawImage(QPoint(0, 150), expected, QRect(0, 90, 128, 510));
    prependPainter.end();
    require(thumbnail.previewImageForTesting() == prependedExpected,
            "a prepended edge patch should refresh its rewritten overlap");

    constexpr qsizetype tileBytes = 128 * 256 * 4;
    require(thumbnail.previewAllocatedBytesForTesting() <=
                thumbnail.previewLogicalBytesForTesting() + tileBytes,
            "edge patch storage should remain bounded by one spare tile");
}

void scrollingResultPreviewRestoresTransparencyAndReadout() {
    class PreviewTranslator final : public QTranslator {
      public:
        bool isEmpty() const override {
            return false;
        }
        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            if (QByteArray(context) == "CanvasStatusReadout" &&
                QByteArray(source) == "Result preview in progress") {
                return QStringLiteral("Result preview translated");
            }
            return {};
        }
    } translator;
    NoopOverlayEventSink sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.setCaptureGeometry(QRect(-300, -200, 300, 240));
    canvas->setViewportCamera(150, 120, 1.0);
    overlay.setScreenshotSelection(QRectF(30, 20, 220, 180), false, 0);
    overlay.setScreenshotMaskVisible(true);
    overlay.show();
    QApplication::processEvents();
    const QRect selection(30, 20, 220, 180);
    overlay.setScrollingCaptureMode(true);
    const WId nativeId = overlay.winId();
    QImage preview(selection.size(), QImage::Format_RGBA8888);
    preview.fill(QColor(90, 120, 180));
    overlay.setScrollingResultPreview(preview, selection);
    QApplication::processEvents();
    require(overlay.mask().isEmpty() && overlay.winId() == nativeId,
            "previewing must keep the overlay unmasked without recreating its native surface");
    auto* label =
        overlay.findChild<QLabel*>(QStringLiteral("scrollingScreenshotResultPreviewLabel"));
    require(label != nullptr && label->isVisible(), "result preview must show its status readout");
    auto* readout = qobject_cast<CanvasStatusReadout*>(label);
    require(readout && readout->message() == CanvasStatusReadout::Message::ResultPreview &&
                !readout->dismissalTimer()->isActive(),
            "scrolling result status must use the shared persistent hint component");
    require(label->toolTip() == QStringLiteral("Result preview in progress") &&
                label->accessibleName() == label->toolTip(),
            "result preview status must retain complete accessible text");
    const QRect logicalAnchor = selection.translated(canvas->pos());
    require(logicalAnchor.contains(label->geometry()) && label->x() == logicalAnchor.left() + 8 &&
                label->geometry().bottom() == logicalAnchor.bottom() - 8,
            "result preview status must sit inside the selection's bottom-left corner");
    require(label->testAttribute(Qt::WA_TransparentForMouseEvents) &&
                label->focusPolicy() == Qt::NoFocus &&
                label->styleSheet().contains(QStringLiteral("rgba(0, 0, 0, 150)")),
            "result preview status must reuse the recording readout appearance and input policy");
    const QImage rendered = renderCanvas(*canvas);
    require(rendered.pixelColor(selection.center()) == QColor(90, 120, 180),
            "result preview must paint the selected stitched image area");
    require(rendered.pixelColor(5, 5) == QColor(0, 0, 0, 128),
            "result preview must retain the mask outside the screenshot selection");
    overlay.setScrollingResultPreview(preview, selection, true, {Qt::Horizontal, {0.25, 0.75}});
    const QImage withGuides = renderCanvas(*canvas);
    require(withGuides.pixelColor(140, 65) == QColor(Qt::red) &&
                withGuides.pixelColor(140, 155) == QColor(Qt::red),
            "the overlay must forward both crop guides at their preview positions");
    overlay.setScrollingResultPreview(preview, selection);
    require(renderCanvas(*canvas) == rendered,
            "clearing the crop guides must restore the unmarked preview");
    qApp->installTranslator(&translator);
    QEvent language(QEvent::LanguageChange);
    QCoreApplication::sendEvent(label, &language);
    require(label->toolTip() == QStringLiteral("Result preview translated"),
            "result preview status must refresh after a language change");
    qApp->removeTranslator(&translator);
    overlay.setScrollingResultPreview(preview, selection, false);
    require(!label->isVisible(), "overlays outside the bottom-left owner must hide the readout");
    overlay.setScrollingResultPreview(preview, selection);
    overlay.clearScrollingResultPreview();
    require(overlay.mask().isEmpty() && !label->isVisible() && overlay.winId() == nativeId,
            "ending preview must leave the overlay unmasked and hide the readout synchronously");
    require(renderCanvas(*canvas).pixelColor(selection.center()).alpha() == 0,
            "ending preview must remove stitched pixels before manual capture resumes");
    overlay.setScrollingResultPreview(preview, selection);
    overlay.hide();
    require(!overlay.screenshotRendererForTesting()->hasScrollingResultPreview() &&
                overlay.mask().isEmpty(),
            "hiding the capture overlay must discard transient result preview state");
    overlay.show();
    QApplication::processEvents();
    overlay.setScrollingResultPreview(preview, selection);
    overlay.setScrollingCaptureMode(false);
    require(!overlay.screenshotRendererForTesting()->hasScrollingResultPreview() &&
                !label->isVisible() && overlay.mask().isEmpty(),
            "ending scrolling capture must discard the preview and restore the full surface");
}

void scrollingInputModeKeepsNativeSurfacesStable() {
    class SurfaceObserver final : public QObject {
      public:
        int transitions = 0;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
                event->type() == QEvent::WinIdChange) {
                ++transitions;
            }
            return false;
        }
    };
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.setCaptureGeometry(QRect(60, 70, 300, 300));
    overlay.show();
    QApplication::processEvents();
    const WId overlayId = overlay.winId();
    SurfaceObserver overlayObserver;
    overlay.installEventFilter(&overlayObserver);
#ifdef Q_OS_WIN
    const bool native = QGuiApplication::platformName() == QStringLiteral("windows");
    const auto hwnd = reinterpret_cast<HWND>(overlayId);
    const LONG_PTR initialStyle = native ? GetWindowLongPtrW(hwnd, GWL_EXSTYLE) : 0;
#endif
    const QRect selection(20, 20, 180, 180);
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(selection);
    QImage preview(128, 128, QImage::Format_RGBA8888);
    preview.fill(Qt::blue);
    overlay.updateScrollingThumbnail({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 128});
    QApplication::processEvents();
    QWidget* thumbnail = overlay.scrollingThumbnailWindow();
    const WId previewId = thumbnail->winId();
    SurfaceObserver previewObserver;
    thumbnail->installEventFilter(&previewObserver);
    for (int update = 0; update < 10; ++update) {
        overlay.updateScrollingThumbnail(
            {preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 128});
        QApplication::processEvents();
    }
    require(overlay.winId() == overlayId && thumbnail->winId() == previewId &&
                overlayObserver.transitions == 0 && previewObserver.transitions == 0,
            "scrolling must preserve native surfaces without hide/show cycles");
    require(overlay.mask().isEmpty(),
            "preview updates must leave the overlay without a native mask");
#ifdef Q_OS_WIN
    if (native) {
        require(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) == (initialStyle | WS_EX_TRANSPARENT),
                "scrolling must change only the existing overlay's native input transparency");
        require((GetWindowLongPtrW(reinterpret_cast<HWND>(previewId), GWL_EXSTYLE) &
                 WS_EX_TRANSPARENT) == 0,
                "preview input must remain enabled independently of the overlay");
    }
#endif
    for (const bool showPreview : {true, false}) {
        if (showPreview) {
            overlay.setScrollingResultPreview(preview, selection);
        } else {
            overlay.clearScrollingResultPreview();
        }
        require(overlay.mask().isEmpty() && thumbnail->isVisible(),
                "preview transitions must leave the overlay unmasked and the thumbnail visible");
#ifdef Q_OS_WIN
        if (native) {
            require(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) == (initialStyle | WS_EX_TRANSPARENT),
                    "preview transitions must preserve whole-window input transparency");
            const HRGN region = CreateRectRgn(0, 0, 0, 0);
            require(region != nullptr, "the native mask check requires a region");
            const int regionType = GetWindowRgn(hwnd, region);
            DeleteObject(region);
            require(regionType == ERROR, "scrolling must not install a native window region");
        }
#endif
    }
    const QPoint previousPosition = thumbnail->pos();
    overlay.move(overlay.pos() + QPoint(15, 20));
    require(thumbnail->pos() == previousPosition + QPoint(15, 20),
            "the preview must follow the capture display in global coordinates");
    overlay.setScrollingCaptureMode(false);
    QApplication::processEvents();
    require(overlay.winId() == overlayId && overlayObserver.transitions == 0 &&
                overlay.scrollingThumbnailWindow() == nullptr,
            "leaving scrolling must destroy the preview without replacing or hiding the overlay");
#ifdef Q_OS_WIN
    if (native) {
        require(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) == initialStyle,
                "leaving scrolling must restore native input styles");
    }
#endif
}

void historyLoadingMessageFollowsVisibility() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(420, 240);
    overlay.show();
    QApplication::processEvents();

    adqt::widgets::AdMessage* messages = adqt::widgets::AdMessageService::instance(&overlay);
    require(messages != nullptr, "history message service was not created");
    require(messages->count() == 0, "history message should start closed");

    overlay.setHistoryLoadingVisible(true);
    require(messages->count() == 1, "history loading message was not shown");
    auto* label = overlay.findChild<QLabel*>(QStringLiteral("ad-message-content"));
    require(label != nullptr, "history message content was not created");
    require(label->text() == QStringLiteral("Loading screenshot history"),
            "history loading message text is incorrect");
    require(overlay.findChild<QWidget*>(QStringLiteral("ad-message-notice")) != nullptr,
            "history loading prompt did not use the ant_design_qt message component");

    overlay.setHistoryLoadingVisible(false);
    require(messages->count() == 0, "history loading message was not hidden");
}

void horizontalScrollingThumbnailUsesColumnTilesAndHorizontalInteraction() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(ScreenshotScrollingRecognitionMode::Horizontal);
    thumbnail.setMaximumPreviewExtent(220);
    thumbnail.setCaptureViewportSize(QSize(220, 128));

    QImage initial(300, 128, QImage::Format_RGBA8888);
    initial.fill(QColor(20, 40, 60));
    thumbnail.applyPreview({QSize(300, 128), 0, ScreenshotScrollingPreviewPatch{initial}},
                           {0, 300});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    require(thumbnail.size() == QSize(220, 128),
            "horizontal preview should be wide with a fixed 128-pixel height");
    auto* scrollBar = thumbnail.findChild<QScrollBar*>();
    require(scrollBar != nullptr && scrollBar->orientation() == Qt::Horizontal &&
                !scrollBar->isHidden(),
            "horizontal preview should expose a horizontal scrollbar when clipped");

    QImage appended(180, 128, QImage::Format_RGBA8888);
    appended.fill(QColor(80, 100, 120));
    thumbnail.applyPreview(
        {QSize(480, 128), 260,
         ScreenshotScrollingPreviewPatch{appended, ScreenshotScrollingStitchChange::Append}},
        {0, 480});
    QImage prepended(90, 128, QImage::Format_RGBA8888);
    prepended.fill(QColor(140, 160, 180));
    thumbnail.applyPreview(
        {QSize(570, 128), 0,
         ScreenshotScrollingPreviewPatch{prepended, ScreenshotScrollingStitchChange::Prepend}},
        {0, 570});

    QImage expected(570, 128, QImage::Format_RGBA8888);
    QPainter painter(&expected);
    painter.drawImage(QPoint(0, 0), prepended);
    painter.drawImage(QPoint(90, 0), initial);
    painter.drawImage(QPoint(390, 0), appended);
    painter.end();
    require(thumbnail.previewImageForTesting() == expected,
            "horizontal preview tiles should preserve prepended and appended column order");
    constexpr qsizetype tileBytes = 128 * 256 * 4;
    require(thumbnail.previewAllocatedBytesForTesting() <=
                thumbnail.previewLogicalBytesForTesting() + tileBytes,
            "horizontal preview allocation should stay within one spare column tile");

    scrollBar->setValue(0);
    const QPoint handlePosition(0, 64);
    QMouseEvent hoverHandle(QEvent::MouseMove, QPointF(handlePosition),
                            QPointF(thumbnail.mapToGlobal(handlePosition)), Qt::NoButton,
                            Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&thumbnail, &hoverHandle);
    require(thumbnail.cursor().shape() == Qt::SizeHorCursor,
            "horizontal trim handles should use the horizontal resize cursor");

    const int beforeWheel = scrollBar->value();
    QWheelEvent wheel(QPointF(thumbnail.rect().center()),
                      thumbnail.mapToGlobal(thumbnail.rect().center()), QPoint(), QPoint(0, -120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&thumbnail, &wheel);
    require(wheel.isAccepted() && scrollBar->value() > beforeWheel,
            "vertical wheel input should scroll a horizontal preview as a fallback");
}

void horizontalScrollingThumbnailPrefersAboveThenBelowSelection() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(520, 420);
    overlay.show();
    QApplication::processEvents();
    const QImage preview(360, 128, QImage::Format_RGBA8888);
    const QRect upperSelection(40, 30, 320, 100);
    overlay.setScrollingCaptureMode(true);
    overlay.beginScrollingThumbnail(upperSelection, ScreenshotScrollingRecognitionMode::Horizontal);

    auto* thumbnail = dynamic_cast<ScreenshotScrollingThumbnailWidget*>(overlay.findChild<QWidget*>(
        QStringLiteral("screenshot-scrolling-thumbnail"), Qt::FindDirectChildrenOnly));
    require(thumbnail != nullptr, "overlay should own the horizontal scrolling preview");
    overlay.updateScrollingThumbnail({QSize(360, 128), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 360});
    QApplication::processEvents();
    require(thumbnail->geometry().top() > overlay.captureGeometry().top() + upperSelection.bottom(),
            "horizontal preview should fall below a selection when above does not fit");

    const QRect lowerSelection(40, 290, 320, 100);
    overlay.beginScrollingThumbnail(lowerSelection, ScreenshotScrollingRecognitionMode::Horizontal);
    overlay.updateScrollingThumbnail({QSize(360, 128), 0, ScreenshotScrollingPreviewPatch{preview}},
                                     {0, 360});
    QApplication::processEvents();
    require(thumbnail->geometry().bottom() < overlay.captureGeometry().top() + lowerSelection.top(),
            "horizontal preview should move above a low selection when below does not fit");
}

void screenshotMessagesFollowSelectionAndRememberTheirOwner() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime firstCanvasRuntime;
    auto* firstCanvas = new SnowCanvasWidget(firstCanvasRuntime);
    SnowCanvasRuntime secondCanvasRuntime;
    auto* secondCanvas = new SnowCanvasWidget(secondCanvasRuntime);
    ScreenshotOverlayWindow firstOverlay(eventSink, firstCanvas);
    ScreenshotOverlayWindow secondOverlay(eventSink, secondCanvas);
    firstOverlay.resize(320, 240);
    secondOverlay.resize(320, 240);
    firstOverlay.show();
    secondOverlay.show();

    CapturedDisplayModel firstDisplay;
    firstDisplay.canvasRect = QRect(0, 0, 320, 240);
    firstDisplay.active = true;
    CapturedDisplayModel secondDisplay;
    secondDisplay.canvasRect = QRect(320, 0, 320, 240);
    secondDisplay.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(firstDisplay, &firstOverlay);
    displays.appendDisplay(secondDisplay, &secondOverlay);

    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(40, 40, 120, 80));
    QWidget toolbarFallback;
    ScreenshotMessageService messages(displays, geometry, selection,
                                      [&toolbarFallback]() { return &toolbarFallback; });
    const QString key = QStringLiteral("screenshot-message-owner-test");

    messages.loading(key, QStringLiteral("Preparing screenshot"));
    auto* firstMessages = adqt::widgets::AdMessageService::instance(&firstOverlay);
    auto* secondMessages = adqt::widgets::AdMessageService::instance(&secondOverlay);
    require(firstMessages != nullptr && firstMessages->count() == 1,
            "a selection message should use the overlay containing the selection");
    require(secondMessages != nullptr && secondMessages->count() == 0,
            "a selection message should not appear on another display");

    messages.loading(key, QStringLiteral("Preparing screenshot"), QRectF(360, 40, 120, 80));
    require(firstMessages->count() == 0,
            "moving a keyed message should clear it from its previous overlay");
    require(secondMessages->count() == 1,
            "explicit asynchronous geometry should choose the matching display overlay");

    selection.setSelectionRect(QRectF(40, 40, 120, 80));
    messages.destroy(key);
    require(secondMessages->count() == 0,
            "destroying a keyed message should use its remembered owner");
}

void screenshotMessagesFallBackWhenNoOverlayIsAvailable() {
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(40, 40, 120, 80));
    QWidget toolbarFallback;
    ScreenshotMessageService messages(displays, geometry, selection,
                                      [&toolbarFallback]() { return &toolbarFallback; });

    messages.error(QStringLiteral("screenshot-message-fallback-test"),
                   QStringLiteral("Unable to prepare screenshot"));
    auto* fallbackMessages = adqt::widgets::AdMessageService::instance(&toolbarFallback);
    require(fallbackMessages != nullptr && fallbackMessages->count() == 1,
            "a screenshot message should use the toolbar fallback when no overlay exists");

    QWidget preferredOwner;
    messages.warning(QStringLiteral("screenshot-message-preferred-owner-test"),
                     QStringLiteral("Recognition unavailable"), {}, &preferredOwner);
    auto* preferredMessages = adqt::widgets::AdMessageService::instance(&preferredOwner);
    require(preferredMessages != nullptr && preferredMessages->count() == 1,
            "an explicit recognition window should take precedence over the fallback");
}

void canvasLeavesWheelZoomToHost() {
    SnowCanvasRuntime canvasRuntime;
    WheelTestCanvas canvas{canvasRuntime};
    canvas.resize(200, 200);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "the wheel zoom test should initialize the camera");
    require(canvas.setCanvasTool(SnowCanvasTool::Select),
            "the wheel zoom test should use the generic selection tool");

    const QRectF probe(-10.0, -10.0, 20.0, 20.0);
    const QRect initialViewRect = canvas.viewRectForCanvasRect(probe);
    require(!initialViewRect.isEmpty(), "the wheel zoom test should resolve a view rect");
    const auto sendWheel = [&canvas]() {
        const QPointF localPosition(100.0, 100.0);
        QWheelEvent event(localPosition, canvas.mapToGlobal(localPosition.toPoint()), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        event.ignore();
        canvas.dispatchWheel(&event);
        return event.isAccepted();
    };

    require(sendWheel(), "the canvas should consume unclaimed wheel input");
    require(canvas.viewRectForCanvasRect(probe) == initialViewRect,
            "wheel input must leave camera zoom to the host");
}

void regionEventsRemainOwnedByOverlay() {
    class Sink final : public NoopOverlayEventSink {
      public:
        int presses = 0, releases = 0, doubles = 0, completions = 0;
        bool shouldHandleOverlayMouseEvent(const ScreenshotOverlayWindow*, const QPointF&,
                                           bool) const override {
            return true;
        }
        void handleOverlayMousePress(ScreenshotOverlayWindow*, const QPointF&) override {
            ++presses;
        }
        void handleOverlayMouseRelease(ScreenshotOverlayWindow*, const QPointF&) override {
            ++releases;
        }
        bool handleRegionDoubleClick(ScreenshotOverlayWindow*, const QPointF&) override {
            ++doubles;
            return true;
        }
        std::optional<snow_shot::mouse::Action> lastAction;
        void handleMouseCompletion(snow_shot::mouse::Action action, ScreenshotOverlayWindow*,
                                   const QPointF&) override {
            ++completions;
            lastAction = action;
        }
    } sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.resize(320, 240);
    overlay.show();
    QApplication::processEvents();
    const QPointF point(100, 150);
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                      QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, point, canvas->mapToGlobal(point.toPoint()), Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    }
    require(sink.presses == 1 && sink.releases == 2 && sink.doubles == 1 && sink.completions == 0,
            "Qt double-click sequence must reach region handling without invoking completion");
    {
        namespace mouse = snow_shot::mouse;
        auto& config = snow_shot::storage::ApplicationStorage::instance().configuration();
        const auto key = mouse::definition(mouse::Action::ShotPin).key();
        const auto previous = config.value(key);
        const auto restore = qScopeGuard([&] { config.setValue(key, previous); });
        require(config.setValue(key, mouse::encode({mouse::Kind::Click, Qt::BackButton})),
                "rebind Pin to side button 1");
        const auto send = [&](QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons held,
                              QPointF local, Qt::KeyboardModifiers keys = {}) {
            QMouseEvent event(type, local, canvas->mapToGlobal(local), button, held, keys);
            QApplication::sendEvent(canvas, &event);
        };
        for (auto button : {Qt::MiddleButton, Qt::BackButton}) {
            send(QEvent::MouseButtonPress, button, button, point);
            require(sink.completions == 0, "no action is dispatched on press");
            send(QEvent::MouseButtonRelease, button, {}, point);
        }
        require(sink.completions == 1 && sink.lastAction == mouse::Action::ShotPin,
                "only the rebound side button completes Pin");
        send(QEvent::MouseButtonPress, Qt::BackButton, Qt::BackButton, point);
        send(QEvent::MouseMove, Qt::NoButton, Qt::BackButton, point + QPointF(40, 0));
        send(QEvent::MouseButtonRelease, Qt::BackButton, {}, point);
        send(QEvent::MouseButtonPress, Qt::BackButton, Qt::BackButton, point, Qt::ShiftModifier);
        send(QEvent::MouseButtonRelease, Qt::BackButton, {}, point, Qt::ShiftModifier);
        require(sink.completions == 1,
                "crossing the drag threshold and extra modifiers suppress completion");
    }
    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Polyline);
    QApplication::processEvents();
    auto* control = overlay.findChild<QWidget*>(QStringLiteral("screenshotRegionTypeControl"));
    auto* button = overlay.findChild<QPushButton*>(QStringLiteral("screenshotRegionType_curve"));
    require(control && button && overlay.rect().contains(control->geometry()),
            "floating region hint fits a narrow screenshot window");
    require(control->testAttribute(Qt::WA_TransparentForMouseEvents) &&
                overlay.childAt(button->mapTo(&overlay, button->rect().center())) == canvas &&
                button->focusPolicy() == Qt::NoFocus && !button->isCheckable(),
            "region hint is transparent to pointer and keyboard input");
    button->click();
    require(!button->isChecked() && sink.presses == 1 && sink.releases == 2,
            "region hint cannot change its display state or consume selection input");
    const QPointF outside = overlay.mapToGlobal(QPoint(0, overlay.height() - 1));
    const QRectF controlGlobal(control->mapToGlobal(QPoint()), control->size());
    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Polyline, controlGlobal,
                                        outside);
    require(!control->isVisible(), "selection overlapping the area type hint hides it");
    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Polyline, {}, outside);
    require(control->isVisible(), "area type hint returns when unobscured");
    auto* hintLabel = control->findChild<QLabel*>();
    require(hintLabel != nullptr, "floating area type control exposes its hint label");
    const QPointF hintCenter(hintLabel->rect().center());
    QMouseEvent hintMove(QEvent::MouseMove, hintCenter,
                         hintLabel->mapToGlobal(hintCenter.toPoint()), Qt::NoButton, Qt::NoButton,
                         Qt::NoModifier);
    QApplication::sendEvent(hintLabel, &hintMove);
    require(!control->isVisible(), "pointer movement over the area type hint hides it");
    QMouseEvent awayMove(QEvent::MouseMove, QPointF(0, canvas->height() - 1), outside, Qt::NoButton,
                         Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &awayMove);
    require(control->isVisible(), "area type hint returns when the pointer moves away");
    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Polyline, {},
                                        button->mapToGlobal(button->rect().center()));
    require(!control->isVisible(), "pointer movement over a region icon hides the hint");
    overlay.setRegionTypeControlVisible(false, ScreenshotRegionType::Polyline, {}, outside);
    require(!control->isVisible(), "disabled area type hint remains hidden");

    const snow_shot::storage::ScreenshotShortcutSettings settings;
    const QString nextId = QStringLiteral("next_selection_type");
    const QString previousId = QStringLiteral("previous_selection_type");
    const auto nextDefault = settings.shortcuts(nextId);
    const auto previousDefault = settings.shortcuts(previousId);
    const auto display = [](const auto& bindings) {
        return snow_shot::shortcuts::formatShortcutListDisplayText(
            bindings, snow_shot::shortcuts::ShortcutPolicy::Application);
    };
    const auto nextHint = [&display](const auto& bindings) {
        return QStringLiteral("%1 to switch region type").arg(display(bindings));
    };
    overlay.resize(1280, 720);
    QApplication::processEvents();
    require(control->width() <=
                std::max(150,
                         hintLabel->fontMetrics().boundingRect(nextHint(nextDefault)).width() + 32),
            "the floating region hint must use the next hint's natural width on a wide overlay");
    require(hintLabel->text() == nextHint(nextDefault),
            "the floating region hint must display only the configured next cycling shortcut");
    const snow_shot::shortcuts::ShortcutBindingList nextCustom{QStringLiteral("Alt+F6"),
                                                               QStringLiteral("Alt+F7")};
    const snow_shot::shortcuts::ShortcutBindingList previousCustom{QStringLiteral("Alt+F8")};
    overlay.setRegionTypeControlVisible(true, ScreenshotRegionType::Polyline, {}, outside);
    require(settings.setShortcuts(nextId, nextCustom) &&
                settings.setShortcuts(previousId, previousCustom) &&
                hintLabel->text() == nextHint(nextCustom),
            "the next cycling hint must follow live settings without showing the previous hint");
    overlay.resize(200, 240);
    QApplication::processEvents();
    require(overlay.rect().contains(control->geometry()) &&
                hintLabel->height() >= hintLabel->heightForWidth(hintLabel->width()),
            "a long custom hint must wrap without clipping inside a narrow overlay");

    class RegionHintTranslator final : public QTranslator {
      public:
        QString prefix = QStringLiteral("Localized next:\n");
        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            if (QByteArray(context) == "ScreenshotRegionTypeControl" &&
                QByteArray(source) == "%1 to switch region type")
                return prefix + QStringLiteral("%1");
            return {};
        }
    } translator;
    qApp->installTranslator(&translator);
    QEvent language(QEvent::LanguageChange);
    QCoreApplication::sendEvent(control, &language);
    require(hintLabel->text() == translator.prefix + display(nextCustom),
            "the next cycling hint must retranslate on LanguageChange");
    overlay.resize(1280, 720);
    QApplication::processEvents();
    require(
        control->width() <=
            std::max(
                {150,
                 hintLabel->fontMetrics().boundingRect(translator.prefix.chopped(1)).width() + 32,
                 hintLabel->fontMetrics().boundingRect(display(nextCustom)).width() + 32}),
        "translated line breaks must measure the widest line instead of adding line widths");
    translator.prefix = QStringLiteral("Refreshed next: ");
    snow_shot::shortcuts::ShortcutDisplayService::instance().refresh();
    require(hintLabel->text() == translator.prefix + display(nextCustom),
            "keyboard-layout display refresh must rebuild the cached next cycling hint");
    qApp->removeTranslator(&translator);
    QCoreApplication::sendEvent(control, &language);
    require(settings.setShortcuts(nextId, {snow_shot::shortcuts::unavailableForeignShortcut()}) &&
                !settings.shortcuts(nextId).isEmpty() && hintLabel->isHidden() &&
                hintLabel->text().isEmpty(),
            "an unavailable saved shortcut must hide the entire cycling hint");
    require(settings.setShortcuts(nextId, {}) && hintLabel->isHidden() &&
                hintLabel->text().isEmpty(),
            "disabling next cycling must hide its hint even when previous cycling is enabled");
    require(settings.setShortcuts(previousId, {}) && hintLabel->isHidden() &&
                hintLabel->text().isEmpty(),
            "changing previous cycling must leave the disabled next hint hidden");
    require(settings.setShortcuts(nextId, nextDefault) && !hintLabel->isHidden() &&
                hintLabel->text() == nextHint(nextDefault),
            "restoring next cycling must show its hint when previous cycling is disabled");
    require(settings.setShortcuts(previousId, previousDefault) &&
                hintLabel->text() == nextHint(nextDefault),
            "restoring previous cycling must not add a hint line");
    overlay.resize(200, 240);
    QApplication::processEvents();
    require(overlay.rect().contains(control->geometry()),
            "restoring the default next hint must retain the narrow overlay layout");
}

void canvasDragKeepsMouseEventsAcrossSelectionBorder() {
    class Canvas final : public SnowCanvasWidget {
      public:
        using SnowCanvasWidget::SnowCanvasWidget;
        int moves = 0;
        int releases = 0;

      protected:
        void mouseMoveEvent(QMouseEvent* event) override {
            ++moves;
            SnowCanvasWidget::mouseMoveEvent(event);
        }
        void mouseReleaseEvent(QMouseEvent* event) override {
            ++releases;
            SnowCanvasWidget::mouseReleaseEvent(event);
        }
    };
    class Sink final : public NoopOverlayEventSink {
      public:
        int borderPresses = 0;
        int borderMoves = 0;
        int borderReleases = 0;

        bool shouldHandleOverlayMouseEvent(const ScreenshotOverlayWindow*, const QPointF& point,
                                           bool) const override {
            return point.x() >= 195.0 && point.x() <= 205.0;
        }
        void handleOverlayMousePress(ScreenshotOverlayWindow*, const QPointF&) override {
            ++borderPresses;
        }
        void handleOverlayMouseMove(ScreenshotOverlayWindow*, const QPointF&) override {
            ++borderMoves;
        }
        void handleOverlayMouseRelease(ScreenshotOverlayWindow*, const QPointF&) override {
            ++borderReleases;
        }
    } sink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new Canvas(canvasRuntime);
    ScreenshotOverlayWindow overlay(sink, canvas);
    overlay.resize(320, 240);
    overlay.show();
    QApplication::processEvents();
    canvas->setInteractionEnabled(true);
    require(canvas->setCanvasTool(SnowCanvasTool::Shape), "activate overlay shape tool");
    overlay.setScreenshotSelection(QRectF(50, 40, 150, 160), true, 0);

    const auto send = [canvas](QEvent::Type type, const QPointF& point, Qt::MouseButton button,
                               Qt::MouseButtons buttons) {
        QMouseEvent event(type, point, canvas->mapToGlobal(point.toPoint()), button, buttons,
                          Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    };
    send(QEvent::MouseButtonPress, QPointF(120, 100), Qt::LeftButton, Qt::LeftButton);
    require(QWidget::mouseGrabber() == canvas, "shape drag must grab the canvas pointer");
    send(QEvent::MouseMove, QPointF(170, 110), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPointF(198, 110), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPointF(220, 110), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, QPointF(200, 110), Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, QPointF(200, 110), Qt::LeftButton, Qt::NoButton);
    require(canvas->moves == 4 && canvas->releases == 1 && sink.borderMoves == 0 &&
                sink.borderReleases == 0,
            "an active canvas drag must receive moves and release across the selection border");
    require(canvas->canvasHistoryState().canUndo,
            "releasing the shape drag on the border must commit the drawing");
    require(QWidget::mouseGrabber() != canvas, "shape release must end canvas pointer capture");

    send(QEvent::MouseMove, QPointF(200, 110), Qt::NoButton, Qt::NoButton);
    send(QEvent::MouseButtonPress, QPointF(200, 110), Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, QPointF(200, 110), Qt::LeftButton, Qt::NoButton);
    require(sink.borderMoves == 1 && sink.borderPresses == 1 && sink.borderReleases == 1 &&
                canvas->releases == 1,
            "selection-border hover and resize input must resume after the canvas drag");
}

void overlayTextWrapUsesScreenshotSelection() {
    NoopOverlayEventSink sink;
    SnowCanvasRuntime runtime;
    auto* leftCanvas = new SnowCanvasWidget(runtime);
    auto* rightCanvas = new SnowCanvasWidget(runtime);
    ScreenshotOverlayWindow left(sink, leftCanvas);
    ScreenshotOverlayWindow right(sink, rightCanvas);
    left.resize(400, 300);
    right.resize(400, 300);
    left.show();
    right.show();
    QApplication::processEvents();
    require(leftCanvas->setViewportCamera(-200.0, 50.0, 1.0) &&
                rightCanvas->setViewportCamera(200.0, 50.0, 1.0),
            "initialize adjacent screenshot canvas viewports");

    CapturedDisplayModel leftDisplay;
    leftDisplay.canvasRect = QRect(-400, -100, 400, 300);
    leftDisplay.active = true;
    CapturedDisplayModel rightDisplay;
    rightDisplay.canvasRect = QRect(0, -100, 400, 300);
    rightDisplay.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(leftDisplay, &left);
    displays.appendDisplay(rightDisplay, &right);
    ScreenshotOverlayCanvasPresenter presenter({});
    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(-80.0, -60.0, 220.0, 130.0);
    state.present = true;
    presenter.updateOverlayState(displays, state, false, false, false);
    require(leftCanvas->textEditingBounds() == std::optional<QRectF>(state.bounds) &&
                rightCanvas->textEditingBounds() == std::optional<QRectF>(state.bounds),
            "text wraps to the complete screenshot selection across both displays");

    leftCanvas->setInteractionEnabled(true);
    require(leftCanvas->setCanvasTool(SnowCanvasTool::Text), "activate screenshot text input");
    SnowCanvasTextStyle style;
    style.fontSize = 18.0;
    require(leftCanvas->setCanvasTextStyle(style), "set deterministic screenshot text size");
    const QPointF anchor(-65.0, -40.0);
    const QPointF position = leftCanvas->canvasToViewTransform().map(anchor);
    canvas_quick_selection_test::mouse(*leftCanvas, QEvent::MouseButtonPress, position,
                                       Qt::LeftButton, Qt::LeftButton);
    canvas_quick_selection_test::mouse(*leftCanvas, QEvent::MouseButtonRelease, position,
                                       Qt::LeftButton, Qt::NoButton);
    require(leftCanvas->hasActiveTextEditing(), "start screenshot text within the selection");
    const QString input =
        QStringLiteral("Screenshot text wraps within the selected area. ").repeated(4);
    QInputMethodEvent event;
    event.setCommitString(input);
    QApplication::sendEvent(leftCanvas, &event);
    require(leftCanvas->resetEditingStatePreservingTool(), "commit wrapped screenshot text");
    const QJsonArray documentSlots = QJsonDocument::fromJson(runtime.serializeDocumentSession())
                                         .object()
                                         .value(QStringLiteral("document"))
                                         .toObject()
                                         .value(QStringLiteral("slots"))
                                         .toArray();
    require(documentSlots.size() == 1, "screenshot input commits one annotation");
    const QJsonObject text = documentSlots.first()
                                 .toObject()
                                 .value(QStringLiteral("data"))
                                 .toObject()
                                 .value(QStringLiteral("Text"))
                                 .toObject();
    const double width = text.value(QStringLiteral("width")).toDouble();
    const double centerX =
        text.value(QStringLiteral("center")).toObject().value(QStringLiteral("x")).toDouble();
    require(text.value(QStringLiteral("text")).toString() == input &&
                text.value(QStringLiteral("auto_resize")).toBool() &&
                text.value(QStringLiteral("height")).toDouble() > style.fontSize * 2.0 &&
                centerX - width / 2.0 >= state.bounds.left() - 0.0001 &&
                centerX + width / 2.0 <= state.bounds.right() + 0.0001 && width > -anchor.x(),
            "committed automatic-width text wraps inside the selection beyond the monitor edge");

    state.bounds = QRectF(20.0, 0.0, 60.0, 40.0);
    presenter.updateOverlayState(displays, state, false, false, false);
    require(!leftCanvas->textEditingBounds().has_value() &&
                rightCanvas->textEditingBounds() == std::optional<QRectF>(state.bounds),
            "selection changes clear bounds on displays outside the selected area");
    right.clearScreenshotSelection();
    require(!rightCanvas->textEditingBounds().has_value(),
            "clearing a screenshot selection removes its text wrapping constraint");
    right.setScreenshotSelection(QRectF(80.0, 40.0, -60.0, -40.0), false, 0);
    require(rightCanvas->textEditingBounds() == std::optional<QRectF>(state.bounds),
            "reused screenshot selections normalize their text wrapping area");
    right.resetScreenshotRendering();
    require(!rightCanvas->textEditingBounds().has_value(),
            "reusing an overlay starts without the previous text wrapping constraint");
}

void overlayPreservesWheelGestureMetadata() {
    NoopOverlayEventSink eventSink;
    eventSink.consumeWheel = true;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(300, 200);
    overlay.show();
    QApplication::processEvents();
    const QPointF position(150, 100);
    QWheelEvent event(position, canvas->mapToGlobal(position.toPoint()), QPoint(0, 2), QPoint(0, 4),
                      Qt::NoButton, Qt::NoModifier, Qt::ScrollMomentum, false,
                      Qt::MouseEventSynthesizedBySystem);
    event.setTimestamp(1234);
    eventSink.wheelReceived = [&](const QWheelEvent& received) {
        require(&received == &event && received.position() == position &&
                    received.pixelDelta() == QPoint(0, 2) &&
                    received.angleDelta() == QPoint(0, 4) &&
                    received.phase() == Qt::ScrollMomentum && received.timestamp() == 1234 &&
                    received.source() == Qt::MouseEventSynthesizedBySystem,
                "overlay must forward the complete wheel event for gesture normalization");
    };
    QApplication::sendEvent(canvas, &event);
    require(eventSink.wheelCalls == 1 && event.isAccepted(),
            "overlay must consume the forwarded wheel gesture");
}

void overlayPassesTextDraftWheelToCanvas() {
    NoopOverlayEventSink eventSink;
    eventSink.consumeWheel = true;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(300, 200);
    overlay.show();
    QApplication::processEvents();
    canvas->setInteractionEnabled(true);
    require(canvas->setCanvasTool(SnowCanvasTool::Text), "activate overlay text tool");

    const QPointF position(150.0, 100.0);
    const auto sendWheel = [&] {
        QWheelEvent event(position, canvas->mapToGlobal(position.toPoint()), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &event);
    };
    const double initialFontSize = canvas->canvasStyleToolbarState().textStyle.fontSize;
    sendWheel();
    require(eventSink.wheelCalls == 1 &&
                canvas->canvasStyleToolbarState().textStyle.fontSize == initialFontSize,
            "overlay owns wheel input when no text draft is active");

    QMouseEvent press(QEvent::MouseButtonPress, position, canvas->mapToGlobal(position.toPoint()),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press);
    require(canvas->hasActiveTextEditing(), "overlay starts a text draft");
    sendWheel();
    require(eventSink.wheelCalls == 1 &&
                canvas->canvasStyleToolbarState().textStyle.fontSize == initialFontSize + 1.0,
            "overlay passes an active text draft's wheel input to the canvas");
}

void disabledCanvasBlocksWidgetLevelToolInput() {
    SnowCanvasRuntime canvasRuntime;
    WheelTestCanvas canvas{canvasRuntime};
    canvas.resize(200, 160);
    canvas.show();
    require(canvas.setViewportCamera(0.0, 0.0, 1.0),
            "the interaction-gate test should initialize the camera");
    require(canvas.setCanvasTool(SnowCanvasTool::SerialNumber),
            "the interaction-gate test should activate Serial Number");

    const auto sendFontSizeWheel = [&canvas]() {
        const QPointF position(canvas.rect().center());
        QWheelEvent event(position, canvas.mapToGlobal(position.toPoint()), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        event.ignore();
        canvas.dispatchWheel(&event);
    };

    const double initialFontSize = canvas.canvasStyleToolbarState().serialNumberStyle.fontSize;
    canvas.setInteractionEnabled(false);
    sendFontSizeWheel();
    require(canvas.canvasStyleToolbarState().serialNumberStyle.fontSize == initialFontSize,
            "disabled interaction must block widget-level Serial Number wheel edits");

    canvas.setInteractionEnabled(true);
    sendFontSizeWheel();
    require(canvas.canvasStyleToolbarState().serialNumberStyle.fontSize > initialFontSize,
            "re-enabled interaction should restore widget-level tool input");
}

void overlayCanvasesAreDisabledUntilCanvasInteractionIsEnabled() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime activeCanvasRuntime;
    auto* activeCanvas = new SnowCanvasWidget(activeCanvasRuntime);
    SnowCanvasRuntime reusableCanvasRuntime;
    auto* reusableCanvas = new SnowCanvasWidget(reusableCanvasRuntime);
    ScreenshotOverlayWindow activeOverlay(eventSink, activeCanvas);
    ScreenshotOverlayWindow reusableOverlay(eventSink, reusableCanvas);

    require(!activeCanvas->interactionEnabled() && !reusableCanvas->interactionEnabled(),
            "new screenshot overlays must not accept canvas input while Move is active");

    CapturedDisplayModel activeDisplay;
    activeDisplay.active = true;
    CapturedDisplayModel reusableDisplay;
    reusableDisplay.active = false;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(activeDisplay, &activeOverlay);
    displays.appendDisplay(reusableDisplay, &reusableOverlay);

    ScreenshotOverlayCanvasPresenter presenter({});
    presenter.setCanvasInteractionEnabled(displays, true);
    require(activeCanvas->interactionEnabled() && reusableCanvas->interactionEnabled(),
            "enabling a drawing tool must enable every reusable overlay canvas");

    presenter.setCanvasInteractionEnabled(displays, false);
    require(!activeCanvas->interactionEnabled() && !reusableCanvas->interactionEnabled(),
            "activating a non-drawing tool must disable every reusable overlay canvas");
}

void overlayNativeSurfaceIsReleasedBeforeDeferredObjectDeletion() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    auto* overlay = new ScreenshotOverlayWindow(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay->resize(640, 360);
    overlay->show();
    QApplication::processEvents();
    static_cast<void>(overlay->winId());

    require(overlay->internalWinId() != 0 && overlay->testAttribute(Qt::WA_WState_Created),
            "the teardown test must begin with a live native overlay surface");

    QPointer<ScreenshotOverlayWindow> guard(overlay);
    overlay->releaseNativeSurface();
    require(guard != nullptr,
            "native surface release must keep the event receiver alive until deferred deletion");
    require(overlay->internalWinId() == 0 && !overlay->testAttribute(Qt::WA_WState_Created),
            "native surface release must synchronously destroy the platform window");

    overlay->deleteLater();
    QCoreApplication::sendPostedEvents(overlay, QEvent::DeferredDelete);
    require(guard == nullptr, "the retired overlay must still support normal deferred deletion");
}

void overlayNativeSurfaceRetirementPreservesReusableRenderState() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    overlay.resize(96, 72);

    QImage capturedImage(96, 72, QImage::Format_ARGB32_Premultiplied);
    capturedImage.fill(QColor(37, 113, 211));
    overlay.setScreenshotImage(capturedImage, QRectF(0.0, 0.0, 96.0, 72.0));
    overlay.setScreenshotMaskVisible(true);
    overlay.setScreenshotSelection(QRectF(8.0, 6.0, 64.0, 48.0), true, 0);

    ScreenshotCanvasRenderer* renderer = overlay.screenshotRendererForTesting();
    require(renderer != nullptr, "the retirement test requires an overlay renderer");
    const std::uint64_t contentRevision = renderer->contentRevision();
    require(renderer->hasSelection() && renderer->maskVisible(),
            "the retirement test must begin with reusable render state");

    overlay.show();
    QApplication::processEvents();
    require(overlay.internalWinId() != 0 && overlay.testAttribute(Qt::WA_WState_Created),
            "the retirement test must begin with a live native surface");
    require(!canvas->isHidden(),
            "the retirement test must begin with the canvas in its normal visible state");

    overlay.releaseNativeSurface();

    require(overlay.internalWinId() == 0 && !overlay.testAttribute(Qt::WA_WState_Created),
            "retiring an export presentation must synchronously drop its native surface");
    require(!overlay.updatesEnabled() && !canvas->updatesEnabled(),
            "a retired overlay must not schedule paints without a native surface");
    require(renderer->contentRevision() == contentRevision && renderer->hasSelection() &&
                renderer->maskVisible(),
            "native-surface retirement must preserve renderer state needed by export");
    require(canvas->customRenderer() == renderer,
            "native-surface retirement must preserve the reusable canvas-renderer binding");

    overlay.restoreNativeSurface();

    require(overlay.internalWinId() != 0 && overlay.testAttribute(Qt::WA_WState_Created),
            "the next capture must be able to recreate the retired native surface");
    require(!overlay.isVisible() && overlay.updatesEnabled() && canvas->updatesEnabled(),
            "a restored overlay must match its hidden, update-ready pre-capture state");
    require(!canvas->isHidden(),
            "native-surface restoration must preserve the canvas visibility state");
    require(overlay.mask().isEmpty(), "native-surface restoration must keep the overlay unmasked");
    require(renderer->contentRevision() == contentRevision && renderer->hasSelection() &&
                renderer->maskVisible(),
            "native-surface restoration must not mutate the retained export state");
}

void overlayPoolPrewarmRestoresRetainedNativeSurfaces() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    ScreenshotOverlayPool pool(eventSink, canvasRuntime, shortcutManager, {});
    ScreenshotDisplaySession displaySession;

    pool.prewarmDisplayPool(displaySession, 2);
    ScreenshotOverlayWindow* const first = displaySession.overlayAt(0);
    ScreenshotOverlayWindow* const second = displaySession.overlayAt(1);
    require(first != nullptr && second != nullptr,
            "prewarming the display pool must create every requested overlay");
    require(first->internalWinId() != 0 && second->internalWinId() != 0,
            "newly prewarmed overlays must own native surfaces");

    const auto firstId = first->internalWinId();
    first->releasePresentationBuffers();
    second->releaseNativeSurface();
    require(first->internalWinId() == firstId && second->internalWinId() == 0,
            "the pool must handle retained and destroyed windows together");

    pool.prepareDisplayPoolForCapture(displaySession, 2);

    require(displaySession.overlayAt(0) == first && displaySession.overlayAt(1) == second,
            "capture must retain the pooled overlay objects");
    require(first->internalWinId() == firstId && second->internalWinId() != 0,
            "capture must synchronously recreate only missing windows");
    require(!first->isVisible() && !second->isVisible() && first->updatesEnabled() &&
                second->updatesEnabled(),
            "overlays acquired for capture must remain hidden and update-ready");

    second->releaseNativeSurface();
    pool.prewarmDisplayPool(displaySession, 2);
    pool.prewarmDisplayPool(displaySession, 2);
#ifdef Q_OS_MACOS
    require(!second->internalWinId() && !second->backingStore(),
            "prewarming on macOS must let close finish before replacing a retired window");
#else
    require(second->internalWinId(), "prewarming must restore the window synchronously");
#endif
    QCoreApplication::sendPostedEvents(second);
    require(second->internalWinId() && second->isHidden() && second->updatesEnabled() &&
                second->backingStore()->size().isEmpty(),
            "prewarming must rebuild a hidden window without raster pixels");

    // A queued reveal can reserve the whole group before the pool is replenished.
    second->releaseNativeSurface();
    second->prewarmNativeSurface();
    quint64 reservation = 0;
    QMetaObject::invokeMethod(
        second,
        [&] {
            require(!second->internalWinId(), "capture work must outrank native prewarming");
            reservation = second->beginPresentation();
        },
        Qt::QueuedConnection);
    QCoreApplication::sendPostedEvents(second);
    require(reservation && second->isPresentationCurrent(reservation) && !second->internalWinId(),
            "a queued prewarm must yield to a pending reveal without touching the window");

    second->releaseNativeSurface();
    second->prewarmNativeSurface();
    pool.prepareDisplayPoolForCapture(displaySession, 2);
    const auto acquired = second->beginPresentation();
    second->show();
    const auto shown = second->presentationGeneration();
    QCoreApplication::sendPostedEvents(second);
    require(acquired && second->isVisible() && second->isPresentationCurrent(shown),
            "a stale prewarm must not hide or retire the next capture");

    second->releaseNativeSurface();
    second->prewarmNativeSurface();
    second->releasePresentationBuffers();
    QCoreApplication::sendPostedEvents(second);
    require(!second->internalWinId(), "a later retirement must cancel a pending restore");
    second->prewarmNativeSurface();
    first->releasePresentationBuffers();
    pool.destroyDisplayPool(displaySession);
    require(first->internalWinId() == 0 && second->internalWinId() == 0,
            "pool eviction must synchronously destroy even a retired window");
    QPointer<ScreenshotOverlayWindow> retiring = second;
    QCoreApplication::sendPostedEvents(second);
    require(!retiring || !retiring->internalWinId(),
            "pending work cannot recreate the window of an evicted overlay");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

class BackingStorePreparationPaintProbe final : public QObject {
  public:
    int shows = 0;
    int paints = 0;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show)
            ++shows;
        if (event->type() == QEvent::Paint)
            ++paints;
        return QObject::eventFilter(watched, event);
    }
};

void finishHiddenBackingStorePreparation(ScreenshotOverlayWindow& overlay) {
    for (int slice = 0; overlay.isBackingStorePreparationPendingForTesting() && slice < 1024;
         ++slice) {
        QCoreApplication::sendPostedEvents(&overlay);
    }
    require(!overlay.isBackingStorePreparationPendingForTesting(),
            "bounded hidden backing-store preparation must eventually finish");
}

void overlaySurfaceHistorySurvivesPreparationCancellation() {
    NoopOverlayEventSink sink;
    SnowCanvasRuntime runtime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    overlay.resize(720, 480);
    overlay.restoreNativeSurface();
    const QPointer<QWindow> original = overlay.windowHandle();
    for (int slices : {0, 1, 2}) {
        overlay.prepareBackingStore();
        if (slices == 1) {
            QCoreApplication::sendPostedEvents(&overlay);
            require(overlay.isBackingStorePreparationPendingForTesting(),
                    "the first slice must leave more work queued");
            overlay.resize(721, 480);
        } else if (slices == 2) {
            finishHiddenBackingStorePreparation(overlay);
        }
        overlay.hideForCaptureEnd();
        overlay.releasePresentationBuffers();
        overlay.releasePresentationBuffers();
        QCoreApplication::sendPostedEvents(&overlay);
        require(original && original == overlay.windowHandle() && overlay.isHidden() &&
                    !overlay.updatesEnabled() && overlay.backingStore()->size().isEmpty(),
                "cancellation must release all hidden preparation without replacing the window");
        overlay.restoreNativeSurface();
    }

    // A temporary hide and a fresh preparation do not remove old front or spare buffers.
    overlay.showPreparedFrame();
    QApplication::processEvents();
    require(overlay.isVisible(), "a reused prepared surface must support a normal reveal");
    overlay.hide();
    overlay.prepareBackingStore();
    finishHiddenBackingStorePreparation(overlay);
    overlay.releasePresentationBuffers();
    if (QGuiApplication::platformName() == QStringLiteral("cocoa"))
        require(!original && !overlay.internalWinId() && !overlay.backingStore(),
                "a previously shown Cocoa window must release the entire swap chain");

    overlay.restoreNativeSurface();
    const QPointer<QWindow> fresh = overlay.windowHandle();
    overlay.releasePresentationBuffers();
    require(fresh && fresh == overlay.windowHandle(),
            "a new unpublished window must not inherit the retired surface's history");
    overlay.releaseNativeSurface();
    require(!fresh && !overlay.internalWinId(),
            "terminal eviction must also destroy an unpublished window");
}

void cancelledShowDoesNotRecreateRetiredSurface() {
    class RetireOnShow final : public QObject {
      public:
        bool prewarm = false;

      protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::Show) {
                watched->removeEventFilter(this);
                auto& overlay = *static_cast<ScreenshotOverlayWindow*>(watched);
                overlay.releaseNativeSurface();
                if (prewarm)
                    overlay.prewarmNativeSurface();
            }
            return false;
        }
    };

    for (bool prewarm : {false, true}) {
        NoopOverlayEventSink sink;
        SnowCanvasRuntime runtime;
        ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
        overlay.setCaptureGeometry(QRect(32, 32, 160, 100));
        overlay.restoreNativeSurface();
        const QPointer<QWindow> original = overlay.windowHandle();
        require(original, "the cancelled reveal must start with a native window");

        RetireOnShow filter;
        filter.prewarm = prewarm;
        overlay.installEventFilter(&filter);
        const auto generation = overlay.beginPresentation();
        require(!overlay.showPreparedFrameForPresentation(generation, true) && !original &&
                    overlay.isHidden() && !overlay.windowHandle() && !overlay.internalWinId(),
                "a cancelled Show must not recreate a retired native surface");
        QCoreApplication::sendPostedEvents(&overlay);
        require(overlay.isHidden() && (overlay.internalWinId() != 0) == prewarm,
                "only an explicit prewarm may restore the hidden window");
    }
}

void cancelledRevealKeepsPooledWindowHidden() {
    class CancelOnShow final : public QObject {
      public:
        explicit CancelOnShow(QEvent::Type trigger) : m_trigger(trigger) {}

      protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == m_trigger) {
                watched->removeEventFilter(this);
                auto& overlay = *static_cast<ScreenshotOverlayWindow*>(watched);
                // A synchronous cancellation can finish cleanup and prewarm the
                // same window before the original show() returns.
                overlay.hideForCaptureEnd();
                overlay.resetScreenshotRendering();
                overlay.releasePresentationBuffers();
                overlay.restoreNativeSurface();
            }
            return false;
        }

      private:
        QEvent::Type m_trigger;
    };

    for (const auto trigger : {QEvent::ShowToParent, QEvent::Show}) {
        for (const auto mode : {ScreenshotOverlayShowMode::CapturedImage,
                                ScreenshotOverlayShowMode::CapturedImageFramePaced,
                                ScreenshotOverlayShowMode::WarmSurface}) {
            const bool warm = mode == ScreenshotOverlayShowMode::WarmSurface;
            if (warm && QGuiApplication::platformName() != QStringLiteral("windows"))
                continue;
            NoopOverlayEventSink sink;
            SnowCanvasRuntime runtime;
            ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
            overlay.setCaptureGeometry(QRect(32, 32, 160, 100));
            overlay.restoreNativeSurface();
            const auto id = overlay.internalWinId();
            overlay.prepareBackingStore();
            finishHiddenBackingStorePreparation(overlay);
            CancelOnShow cancellation(trigger);
            overlay.installEventFilter(&cancellation);
            if (warm) {
                overlay.warmPresentationSurface();
            } else {
                const bool paced = mode == ScreenshotOverlayShowMode::CapturedImageFramePaced;
                const auto generation = overlay.beginPresentation();
                require(!overlay.showPreparedFrameForPresentation(generation, paced),
                        "a cancelled reveal must not publish the retired presentation");
            }
            const auto checkHidden = [&] {
                require(id && overlay.internalWinId() == id && overlay.isHidden() &&
                            !overlay.windowHandle()->isVisible(),
                        "a cancelled show must leave both the widget and its pooled window hidden");
#ifdef Q_OS_WIN
                if (QGuiApplication::platformName() == QStringLiteral("windows"))
                    require(!IsWindowVisible(reinterpret_cast<HWND>(id)),
                            "restoring native redraw must not reveal a cancelled overlay");
#endif
            };
            checkHidden();
            QApplication::processEvents();
            checkHidden();
            require(overlay.updatesEnabled() && qFuzzyCompare(overlay.windowOpacity(), 1.0) &&
                        overlay.backingStore()->size() == QSize(0, 0),
                    "the cancelled show must leave the pool ready without a pending frame");

            BackingStorePreparationPaintProbe paints;
            overlay.canvas()->installEventFilter(&paints);
            overlay.showPreparedFrame(true);
            QApplication::processEvents();
            require(overlay.isVisible() && overlay.internalWinId() == id && paints.paints > 0,
                    "the next frame-paced reveal must still paint on the retained window");
        }
    }
}

void overlayReusesWindowWithFreshPixels() {
    NoopOverlayEventSink sink;
    SnowCanvasRuntime runtime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    const QRect geometry(32, 32, 160, 100);
    overlay.setCaptureGeometry(geometry);
    overlay.restoreNativeSurface();
    const auto id = overlay.internalWinId();
    auto* store = overlay.backingStore();
    require(id && store, "the pooled overlay must have a native window and backing store");
    overlay.canvas()->setViewportCamera(80, 50, 1.0);
    const auto present = [&](QColor color, bool deferFirstPaint, bool prepare) {
        overlay.restoreNativeSurface();
        if (prepare) {
            overlay.prepareBackingStore();
            finishHiddenBackingStorePreparation(overlay);
        }
        QImage frame(geometry.size() * overlay.devicePixelRatioF(), QImage::Format_ARGB32);
        frame.fill(color);
        overlay.setScreenshotImage(frame, QRectF(overlay.canvas()->rect()));
        overlay.setScreenshotMaskVisible(false);
        overlay.showPreparedFrame(deferFirstPaint);
        QApplication::processEvents();
        require(overlay.internalWinId() == id && overlay.backingStore() == store &&
                    store->size() == overlay.size(),
                "each reveal must repopulate the same backing store at full size");
        store->beginPaint(QRegion());
        const auto* image = dynamic_cast<const QImage*>(store->paintDevice());
        const bool fresh = image && image->size() == overlay.size() * overlay.devicePixelRatioF() &&
                           image->pixelColor(image->rect().center()) == color;
        store->endPaint();
        require(fresh, "the first repaint must contain the new capture at the current DPR");

        overlay.hideForCaptureEnd();
#ifdef Q_OS_WIN
        const bool native = QGuiApplication::platformName() == QStringLiteral("windows");
        const auto hwnd = reinterpret_cast<HWND>(id);
        const auto style = native ? GetWindowLongPtrW(hwnd, GWL_EXSTYLE) : 0;
#endif
        overlay.resetScreenshotRendering();
        overlay.releasePresentationBuffers();
        overlay.releasePresentationBuffers();
        const auto retiredGeneration = overlay.presentationGeneration();
        overlay.showPreparedFrame();
        overlay.show();
        require(overlay.isHidden() && overlay.presentationGeneration() == retiredGeneration &&
                    !overlay.isPresentationCurrent(retiredGeneration),
                "a show request cannot reactivate a retired overlay before pool restoration");
        overlay.prepareBackingStore();
        QApplication::processEvents();
        require(overlay.isHidden() && !overlay.updatesEnabled() &&
                    overlay.captureGeometry() == geometry && overlay.internalWinId() == id &&
                    overlay.backingStore() == store && store->size() == QSize(0, 0),
                "idle overlays must retain geometry and identity without reallocating pixels");
#ifdef Q_OS_WIN
        if (native) {
            require((style & WS_EX_LAYERED) && GetWindowLongPtrW(hwnd, GWL_EXSTYLE) == style &&
                        !IsWindowVisible(hwnd),
                    "discarding a frame must restore the hidden HWND's complete extended style");
        }
#endif
    };
    present(Qt::red, false, false);
    present(Qt::green, true, false);
    present(Qt::blue, false, true);
}

#ifdef Q_OS_WIN
void unsupportedOverlaySurfaceIsDestroyed() {
    NoopOverlayEventSink sink;
    SnowCanvasRuntime runtime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    overlay.restoreNativeSurface();
    overlay.prepareBackingStore();
    finishHiddenBackingStorePreparation(overlay);
    const auto hwnd = reinterpret_cast<HWND>(overlay.internalWinId());
    const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    require((style & WS_EX_LAYERED) &&
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_LAYERED) == style,
            "create a hidden window without the required layering");
    overlay.releasePresentationBuffers();
    require(!overlay.internalWinId() && !overlay.backingStore() && !IsWindow(hwnd),
            "a window that cannot discard its layered frame must be destroyed");
    overlay.restoreNativeSurface();
    require(overlay.internalWinId() && overlay.isHidden() && overlay.updatesEnabled(),
            "failed reuse must permit normal recreation");
}
#endif

void overlayBackingStorePreparationStaysHiddenAndBounded() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.resize(1024, 769);
    overlay.restoreNativeSurface();
    BackingStorePreparationPaintProbe probe;
    overlay.installEventFilter(&probe);
    overlay.canvas()->installEventFilter(&probe);
    const auto initialRevision = overlay.screenshotRendererForTesting()->contentRevision();

    overlay.prepareBackingStore();
    overlay.prepareBackingStore();
    require(overlay.isBackingStorePreparationPendingForTesting() &&
                overlay.backingStorePreparationCountersForTesting().allocationRequests == 0,
            "hidden preparation must queue once and yield before allocating pixels");
    QCoreApplication::sendPostedEvents(&overlay);
    const auto firstSlice = overlay.backingStorePreparationCountersForTesting();
    require(firstSlice.allocationRequests == 1 && firstSlice.pageTouchSlices == 1 &&
                firstSlice.maximumSliceBytes <= 1024 * 1024 &&
                overlay.isBackingStorePreparationPendingForTesting(),
            "a preparation dispatch must fault at most 1 MiB before yielding");
    finishHiddenBackingStorePreparation(overlay);
    const auto prepared = overlay.backingStorePreparationCountersForTesting();
    QBackingStore* store = overlay.backingStore();
    require(store != nullptr && store->size() == overlay.size(),
            "hidden preparation must allocate the complete native frame dimensions");
    store->beginPaint(QRegion());
    QPaintDevice* device = store->paintDevice();
    require(device != nullptr && device->devType() == QInternal::Image,
            "the screenshot overlay must use a raster backing store");
    const auto* pixels = static_cast<QImage*>(device);
    const quint64 expectedBytes = static_cast<quint64>(pixels->sizeInBytes());
    const bool matchesNativePixelSize =
        pixels->size() == overlay.size() * overlay.devicePixelRatioF();
    store->endPaint();
    require(matchesNativePixelSize,
            "hidden preparation must allocate physical pixels at the overlay's current DPR");
    require(overlay.hasValidFullPreparationSampleForTesting() && prepared.pageTouchSlices > 1 &&
                prepared.touchedBytes == expectedBytes && prepared.maximumSliceBytes <= 1024 * 1024,
            "hidden preparation must cover the final partial page and stay bounded per slice");
#ifdef Q_OS_MACOS
    const auto pageBytes = static_cast<quint64>(getpagesize());
    require(prepared.pageWrites ==
                (expectedBytes + pageBytes - 1) / pageBytes + prepared.pageTouchSlices,
            "each slice must touch one byte per system page and its last byte");
#endif
    require(!overlay.isVisible() && probe.shows == 0 && probe.paints == 0 &&
                overlay.screenshotRendererForTesting()->contentRevision() == initialRevision,
            "preparing pixels must neither show the overlay nor render screenshot content");

    overlay.prepareBackingStore();
    QCoreApplication::sendPostedEvents(&overlay);
    require(!overlay.isBackingStorePreparationPendingForTesting() &&
                overlay.backingStorePreparationCountersForTesting().touchedBytes ==
                    prepared.touchedBytes &&
                overlay.backingStorePreparationCountersForTesting().allocationRequests == 1,
            "completed preparation must be idempotent for an unchanged hidden surface");
}

void overlayBackingStorePreparationCancelsObsoleteWork() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.resize(1024, 768);
    overlay.restoreNativeSurface();
    const auto startPartialPreparation = [&]() {
        overlay.prepareBackingStore();
        QCoreApplication::sendPostedEvents(&overlay);
        require(overlay.isBackingStorePreparationPendingForTesting(),
                "the cancellation fixture must retain queued preparation work");
    };
    const auto verifyCanceled = [&]() {
        const auto before = overlay.backingStorePreparationCountersForTesting();
        require(!overlay.isBackingStorePreparationPendingForTesting(),
                "surface retirement must synchronously cancel preparation");
        QCoreApplication::sendPostedEvents(&overlay);
        const auto after = overlay.backingStorePreparationCountersForTesting();
        require(before.touchedBytes == after.touchedBytes &&
                    before.allocationRequests == after.allocationRequests,
                "obsolete queued events must not acquire or touch a backing store");
    };

    overlay.prepareBackingStore();
    overlay.cancelBackingStorePreparation();
    verifyCanceled();
    require(overlay.backingStorePreparationCountersForTesting().allocationRequests == 0,
            "cancellation before dispatch must avoid speculative allocation");

    overlay.prepareBackingStore();
    QTimer::singleShot(0, &overlay, [&overlay]() {
        QImage readyImage(16, 16, QImage::Format_ARGB32_Premultiplied);
        readyImage.fill(Qt::blue);
        overlay.setScreenshotImage(readyImage, readyImage.rect());
    });
    QCoreApplication::sendPostedEvents(&overlay);
    require(!overlay.isBackingStorePreparationPendingForTesting() &&
                overlay.backingStorePreparationCountersForTesting().allocationRequests == 0,
            "a ready capture result must outrank queued speculative pixel allocation");
    overlay.resetScreenshotRendering();

    startPartialPreparation();
    overlay.hide();
    verifyCanceled();
    startPartialPreparation();
    static_cast<void>(overlay.beginPresentation());
    verifyCanceled();
    startPartialPreparation();
    overlay.resize(1025, 768);
    // A hidden QWidget defers its Resize event until show; the slice must also
    // check the current dimensions rather than relying exclusively on events.
    QCoreApplication::sendPostedEvents(&overlay);
    verifyCanceled();

    for (const auto type : {QEvent::DevicePixelRatioChange, QEvent::ScreenChangeInternal}) {
        overlay.resetBackingStorePreparationCountersForTesting();
        startPartialPreparation();
        QEvent changed(type);
        QApplication::sendEvent(&overlay, &changed);
        verifyCanceled();
        const auto canceled = overlay.backingStorePreparationCountersForTesting();
        require(canceled.pageTouchSlices == 1 && canceled.canceledPreparations == 1 &&
                    overlay.backingStore() && overlay.backingStore()->size() == overlay.size() &&
                    !overlay.hasValidFullPreparationSampleForTesting(),
                "a full-sized store canceled after one slice must not count as fully prepared");
    }
    startPartialPreparation();
    QImage screenshot(1025, 768, QImage::Format_ARGB32_Premultiplied);
    screenshot.fill(Qt::blue);
    overlay.setScreenshotImage(screenshot, screenshot.rect());
    verifyCanceled();
    startPartialPreparation();
    overlay.setScreenshotImageSource(ScreenshotImageSource{});
    verifyCanceled();

    startPartialPreparation();
    const auto beforeRelease = overlay.backingStorePreparationCountersForTesting();
    const auto id = overlay.internalWinId();
    overlay.releasePresentationBuffers();
    require(overlay.internalWinId() == id && overlay.backingStore() &&
                overlay.backingStore()->size() == QSize(0, 0),
            "canceling partial preparation must release pixels and keep the native window");
    verifyCanceled();
    overlay.restoreNativeSurface();
    overlay.prepareBackingStore();
    finishHiddenBackingStorePreparation(overlay);
    require(overlay.backingStorePreparationCountersForTesting().allocationRequests ==
                beforeRelease.allocationRequests + 1,
            "restored native surfaces must receive fresh backing-store preparation");
    require(!overlay.hasValidFullPreparationSampleForTesting(),
            "a successful retry must not erase cancellations in the same sample");

    SnowCanvasRuntime destroyedRuntime;
    auto destroyed = std::make_unique<ScreenshotOverlayWindow>(
        eventSink, new SnowCanvasWidget(destroyedRuntime));
    destroyed->resize(1024, 768);
    destroyed->restoreNativeSurface();
    destroyed->prepareBackingStore();
    destroyed.reset();
    QCoreApplication::sendPostedEvents();
}

void overlayBackingStorePreparationModesUseTheSameSurface() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.resize(320, 240);
    overlay.restoreNativeSurface();
    overlay.setBackingStorePreparationModeForTesting(
        ScreenshotBackingStorePreparationMode::Disabled);
    overlay.prepareBackingStore();
    QCoreApplication::sendPostedEvents(&overlay);
    require(!overlay.isBackingStorePreparationPendingForTesting() &&
                overlay.backingStorePreparationCountersForTesting().allocationRequests == 0,
            "disabled preparation must perform no speculative surface work");
    overlay.setBackingStorePreparationModeForTesting(
        ScreenshotBackingStorePreparationMode::AllocationOnly);
    overlay.prepareBackingStore();
    finishHiddenBackingStorePreparation(overlay);
    const auto allocationOnly = overlay.backingStorePreparationCountersForTesting();
    require(!overlay.hasValidFullPreparationSampleForTesting() &&
                allocationOnly.allocationRequests == 1 &&
                allocationOnly.completedPreparations == 1 && allocationOnly.pageTouchSlices == 0 &&
                allocationOnly.touchedBytes == 0 &&
                overlay.backingStore()->size() == overlay.size() && !overlay.isVisible(),
            "allocation-only comparison must prepare native storage without page writes");
}

void clearingDisplaysReleasesRestoredHistoryImages() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    ScreenshotOverlayPool pool(eventSink, canvasRuntime, shortcutManager, {});
    ScreenshotDisplaySession displaySession;
    int releasedImages = 0;

    for (int capture = 0; capture < 2; ++capture) {
        auto* pixels = new uchar[128 * 128 * 4]{};
        auto* cleanupInfo = new std::pair<int*, uchar*>(&releasedImages, pixels);
        QImage image(
            pixels, 128, 128, 128 * 4, QImage::Format_RGBA8888,
            [](void* info) {
                const auto* state = static_cast<std::pair<int*, uchar*>*>(info);
                ++*state->first;
                delete[] state->second;
                delete state;
            },
            cleanupInfo);
        require(!image.isNull(), "history image fixture must own its pixels");
        CapturedDisplayModel source;
        source.canvasUsesPoints = true;
        source.active = true;
        source.image = std::move(image);
        QVector<CapturedDisplayModel> sources;
        sources.push_back(std::move(source));
        displaySession.setImageSources(std::move(sources));
        require(displaySession.hasImageSources() && releasedImages == capture,
                "restored history image must remain owned during capture");

        pool.clearDisplays(displaySession);
        require(!displaySession.hasImageSources() && releasedImages == capture + 1,
                "capture cleanup must release every restored history image");
    }
}

void sessionTeardownClearsThreadCachesWithoutOverlays() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    ScreenshotOverlayPool pool(eventSink, canvasRuntime, shortcutManager, {});
    ScreenshotDisplaySession displaySession;
    QImage content(120, 100, QImage::Format_ARGB32_Premultiplied);
    content.fill(Qt::white);
    ScreenshotResultStyle style;
    style.region = QRegion(content.rect()).subtracted(QRect(20, 20, 30, 30));
    style.cornerRadius = 5;
    style.shadowWidth = 8;
    for (const bool destroy : {false, true}) {
        require(!ScreenshotResultCompositor::compose(content, style).isNull(), "cache fixture");
        require(ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread()
                        .regionCacheRetainedBytes > 0,
                "session must have cached export data before teardown");
        if (destroy)
            pool.destroyDisplayPool(displaySession);
        else
            pool.clearDisplays(displaySession);
        const auto cleared = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
        require(cleared.regionCacheRetainedBytes == 0 && cleared.regionPathCacheElements == 0 &&
                    cleared.retainedBytes == 0,
                "session teardown must clear thread caches even without an overlay to reset");
    }
}

void canvasCursorLayersKeepToolCursorAfterScreenshotSelection() {
    SnowCanvasRuntime toolCanvasRuntime;
    SnowCanvasWidget toolCanvas{toolCanvasRuntime};
    require(toolCanvas.setCanvasTool(SnowCanvasTool::Shape),
            "the shape cursor test should activate the shape tool");
    require(toolCanvas.cursor().shape() == Qt::CrossCursor,
            "the shape tool should publish a crosshair cursor immediately");

    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    CapturedDisplayModel display;
    display.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    ScreenshotOverlayCanvasPresenter presenter({});

    canvas->setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::IBeamCursor));
    require(canvas->cursor().shape() == Qt::IBeamCursor,
            "the canvas tool cursor should be applied to the widget");

    presenter.updateOverlayCursors(displays, true, false);
    require(canvas->cursor() ==
                snow_shot::presentation::crosshairCursor(canvas->devicePixelRatioF()),
            "the screenshot selection cursor should override the canvas tool cursor");

    canvas->setCursorForLayer(SnowCanvasCursorLayer::CanvasTool, QCursor(Qt::ArrowCursor));
    require(canvas->cursor() ==
                snow_shot::presentation::crosshairCursor(canvas->devicePixelRatioF()),
            "canvas tool updates must not contend with an active screenshot cursor");

    presenter.updateOverlayCursors(displays, false, false);
    require(canvas->cursor().shape() == Qt::ArrowCursor,
            "clearing the screenshot cursor should reveal the latest canvas tool cursor");
}

void overlaySelectionCursorUpdatesAreIdempotentWhileSelecting() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);
    SnowCanvasRuntime inactiveCanvasRuntime;
    auto* inactiveCanvas = new SnowCanvasWidget(inactiveCanvasRuntime);
    ScreenshotOverlayWindow inactiveOverlay(eventSink, inactiveCanvas);

    CapturedDisplayModel display;
    display.active = true;
    CapturedDisplayModel inactiveDisplay;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);
    displays.appendDisplay(inactiveDisplay, &inactiveOverlay);
    ScreenshotOverlayCanvasPresenter presenter({});

    presenter.updateOverlayCursors(displays, true, false);
    require(canvas->cursor() ==
                snow_shot::presentation::crosshairCursor(canvas->devicePixelRatioF()),
            "the selection crosshair should be applied when selecting begins");
    require(inactiveCanvas->cursor().shape() == Qt::ArrowCursor,
            "inactive displays must not receive the selection crosshair");

    CursorChangeCounter activeChanges(canvas);
    CursorChangeCounter inactiveChanges(inactiveCanvas);
    // Smart selection streams overlay-state updates at hit-test and selection
    // transition animation cadence while the pointer moves.
    for (int update = 0; update < 4; ++update) {
        presenter.updateOverlayCursors(displays, true, false);
    }
    require(activeChanges.count == 0,
            "selection cursor updates must not re-apply an unchanged cursor: every widget "
            "cursor transition flashes the native cursor sprite on Windows");
    require(inactiveChanges.count == 0,
            "overlays without a selection cursor must not receive cursor transitions while "
            "selecting");
    require(canvas->cursor() ==
                snow_shot::presentation::crosshairCursor(canvas->devicePixelRatioF()),
            "the selection crosshair must survive streamed selection updates");

    presenter.updateOverlayCursors(displays, false, false);
    require(activeChanges.count == 1 && canvas->cursor().shape() == Qt::ArrowCursor,
            "leaving the selection stage should transition the cursor exactly once");
}

void initialNativeSelectionCursorBelongsToThePointerOverlay() {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != QStringLiteral("windows"))
        return;

    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime ownerRuntime;
    ScreenshotOverlayWindow owner(eventSink, new SnowCanvasWidget(ownerRuntime));
    SnowCanvasRuntime otherRuntime;
    ScreenshotOverlayWindow other(eventSink, new SnowCanvasWidget(otherRuntime));
    const QPoint pointer = QCursor::pos();
    owner.setScreen(QGuiApplication::screenAt(pointer));
    owner.setCaptureGeometry(QRect(pointer - QPoint(50, 50), QSize(100, 100)));
    other.setCaptureGeometry(QRect(pointer + QPoint(200, 200), QSize(100, 100)));

    const HCURSOR previous = GetCursor();
    const HCURSOR marker = LoadCursorW(nullptr, IDC_WAIT);
    SetCursor(marker);
    other.commitInitialSelectionCursor();
    const bool untouched = GetCursor() == marker;
    owner.commitInitialSelectionCursor();
    const HCURSOR crosshair = GetCursor();
    ICONINFO info{};
    const bool inspected = crosshair != marker && GetIconInfo(crosshair, &info);
    BITMAP bitmap{};
    const bool sized = inspected && GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap);
    other.commitInitialSelectionCursor();
    const bool preserved = GetCursor() == crosshair;
    SetCursor(previous);
    if (info.hbmColor)
        DeleteObject(info.hbmColor);
    if (info.hbmMask)
        DeleteObject(info.hbmMask);

    const int size = 2 * qRound(16 * owner.canvas()->devicePixelRatioF());
    require(untouched && preserved,
            "another overlay's reveal or delayed focus must never replace the native cursor");
    require(sized && bitmap.bmWidth == size && bitmap.bmHeight == size,
            "the pointer overlay must install its crosshair at the correct display scale");
#endif
}

void overlayPresenterRespectsSelectionHandleVisibility() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime canvasRuntime;
    auto* canvas = new SnowCanvasWidget(canvasRuntime);
    ScreenshotOverlayWindow overlay(eventSink, canvas);

    CapturedDisplayModel display;
    display.canvasRect = QRect(0, 0, 100, 100);
    display.active = true;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display, &overlay);

    ScreenshotOverlayCanvasPresenter presenter({});
    const QRectF selection(10.0, 10.0, 60.0, 40.0);
    ScreenshotSelectionVisualState state;
    state.bounds = selection;
    state.present = true;
    state.handlesVisible = false;
    presenter.updateOverlayState(displays, state, false, false, false);
    require(overlay.hasScreenshotSelection() && !overlay.screenshotSelectionHandlesVisible() &&
                overlay.screenshotSelectionBorderVisible(),
            "hidden selection control points must retain the recognition selection border");

    state.handlesVisible = true;
    presenter.updateOverlayState(displays, state, false, false, false);
    require(overlay.screenshotSelectionHandlesVisible(),
            "the overlay presenter must restore explicitly visible selection control points");
}

void resettingDisplaySessionEditingStateResetsEveryCanvas() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime activeCanvasRuntime;
    auto* activeCanvas = new SnowCanvasWidget(activeCanvasRuntime);
    SnowCanvasRuntime reusableCanvasRuntime;
    auto* reusableCanvas = new SnowCanvasWidget(reusableCanvasRuntime);
    ScreenshotOverlayWindow activeOverlay(eventSink, activeCanvas);
    ScreenshotOverlayWindow reusableOverlay(eventSink, reusableCanvas);

    require(activeCanvas->setCanvasTool(SnowCanvasTool::Shape) &&
                reusableCanvas->setCanvasTool(SnowCanvasTool::Text),
            "the editing reset test should activate drawing tools");

    CapturedDisplayModel activeDisplay;
    activeDisplay.active = true;
    CapturedDisplayModel reusableDisplay;
    reusableDisplay.active = false;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(activeDisplay, &activeOverlay);
    displays.appendDisplay(reusableDisplay, &reusableOverlay);

    ScreenshotOverlayCanvasPresenter presenter({});
    require(presenter.resetEditingState(displays, /*preserveTool=*/false),
            "resetting display editing state should succeed");
    require(activeCanvas->canvasTool() == SnowCanvasTool::Select &&
                reusableCanvas->canvasTool() == SnowCanvasTool::Select,
            "resetting display editing state must include active and reusable canvases");
}
void overlayRightQuickSelection() {
    using namespace snow_shot::presentation;
    ScreenshotCaptureState capture;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotGeometryMapper geometry;
    ScreenshotDisplaySession displays;
    interaction.enterOverlayVisible(true);
    selection.setSelectionRect(QRectF(0, 0, 400, 300));
    interaction.confirmSelection();
    int fallbacks = 0;
    int cancellations = 0;
    int toolActivations = 0;
    bool enterSelectionOnFallback = false;
    QPoint lastFallbackPoint;
    SnowCanvasWidget* activeCanvas = nullptr;
    ScreenshotOverlayInputActions actions;
    actions.returnToIntelligentSelection = [&](const QPoint& point) {
        ++fallbacks;
        lastFallbackPoint = point;
        if (enterSelectionOnFallback) {
            selection.clearSelection();
            interaction.returnToSelectionMode(true);
        }
        return true;
    };
    actions.activateTool = [&](ScreenshotActiveTool tool, ScreenshotToolActivationReason reason) {
        require(reason == ScreenshotToolActivationReason::Reselection,
                "outside right clicks must request reselection tool activation");
        ++toolActivations;
        if (tool == ScreenshotActiveTool::Move) {
            interaction.setMoveTool(selection.hasPixelSelection(), false);
            activeCanvas->setInteractionEnabled(false);
        } else {
            interaction.setCanvasTool(tool);
        }
        return true;
    };
    actions.cancelCapture = [&] { ++cancellations; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    class Sink final : public NoopOverlayEventSink {
      public:
        explicit Sink(ScreenshotOverlayInputHandler& handler) : m_handler(handler) {
            rightClick = [&](ScreenshotOverlayWindow* window, const QPointF& point) {
                return m_handler.handleRightClick(window, point);
            };
        }
        bool backTakesPriority(ScreenshotOverlayWindow* window,
                               const QPointF& point) const override {
            return m_handler.backTakesPriority(window, point);
        }

      private:
        ScreenshotOverlayInputHandler& m_handler;
    } sink(handler);
    SnowCanvasRuntime runtime;
    require(runtime.setQuickSelectionDisabledTools({SnowCanvasTool::FreeDraw}),
            "disable left stroke selection in overlay");
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    overlay.resize(400, 300);
    QImage image(400, 300, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    overlay.setScreenshotImage(image, QRectF(image.rect()));
    overlay.show();
    QApplication::processEvents();
    auto* canvas = overlay.canvas();
    activeCanvas = canvas;
    canvas->setInteractionEnabled(true);
    canvas_quick_selection_test::drawStroke(*canvas);
    const auto before = runtime.documentCheckpoint();
    for (const bool confirm : {false, true}) {
        using canvas_quick_selection_test::mouse;
        mouse(*canvas, QEvent::MouseButtonPress, {120, 100}, Qt::RightButton, Qt::RightButton);
        if (confirm)
            overlay.confirmPendingCanvasDrag();
        mouse(*canvas, QEvent::MouseMove, {120, 101}, Qt::NoButton, Qt::RightButton);
        mouse(*canvas, QEvent::MouseButtonRelease, {120, 101}, Qt::RightButton, Qt::NoButton);
        require((runtime.documentCheckpoint() != before) == confirm,
                "only a confirmed one-pixel movement edits the overlay annotation");
    }
    require(canvas->undo() && runtime.documentCheckpoint() == before,
            "the confirmed overlay drag creates a single undoable edit");
    canvas_quick_selection_test::selectAndDragStroke(*canvas);
    require(fallbacks == 0, "eligible right hit precedes screenshot selection fallback");
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {25, 40}, Qt::RightButton,
                                       Qt::RightButton);
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonRelease, {25, 40},
                                       Qt::RightButton, Qt::NoButton);
    require(fallbacks == 1, "miss retains screenshot selection fallback");
    handler.armCanvasColorSampling();
    require(handler.handleRightClick(&overlay, {120, 135}) ==
                ScreenshotOverlayRightClickResult::Handled,
            "color sampling cancellation keeps priority over element selection");

    CapturedDisplayModel display;
    display.active = true;
    display.logicalRect = QRect(-400, 150, 400, 300);
    display.canvasRect = QRect(-800, 300, 800, 600);
    display.physicalRect = QRect(-1600, 600, 800, 600);
    display.logicalToPhysicalScale = 2.0;
    displays.appendDisplay(display, &overlay);
    selection.setSelectionRect(QRectF(-600, 420, 280, 280));
    interaction.setCanvasTool(ScreenshotActiveTool::Brush);
    enterSelectionOnFallback = true;

    require(canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {120, 135},
                                               Qt::RightButton, Qt::RightButton),
            "an annotation inside the capture remains available for right quick selection");
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonRelease, {120, 135},
                                       Qt::RightButton, Qt::NoButton);
    require(fallbacks == 1 && toolActivations == 0 &&
                interaction.activeTool() == ScreenshotActiveTool::Brush &&
                canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::SelectedFreeDraw,
            "inside annotation selection preserves the annotation tool and capture region");

    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {130, 80},
                                       Qt::RightButton, Qt::RightButton);
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonRelease, {130, 80},
                                       Qt::RightButton, Qt::NoButton);
    require(fallbacks == 1 && toolActivations == 0 &&
                interaction.activeTool() == ScreenshotActiveTool::Brush,
            "empty space inside the capture must not reselect while an annotation tool is active");
    for (const QPointF point : {QPointF(100, 60), QPointF(240, 200)}) {
        require(handler.handleRightClick(&overlay, point) ==
                        ScreenshotOverlayRightClickResult::Ignored &&
                    fallbacks == 1 && toolActivations == 0,
                "mapped capture boundaries count as inside for annotation-tool right clicks");
    }

    require(canvas->resetEditingState() && canvas->setCanvasTool(SnowCanvasTool::FreeDraw),
            "clear annotation selection before beginning the pointer ownership fixture");
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {280, 220},
                                       Qt::LeftButton, Qt::LeftButton);
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseMove, {300, 220}, Qt::NoButton,
                                       Qt::LeftButton);
    require(QWidget::mouseGrabber() == canvas,
            "the active drawing gesture must own the canvas mouse grab");
    require(handler.handleRightClick(&overlay, {300, 220}) ==
                    ScreenshotOverlayRightClickResult::Ignored &&
                QWidget::mouseGrabber() == canvas && fallbacks == 1 && toolActivations == 0 &&
                interaction.activeTool() == ScreenshotActiveTool::Brush,
            "an outside right-click must preserve an active drawing gesture and its tool");
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonRelease, {320, 220},
                                       Qt::LeftButton, Qt::NoButton);
    require(QWidget::mouseGrabber() != canvas,
            "releasing the drawing button must release canvas pointer ownership");

    require(canvas->hasQuickSelectionTargetAt({80, 135}, Qt::RightButton),
            "the outside capture fixture must overlap an existing annotation");
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {80, 135},
                                       Qt::RightButton, Qt::RightButton);
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonRelease, {80, 135},
                                       Qt::RightButton, Qt::NoButton);
    require(fallbacks == 2 && toolActivations == 1 && interaction.intelligentSelecting() &&
                interaction.moveToolActive() && lastFallbackPoint == QPoint(-1440, 870),
            "an outside annotation hit reselects using the mapped physical pointer position");

    sink.cancel = [&] {
        handler.completeRightClickCancellation();
        overlay.hide();
    };
    canvas_quick_selection_test::mouse(*canvas, QEvent::MouseButtonPress, {25, 40}, Qt::RightButton,
                                       Qt::RightButton);
    QApplication::processEvents();
    require(cancellations == 0 && overlay.isVisible(),
            "right press during reselection must leave the screenshot open until release");
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(25, 40),
                        overlay.mapToGlobal(QPointF(25, 40)), Qt::RightButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(&overlay, &release);
    require(cancellations == 0 && overlay.isVisible(),
            "reselection cancellation must wait until release dispatch finishes");
    QApplication::processEvents();
    require(cancellations == 1 && !overlay.isVisible(),
            "a second right-click cancels the reselecting screenshot after release");
}

void overlayMagnifierWheelPreservesCreationStyle() {
    ScreenshotCaptureState capture;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotGeometryMapper geometry;
    ScreenshotDisplaySession displays;
    interaction.enterOverlayVisible(true);
    selection.setSelectionRect(QRectF(0, 0, 400, 300));
    interaction.confirmSelection();
    int opacitySteps = 0;
    ScreenshotOverlayInputActions actions;
    actions.stepSelectionOpacity = [&](int) {
        ++opacitySteps;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    NoopOverlayEventSink sink;
    sink.consumeWheel = true;
    SnowCanvasRuntime runtime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    overlay.resize(400, 300);
    QImage image(400, 300, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    overlay.setScreenshotImage(image, QRectF(image.rect()));
    overlay.show();
    QApplication::processEvents();
    auto* canvas = overlay.canvas();
    canvas->setInteractionEnabled(true);
    require(canvas->setViewportCamera(200, 150, 1) &&
                canvas->setCanvasTool(SnowCanvasTool::Magnifier),
            "activate the screenshot magnifier wheel fixture");
    interaction.setCanvasTool(ScreenshotActiveTool::Magnifier);
    bool creationDefaults = false;
    int committedEdits = 0;
    QObject::connect(canvas, &SnowCanvasWidget::styleEditCommitted, &overlay,
                     [&](const SnowCanvasStyleEdit& edit) {
                         const auto* patch = std::get_if<SnowCanvasMagnifierEdit>(&edit);
                         require(patch != nullptr &&
                                     patch->properties == SnowCanvasMagnifierStylePropertyFactor,
                                 "overlay wheels must commit only the magnifier factor");
                         creationDefaults = patch->target == SnowCanvasStyleEditTarget::Creation;
                         ++committedEdits;
                     });
    sink.wheelReceived = [&](const QWheelEvent& event) {
        require(handler.handleWheel(&overlay, event),
                "the magnifier handler must consume overlay wheel gestures");
    };
    const auto wheel = [&](int pixelDelta, int angleDelta) {
        QWheelEvent event(QPointF(30, 30), canvas->mapToGlobal(QPoint(30, 30)),
                          QPoint(0, pixelDelta), QPoint(0, angleDelta), Qt::NoButton,
                          Qt::NoModifier, Qt::ScrollUpdate, false);
        const int previousCalls = sink.wheelCalls;
        QApplication::sendEvent(canvas, &event);
        require(sink.wheelCalls == previousCalls + 1 && event.isAccepted(),
                "canvas wheel events must pass through the overlay event filter exactly once");
    };
    const auto factorIs = [&](double expected) {
        return std::abs(canvas->canvasStyleToolbarState().magnifierStyle.factor - expected) < 1e-10;
    };
    for (int index = 0; index < 9; ++index)
        wheel(10, 120);
    require(factorIs(2.0) && committedEdits == 0 && !runtime.canUndo(),
            "partial pixel gestures must prefer pixel deltas and leave preferences untouched");
    wheel(10, 120);
    require(factorIs(2.1) && committedEdits == 1 && creationDefaults && !runtime.canUndo(),
            "ten precise pixel events must produce one creation-default factor step");
    for (int index = 0; index < 5; ++index)
        wheel(0, 20);
    require(factorIs(2.1) && committedEdits == 1,
            "partial angle gestures must not publish incomplete factor edits");
    wheel(0, 20);
    require(factorIs(2.2) && committedEdits == 2 && creationDefaults,
            "six small angle events must produce one creation-default factor step");
    wheel(250, 0);
    require(factorIs(2.4) && committedEdits == 3,
            "large pixel gestures must apply every completed factor step in one edit");
    wheel(40, 0);
    require(factorIs(2.4) && committedEdits == 3,
            "pixel gesture remainders must remain pending without publishing edits");
    wheel(10, 0);
    require(factorIs(2.5) && committedEdits == 4,
            "subsequent pixel input must complete the retained gesture remainder");
    wheel(0, 300);
    require(factorIs(2.7) && committedEdits == 5,
            "large angle gestures must apply every completed factor step in one edit");
    wheel(0, 60);
    require(factorIs(2.8) && committedEdits == 6,
            "subsequent angle input must complete the retained gesture remainder");
    wheel(30, 0);
    const auto drag = [&](const QPointF& start, const QPointF& end) {
        for (const auto& [type, point, button, buttons] :
             {std::tuple{QEvent::MouseButtonPress, start, Qt::LeftButton,
                         Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseMove, end, Qt::NoButton, Qt::MouseButtons(Qt::LeftButton)},
              std::tuple{QEvent::MouseButtonRelease, end, Qt::LeftButton,
                         Qt::MouseButtons(Qt::NoButton)}}) {
            QMouseEvent event(type, point, point, point, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(canvas, &event);
        }
    };
    drag({20, 20}, {140, 100});
    drag({80, 60}, {80, 60});
    require(canvas->canvasStyleToolbarState().source ==
                SnowCanvasStyleToolbarSource::SelectedMagnifier,
            "source-region selection must expose the magnifier style");
    const auto magnifier = [&] {
        const auto elementSlots = QJsonDocument::fromJson(runtime.serializeDocumentSession())
                                      .object()
                                      .value(QStringLiteral("document"))
                                      .toObject()
                                      .value(QStringLiteral("slots"))
                                      .toArray();
        for (const auto& slot : elementSlots) {
            const auto data = slot.toObject().value(QStringLiteral("data")).toObject();
            if (data.contains(QStringLiteral("Magnifier")))
                return data.value(QStringLiteral("Magnifier")).toObject();
        }
        require(false, "the overlay wheel fixture must retain its magnifier annotation");
        return QJsonObject();
    };
    const auto original = magnifier();
    wheel(70, 0);
    require(factorIs(2.8) && committedEdits == 6 && magnifier() == original,
            "selecting a magnifier must discard the creation-default gesture remainder");
    wheel(30, 0);
    require(factorIs(2.9) && committedEdits == 7 && !creationDefaults,
            "a selected overlay magnifier wheel must edit the element after a complete step");
    const auto edited = magnifier();
    require(edited != original && canvas->undo() && magnifier() == original,
            "a completed selected factor gesture must remain one undoable history entry");
    require(canvas->redo() && magnifier() == edited,
            "redo must restore the selected magnifier factor gesture");
    require(canvas->setCanvasTool(SnowCanvasTool::Select),
            "select magnifiers through the screenshot selection tool");
    interaction.setCanvasTool(ScreenshotActiveTool::Select);
    drag({80, 60}, {80, 60});
    require(canvas->canvasStyleToolbarState().source ==
                    SnowCanvasStyleToolbarSource::SelectedMagnifier &&
                magnifier() == edited,
            "selecting the magnifier body must preserve its geometry and provide a wheel target");
    wheel(90, 120);
    require(factorIs(2.9) && committedEdits == 7 && opacitySteps == 0 && magnifier() == edited,
            "Select-tool pixel gestures must wait for a factor step without changing opacity");
    wheel(10, 120);
    require(factorIs(3.0) && committedEdits == 8 && !creationDefaults && opacitySteps == 0 &&
                magnifier().value(QStringLiteral("opacity")) ==
                    edited.value(QStringLiteral("opacity")),
            "Select-tool overlay wheels must edit the selected factor and preserve opacity");
    wheel(30, 0);
    const auto beforeModifiedWheel = magnifier();
    const auto camera = canvas->canvasToViewTransform();
    for (const auto modifiers : {Qt::ControlModifier, Qt::AltModifier, Qt::MetaModifier}) {
        QWheelEvent event(QPointF(30, 30), canvas->mapToGlobal(QPoint(30, 30)), QPoint(0, 100),
                          QPoint(0, 120), Qt::NoButton, modifiers, Qt::ScrollUpdate, false);
        require(!handler.handleWheel(&overlay, event) && magnifier() == beforeModifiedWheel &&
                    committedEdits == 8 && opacitySteps == 0 &&
                    canvas->canvasToViewTransform() == camera,
                "modified selected-magnifier wheels must leave factors, opacity and camera alone");
    }
    wheel(70, 0);
    require(factorIs(3.0) && committedEdits == 8,
            "modified overlay wheels must discard the incomplete selected factor gesture");
    wheel(30, 0);
    require(factorIs(3.1) && committedEdits == 9 && !creationDefaults && opacitySteps == 0,
            "selected overlay factor adjustment must resume after modified input");
    require(canvas->resetEditingState() && canvas->setCanvasTool(SnowCanvasTool::Magnifier) &&
                factorIs(3.1),
            "selected overlay wheel edits must update the future magnifier factor");
}

void overlayBracketWheel() {
    ScreenshotCaptureState capture;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotGeometryMapper geometry;
    ScreenshotDisplaySession displays;
    interaction.enterOverlayVisible(true);
    selection.setSelectionRect(QRectF(0, 0, 400, 300));
    interaction.confirmSelection();
    interaction.setCanvasTool(ScreenshotActiveTool::Bracket);
    QList<int> widthSteps;
    ScreenshotOverlayInputActions actions;
    actions.stepStrokeWidth = [&](int direction) {
        widthSteps.append(direction);
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    const auto wheel = [&](QPoint pixels, QPoint angle) {
        QWheelEvent event({200, 150}, {200, 150}, pixels, angle, Qt::NoButton, Qt::NoModifier,
                          Qt::ScrollUpdate, false);
        return handler.handleWheel(nullptr, event);
    };
    require(wheel({}, {0, 120}) && widthSteps == QList<int>{1},
            "screenshot overlay routes bracket wheel to stroke width");
    require(wheel({0, -1}, {0, 120}) && widthSteps == QList<int>{1, -1},
            "screenshot bracket wheel uses the precise delta direction");
    require(!wheel({}, {}) && widthSteps.size() == 2,
            "zero bracket wheel input does not dispatch a style change");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(wheel({}, {0, 120}) && widthSteps == QList<int>{1, -1, 1},
            "shared stroke-width routing preserves existing drawing tools");
    interaction.setCanvasTool(ScreenshotActiveTool::Text);
    require(!wheel({}, {0, 120}) && widthSteps.size() == 3,
            "font wheels remain owned by the canvas text handler");
}

void overlayAngleWheel() {
    ScreenshotCaptureState capture;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotGeometryMapper geometry;
    ScreenshotDisplaySession displays;
    interaction.enterOverlayVisible(true);
    selection.setSelectionRect(QRectF(0, 0, 400, 300));
    interaction.confirmSelection();
    int widthSteps = 0;
    int opacitySteps = 0;
    ScreenshotOverlayInputActions actions;
    actions.stepStrokeWidth = [&](int) {
        ++widthSteps;
        return true;
    };
    actions.stepSelectionOpacity = [&](int) {
        ++opacitySteps;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    class AngleOverlayEventSink final : public NoopOverlayEventSink {
      public:
        explicit AngleOverlayEventSink(ScreenshotOverlayInputHandler& input) : handler(input) {}
        bool handleOverlayWheel(ScreenshotOverlayWindow* window,
                                const QWheelEvent& event) override {
            return handler.handleWheel(window, event);
        }

      private:
        ScreenshotOverlayInputHandler& handler;
    } sink(handler);
    SnowCanvasRuntime runtime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(runtime));
    overlay.resize(400, 300);
    QImage image(400, 300, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    overlay.setScreenshotImage(image, QRectF(image.rect()));
    overlay.show();
    QApplication::processEvents();
    auto* canvas = overlay.canvas();
    canvas->setInteractionEnabled(true);
    QObject::connect(canvas, &SnowCanvasWidget::activeToolChanged, &overlay, [&]() {
        interaction.setCanvasTool(canvas->canvasTool() == SnowCanvasTool::Angle
                                      ? ScreenshotActiveTool::Angle
                                      : ScreenshotActiveTool::Select);
    });
    angle_wheel_host_test_support::exercise(*canvas,
                                            [&]() { return runtime.serializeDocumentSession(); });
    require(widthSteps == 0 && opacitySteps == 0,
            "screenshot angle wheel takes precedence over stroke width and selection opacity");
}

void overlayRightClickClosesOnRelease(bool native = false) {
    using namespace snow_shot::presentation;
    NoopOverlayEventSink sink;
    sink.rightClickResult = ScreenshotOverlayRightClickResult::CancelCapture;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(sink, new SnowCanvasWidget(overlayRuntime));
    overlay.resize(500, 350);
    overlay.move(150, 150);
    QImage background(500, 350, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    overlay.setScreenshotImage(background, QRectF(background.rect()));
    require(overlay.canvas()->setViewportCamera(250.0, 175.0, 1.0),
            "initialize screenshot camera for native hit testing");
    sink.cancel = [&] { overlay.hide(); };
    overlay.show();
    QApplication::processEvents();
#ifdef Q_OS_WIN
    if (native) {
        close_release_native_test::Receiver receiver;
        receiver.verify(overlay, Qt::RightButton);
        overlay.show();
        WindowShortcutManager manager;
        manager.addScopeWindow(&overlay);
        WindowShortcutManager::Binding cancel;
        cancel.id = QStringLiteral("overlay.cancel.native-test");
        cancel.shortcuts = {
            snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::NoModifier, Qt::Key_Escape))};
        cancel.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
        cancel.activate = [&](const auto&) {
            overlay.hide();
            return true;
        };
        require(manager.addBinding(&overlay, cancel) != 0, "register overlay native Escape");
        receiver.verify(overlay);
        return;
    }
#else
    Q_UNUSED(native)
#endif
    auto* canvas = overlay.canvas();
    const QPointF start(1, 50);
    const auto press = [&] {
        QMouseEvent event(QEvent::MouseButtonPress, start, canvas->mapToGlobal(start),
                          Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
        QApplication::processEvents();
        require(overlay.isVisible(), "right press must leave screenshot overlay visible");
    };
    const auto release = [&](const QPointF& position) {
        QMouseEvent event(QEvent::MouseButtonRelease, position, overlay.mapToGlobal(position),
                          Qt::RightButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&overlay, &event);
    };
    press();
    release(start + QPointF(50, 50));
    QApplication::processEvents();
    require(overlay.isVisible(), "right drag must leave screenshot overlay visible");
    press();
    release(QPointF(-1, start.y()));
    require(overlay.isVisible(), "close must wait until release dispatch finishes");
    QApplication::processEvents();
    require(!overlay.isVisible(), "right release must close screenshot overlay");
}

void runGuideRenderingTests() {
    configurableSelectionMaskUsesRequestedPixels();
    cursorAndMonitorGuideLinesUseDashedAndSolidPixels();
    exposedGuideLinesMatchFullLengthRasterization();
    warmSelectionGeometryTracksEveryVisualDependency();
    incrementalGuideMovementMatchesFreshCompositedFrames();
    selectionCenterGuideTracksSelectionAndRemainsOverlayOnly();
    selectionCenterGuideDamageTracksOnlyVisualChanges();
    selectionGridGuideDrawsClippedPhysicalPixels();
    selectionGridGuideDamageMatchesFreshFrames();
    cursorGuideFollowsCanvasPointerDuringDrawingInput();
    cursorGuideLineMovementInvalidatesOnlyChangedAxes();
    hiddenAndSamePixelCursorMovementDoesNotRepaintGuideLines();
    cursorGuideLineDamageCoversChangedPixelsAtFractionalDprs();
    colorPickerCenterGuidesLeaveTheSampleUntouched();
    onlyTheInputOverlayOwnsGuideLines();
    screenshot_guide_targets_tests::run<NoopOverlayEventSink>();
    guideLinesInitializeFromGlobalCursorPosition();
}

} // namespace

void compoundSelectionRendersUnifiedMaskAndOutline() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(120, 120);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(60, 60, 1), "compound camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(120, 120, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 120, 120));
    renderer.setMaskVisible(true);
    renderer.setSelectionBorderColor(Qt::blue);
    const QRegion region = QRegion(QRect(10, 10, 90, 90)).subtracted(QRect(40, 40, 30, 30));
    renderer.setSelection(QRectF(region.boundingRect()), false);
    renderer.setSelectionRegion(region, region, {}, false, Qt::red);
    const QImage output = renderCanvas(canvas);
    require(output.pixelColor(25, 40) == QColor(Qt::white),
            "canonical scanline seam must not render");
    require(output.pixelColor(55, 55).red() < output.pixelColor(25, 25).red(),
            "hole must be dimmed");
    require(output.pixelColor(110, 110).red() < 200, "outside must be dimmed");
    require(!renderer.selectionHandlesVisible(), "compound region must have no handles");
    const QRect marquee(15, 15, 60, 20);
    renderer.setSelectionRegion(region.subtracted(marquee), region, marquee, true, Qt::red);
    const QImage subtracting = renderCanvas(canvas);
    require(subtracting.pixelColor(30, 25).green() < 200,
            "subtraction preview dims removed pixels");
    int dangerPixels = 0, gapPixels = 0;
    for (int x = 18; x < 70; ++x) {
        const auto color = subtracting.pixelColor(x, 15);
        if (color.red() > color.green() + 50)
            ++dangerPixels;
        else
            ++gapPixels;
    }
    require(dangerPixels > 0 && gapPixels > 0, "subtraction marquee must use dashed danger color");
    QPainterPath customPath;
    customPath.addEllipse(QRectF(-30, 10, 150, 100));
    const auto custom = ScreenshotRegionGeometry::fromPath(customPath, ScreenshotRegionType::Curve)
                            .subtracted(QRect(30, 40, 30, 30));
    renderer.setSelectionBorderVisible(false);
    renderer.setSelectionRegion(custom, custom, {}, false, Qt::red);
    const auto preview = renderCanvas(canvas);
    ScreenshotResultStyle style;
    style.region = custom;
    const auto exported = ScreenshotResultCompositor::compose(background, style);
    for (int y = 0; y < 120; ++y)
        for (int x = 0; x < 120; ++x) {
            const int alpha = exported.pixelColor(x, y).alpha();
            if (alpha == 255)
                require(preview.pixelColor(x, y).red() >= 250,
                        "custom preview preserves exported interior across display bounds");
            else if (alpha == 0)
                require(preview.pixelColor(x, y).red() < 200,
                        "custom preview dims exported cutouts and exterior");
        }
    ScreenshotSelectionVisualState before;
    before.bounds = region.boundingRect();
    before.present = true;
    auto after = before;
    after.region = region;
    after.confirmedRegion = region;
    require(planScreenshotSelectionDamage(before, after, canvas.rect(), QTransform(), true)
                .contains(QPoint(55, 55)),
            "hole changes must invalidate pixels inside unchanged bounds");
}

void addingShapedRegionRepaintsRectangleHandles() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(240, 240);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(120, 120, 1), "region transition camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 240, 240));
    renderer.setMaskVisible(true);

    const QRect rectangle(50, 50, 140, 140);
    ScreenshotSelectionVisualState before;
    before.bounds = rectangle;
    before.present = true;
    before.handlesVisible = true;
    renderer.applySelectionState(before);
    const QImage rectangleFrame = renderCanvas(canvas);

    QPainterPath curve;
    curve.addEllipse(QRectF(160, 100, 50, 60));
    ScreenshotSelectionVisualState adding = before;
    adding.region = ScreenshotRegionGeometry(rectangle).united(
        ScreenshotRegionGeometry::fromPath(curve, ScreenshotRegionType::Curve));
    adding.confirmedRegion = rectangle;
    adding.bounds = adding.region->boundingRect();
    adding.handlesVisible = false;
    renderer.applySelectionState(adding);
    const QImage addingFrame = renderCanvas(canvas);
    require(rectangleFrame.pixel(45, 50) != addingFrame.pixel(45, 50),
            "adding a shaped region must remove the old rectangle handle");
    requireChangedPixelsCoveredByDirtyRegion(
        rectangleFrame, addingFrame,
        planScreenshotSelectionDamage(before, adding, canvas.rect(), canvas.canvasToViewTransform(),
                                      true),
        "adding a shaped region must repaint every old rectangle handle pixel");
    canvas.setCustomRenderer(nullptr);
}

void selectionBackgroundChangesPreserveDecorationDamage() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(220, 180);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(110, 90, 1), "background damage camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180));
    renderer.setImage(capture, capture.rect());
    renderer.setMaskVisible(true);

    ScreenshotSelectionVisualState original;
    original.bounds = QRectF(20, 20, 120, 100);
    original.present = true;
    auto moved = original;
    moved.bounds = QRectF(80, 40, 100, 100);
    auto changedControls = original;
    changedControls.handlesVisible = false;
    changedControls.effectEditorsVisible = true;
    auto compound = original;
    compound.handlesVisible = false;
    compound.region = QRegion(QRect(20, 20, 40, 100)) + QRect(100, 20, 40, 100);
    compound.confirmedRegion = *compound.region;

    for (auto changed : {moved, changedControls, compound}) {
        changed.backgroundOpacityPercent = 50;
        for (const qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
            for (const bool reverse : {false, true}) {
                const auto& before = reverse ? changed : original;
                const auto& after = reverse ? original : changed;
                renderer.applySelectionState(before);
                const QImage previous = renderCanvas(canvas, dpr);
                renderer.applySelectionState(after);
                const QImage next = renderCanvas(canvas, dpr);
                requireChangedPixelsCoveredByDirtyRegion(
                    previous, next,
                    planScreenshotSelectionDamage(before, after, canvas.rect(),
                                                  canvas.canvasToViewTransform(), true),
                    "combined opacity and selection changes must repaint every decoration pixel");
            }
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void compoundBackgroundPreviewDamageCoversTransitions() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(320, 240);
    canvas.setClearBackgroundEnabled(false);
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180));
    renderer.setImage(capture, QRectF(capture.rect()));
    renderer.setMaskVisible(true);

    const QRegion islands = QRegion(QRect(60, 50, 60, 140)) + QRect(200, 50, 60, 140);
    const QRegion hole = QRegion(QRect(60, 50, 200, 140)) - QRect(120, 90, 80, 60);
    QPainterPath curves;
    curves.addEllipse(QRectF(60, 50, 60, 140));
    curves.addEllipse(QRectF(200, 50, 60, 140));
    const QList<ScreenshotRegionGeometry> regions{
        islands, hole, ScreenshotRegionGeometry::fromPath(curves, ScreenshotRegionType::Curve)};
    for (const qreal zoom : {1.0, 1.5}) {
        require(canvas.setViewportCamera(160.25, 120.25, zoom), "compound preview damage camera");
        for (const qreal dpr : {1.0, 1.25, 2.0}) {
            for (const auto& region : regions) {
                for (const int opacity : {0, 50, 100}) {
                    ScreenshotSelectionVisualState state;
                    state.bounds = region.boundingRect();
                    state.region = region;
                    state.confirmedRegion = region;
                    state.present = true;
                    state.handlesVisible = false;
                    state.cornerRadius = 12;
                    state.backgroundOpacityPercent = opacity;
                    renderer.applySelectionState(state);
                    auto previous = renderCanvas(canvas, dpr);
                    const auto change = [&](const ScreenshotSelectionVisualState& next,
                                            const char* message) {
                        renderer.applySelectionState(next);
                        const auto current = renderCanvas(canvas, dpr);
                        const auto damage = planScreenshotSelectionDamage(
                            state, next, canvas.rect(), canvas.canvasToViewTransform(), true);
                        requireChangedPixelsCoveredByDirtyRegion(previous, current, damage,
                                                                 message);
                        if (!region.custom())
                            require(
                                !damage.contains(
                                    canvas.canvasToViewTransform().map(QPointF(90, 120)).toPoint()),
                                "preview transitions must preserve stable selected interiors");
                        state = next;
                        previous = current;
                    };
                    auto next = state;
                    next.effectPreviewVisible = true;
                    change(next, "entering opacity preview must repaint transparent gaps");
                    next.effectWidth = 10;
                    change(next, "opacity preview shadow growth must repaint the expanded matte");
                    next.effectWidth = 0;
                    change(next, "opacity preview shadow shrink must erase the old matte");
                    next.effectPreviewVisible = false;
                    change(next, "leaving opacity preview must restore transparent gaps");
                    next.toolbarHovered = true;
                    change(next, "toolbar preview must repaint transparent gaps");
                    next.toolbarHovered = false;
                    next.effectPreviewVisible = true;
                    change(next, "switching preview triggers must preserve the same matte");
                    next.effectPreviewVisible = false;
                    change(next, "leaving switched opacity preview must restore transparent gaps");
                }
            }
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void tiledBackgroundMatchesExportAtFractionalDpi() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(600, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(300, 200, 1), "tiled background camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180, 128));
    renderer.setImage(capture, QRectF(capture.rect()));
    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(100, 60, 400, 260);
    state.present = true;
    state.handlesVisible = false;
    state.toolbarHovered = true;
    state.cornerRadius = 20;
    state.effectWidth = 20;
    state.backgroundOpacityPercent = 50;
    renderer.applySelectionState(state);
    static_cast<void>(renderCanvas(canvas));
    require(canvas.canvasToViewTransform().isIdentity(),
            "tiled fixture must synchronize its viewport");
    for (const qreal dpr : {1.0, 1.25, 1.3, 2.0}) {
        // QWidget::render redirects pixels but retains the widget's native DPR
        // in its paint context. Supply the actual target DPR to exercise the
        // same raster inputs as a native overlay on each scale of display.
        QImage actual(QSize(qCeil(canvas.width() * dpr), qCeil(canvas.height() * dpr)),
                      QImage::Format_RGBA8888);
        actual.setDevicePixelRatio(dpr);
        actual.fill(Qt::transparent);
        QPainter preview(&actual);
        const SnowCanvasRenderContext context{canvas.rect(), QRegion(canvas.rect()),
                                              canvas.canvasToViewTransform(), dpr};
        renderer.renderBeforeCanvas(preview, context);
        renderer.renderAfterCanvas(preview, context);
        preview.end();
        const auto scale = QTransform::fromScale(dpr, dpr);
        const QRect selected = scale.mapRect(state.bounds).toRect();
        const QRect output = scale.mapRect(state.bounds.adjusted(-20, -20, 20, 20)).toRect();
        QImage source(actual.size(), QImage::Format_ARGB32_Premultiplied);
        source.setDevicePixelRatio(dpr);
        source.fill(Qt::transparent);
        QPainter sourcePainter(&source);
        sourcePainter.drawImage(QPoint(), capture);
        sourcePainter.end();
        source.setDevicePixelRatio(1);
        ScreenshotResultStyle style{20, 20, state.effectColor};
        style.backgroundOpacityPercent = 50;
        auto result = ScreenshotResultCompositor::compose(source.copy(selected), style, dpr, 1,
                                                          source.copy(output));
        require(!result.isNull(), "reference export must have matching physical effect insets");
        result.setDevicePixelRatio(dpr);
        QImage expected(actual.size(), QImage::Format_ARGB32_Premultiplied);
        expected.setDevicePixelRatio(dpr);
        expected.fill(Qt::transparent);
        QPainter painter(&expected);
        painter.fillRect(state.bounds.adjusted(-20, -20, 20, 20),
                         adqt::widgets::themedCheckerboardBrush(&canvas));
        painter.drawImage(QPointF(80, 40), result);
        painter.end();
        for (int y = output.top(); y <= output.bottom(); ++y)
            for (int x = output.left(); x <= output.right(); ++x) {
                const auto a = actual.pixelColor(x, y), e = expected.pixelColor(x, y);
                if (std::abs(a.red() - e.red()) > 2 || std::abs(a.green() - e.green()) > 2 ||
                    std::abs(a.blue() - e.blue()) > 2)
                    std::cerr << "tile mismatch dpr=" << dpr << " at " << x << ',' << y
                              << " actual=" << a.name().toStdString()
                              << " expected=" << e.name().toStdString() << '\n';
                require(
                    std::abs(a.red() - e.red()) <= 2 && std::abs(a.green() - e.green()) <= 2 &&
                        std::abs(a.blue() - e.blue()) <= 2,
                    "tiled translucent background must match export across fractional-DPI seams");
            }
    }
    canvas.setCustomRenderer(nullptr);
}

void tiledBlurPreviewMatchesExportAtFractionalDpi() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(640, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(320, 200, 1), "blur preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    static_cast<void>(renderCanvas(canvas));
    require(canvas.canvasToViewTransform().isIdentity(), "blur preview viewport");
    for (const qreal dpr : {1.0, 1.25}) {
        QImage capture(canvas.size() * dpr, QImage::Format_ARGB32_Premultiplied);
        capture.setColorSpace(QColorSpace::SRgb);
        for (int y = 0; y < capture.height(); ++y) {
            for (int x = 0; x < capture.width(); ++x) {
                const int alpha = x < capture.width() / 3 ? 128 : 255;
                capture.setPixel(
                    x, y,
                    qPremultiply(qRgba((x * 5) % 256, (y * 7) % 256, (x + 2 * y) % 256, alpha)));
            }
        }
        renderer.setImage(capture, QRectF(canvas.rect()));
        const SnowCanvasRenderContext context{canvas.rect(), QRegion(canvas.rect()), {}, dpr};
        const auto preview = [&] {
            QImage result(capture.size(), QImage::Format_ARGB32_Premultiplied);
            result.setDevicePixelRatio(dpr);
            result.fill(Qt::transparent);
            QPainter painter(&result);
            renderer.renderBeforeCanvas(painter, context);
            renderer.renderAfterCanvas(painter, context);
            painter.end();
            return result;
        };
        for (bool compound : {false, true}) {
            ScreenshotSelectionVisualState state;
            state.present = true;
            state.bounds = QRectF(96, 64, 448, 272);
            state.handlesVisible = false;
            state.borderVisible = false;
            state.effectPreviewVisible = true;
            state.cornerRadius = 20;
            state.effectWidth = compound ? 0 : 12;
            if (compound)
                state.region = QRegion(state.bounds.toRect()).subtracted(QRect(176, 124, 240, 152));
            renderer.applySelectionState(state);
            const auto hidden = preview();
            const auto previous = state;
            state.backgroundBlurPercent = 62;
            renderer.applySelectionState(state);
            resetSelectionRenderDiagnosticsForCurrentThread();
            require(hidden == preview() &&
                        selectionRenderDiagnosticsForCurrentThread().backgroundTileBuilds == 0 &&
                        planScreenshotSelectionDamage(previous, state, canvas.rect(), {}, true)
                            .isEmpty(),
                    "blur at zero opacity causes no paint or filter work");
            state.backgroundOpacityPercent = 76;
            if (compound) {
                renderer.applySelectionState(state);
                resetSelectionRenderDiagnosticsForCurrentThread();
                require(hidden == preview() &&
                            selectionRenderDiagnosticsForCurrentThread().backgroundTileBuilds == 0,
                        "one region with a hole skips background tiles even with opacity and blur");
                // Several independently created regions can form the same ring.
                state.multipleRegions = true;
            }
            renderer.applySelectionState(state);
            const auto blurred = preview();
            require(blurred != hidden, "raising opacity reveals the configured blur");

            ScreenshotResultStyle style{state.cornerRadius, state.effectWidth, state.effectColor};
            style.multipleRegions = state.multipleRegions;
            style.backgroundBlurPercent = state.backgroundBlurPercent;
            style.backgroundOpacityPercent = state.backgroundOpacityPercent;
            if (state.region)
                style.region = state.region->translated(-state.bounds.topLeft().toPoint());
            const auto outputStyle = ScreenshotResultCompositor::scaledStyle(style, dpr);
            const auto selected = QTransform::fromScale(dpr, dpr).mapRect(state.bounds).toRect();
            const auto background = renderScreenshotSelectionBackground(
                {{capture, QRectF(canvas.rect())}}, state.bounds, selected.size(), outputStyle);
            auto result = ScreenshotResultCompositor::compose(capture.copy(selected), outputStyle,
                                                              1.0, 1.0, background);
            require(!result.isNull(), "reference export must have a blur result");
            result.setDevicePixelRatio(dpr);
            const int padding = state.effectWidth;
            const auto previewBounds = state.bounds.adjusted(-padding, -padding, padding, padding);
            QImage expected(capture.size(), blurred.format());
            expected.setDevicePixelRatio(dpr);
            expected.fill(Qt::transparent);
            QPainter painter(&expected);
            painter.fillRect(previewBounds, adqt::widgets::themedCheckerboardBrush(&canvas));
            painter.drawImage(previewBounds.topLeft(), result);
            painter.end();
            const QRect output = QTransform::fromScale(dpr, dpr).mapRect(previewBounds).toRect();
            int maximumDifference = 0;
            QPoint mostDifferent;
            for (int y = output.top(); y <= output.bottom(); ++y) {
                for (int x = output.left(); x <= output.right(); ++x) {
                    const QRgb actualPixel = blurred.pixel(x, y);
                    const QRgb expectedPixel = expected.pixel(x, y);
                    const int difference =
                        std::max({std::abs(qRed(actualPixel) - qRed(expectedPixel)),
                                  std::abs(qGreen(actualPixel) - qGreen(expectedPixel)),
                                  std::abs(qBlue(actualPixel) - qBlue(expectedPixel))});
                    if (difference > maximumDifference) {
                        maximumDifference = difference;
                        mostDifferent = QPoint(x, y);
                    }
                }
            }
            if (maximumDifference > 3)
                std::cerr << "blur preview dpr=" << dpr << " compound=" << compound
                          << " max pixel difference=" << maximumDifference << " at "
                          << mostDifferent.x() << ',' << mostDifferent.y() << '\n';
            require(maximumDifference <= 3,
                    "preview blur must match export through corners, holes and tile joins");

            state.backgroundBlurPercent = 63;
            renderer.applySelectionState(state);
            resetSelectionRenderDiagnosticsForCurrentThread();
            require(preview() == blurred &&
                        selectionRenderDiagnosticsForCurrentThread().backgroundTileBuilds == 0,
                    "adjacent strengths with the same Gaussian kernel reuse preview tiles");

            state.backgroundOpacityPercent -= 5;
            renderer.applySelectionState(state);
            resetSelectionRenderDiagnosticsForCurrentThread();
            static_cast<void>(preview());
            require(selectionRenderDiagnosticsForCurrentThread().backgroundTileBuilds == 0,
                    "opacity-only changes reuse the blurred preview tiles");
            const auto before = state;
            const auto oldPreview = preview();
            state.backgroundBlurPercent = 28;
            renderer.applySelectionState(state);
            const auto nextPreview = preview();
            const QRegion damage =
                planScreenshotSelectionDamage(before, state, canvas.rect(), {}, true);
            require(nextPreview != oldPreview && !damage.contains(QPoint(132, 220)),
                    "adjusting blur changes the exposed background and preserves sharp content");
            requireChangedPixelsCoveredByDirtyRegion(oldPreview, nextPreview, damage,
                                                     "blur damage must cover changed pixels");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void blurRepaintsBeyondLocalCaptureChange() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(360, 260);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(180, 130, 1), "blur damage viewport");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 80, 120));
    renderer.setImage(capture, QRectF(canvas.rect()));
    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(30, 30, 300, 200);
    state.present = true;
    state.handlesVisible = false;
    state.effectPreviewVisible = true;
    state.region = QRegion(state.bounds.toRect()).subtracted(QRect(95, 30, 170, 200));
    state.backgroundOpacityPercent = 100;
    state.backgroundBlurPercent = 54;
    renderer.applySelectionState(state);
    canvas.show();
    QApplication::processEvents();
    const auto before = renderCanvas(canvas);
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    const QRect cursorRect(162, 122, 20, 20);
    QImage cursor(cursorRect.size(), capture.format());
    cursor.fill(Qt::red);
    renderer.setImageSource(ScreenshotImageSource::fromLayers(
                                {{capture, QRectF(capture.rect()), QRectF(capture.rect()), true},
                                 {cursor, QRectF(cursorRect), QRectF(cursorRect), false}}),
                            cursorRect);
    QApplication::processEvents();
    const auto damage = observer.region();
    canvas.removeEventFilter(&observer);
    const auto after = renderCanvas(canvas);
    const QPoint haloPoint(190, 130);
    require(before.pixel(haloPoint) != after.pixel(haloPoint) && damage.contains(haloPoint),
            "cursor changes repaint the visible blur beyond the cursor footprint");
    requireChangedPixelsCoveredByDirtyRegion(before, after, damage,
                                             "capture damage includes the blur halo");
    canvas.setCustomRenderer(nullptr);
}

void backdropEditsRepaintFilteredPixels() {
    for (bool pinned : {false, true}) {
        SnowCanvasRuntime runtime;
        SnowCanvasWidget canvas(runtime);
        const QRect bounds(0, 0, 180, 120);
        const int zoom = pinned ? 3 : 1;
        canvas.resize(bounds.size() * zoom);
        canvas.setClearBackgroundEnabled(false);
        canvas.show();
        QApplication::processEvents();
        require(canvas.setViewportCamera(90, 60, zoom), "configure the backdrop edit viewport");
        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        QImage original(bounds.size(), QImage::Format_ARGB32_Premultiplied);
        original.fill(Qt::white);
        renderer.setImage(original, bounds);
        if (pinned)
            renderer.setPinnedResultSurface(bounds);
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = bounds;
        renderer.setOcrPresentation(presentation,
                                    ScreenshotCanvasRenderer::OcrPresentationMode::BackgroundOnly);
        require(
            !runtime
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[30,20,120,80],"style":{"filter":"gaussian_blur","strength":0.35}}]})"))
                 .isEmpty(),
            "blur the middle of the screenshot");
        QApplication::processEvents();
        const auto baseline = renderCanvas(canvas);
        auto before = baseline;
        CanvasPaintRegionObserver observer;
        canvas.installEventFilter(&observer);
        const auto checkEdit = [&](auto edit, const char* message) {
            observer.begin();
            edit();
            QApplication::processEvents();
            const auto damage = observer.region();
            const auto after = renderCanvas(canvas);
            require(after != before && !damage.contains(QPoint(5, 5)), message);
            requireChangedPixelsCoveredByDirtyRegion(before, after, damage, message);
            before = after;
        };
        const QRect patch(80, 50, 20, 20);
        QPainterPath path;
        path.addRect(patch);
        ScreenshotTextAnnotationRenderSnapshot marks;
        marks.items.append({path, Qt::black, true});
        marks.bounds = patch;
        checkEdit([&] { renderer.setTextAnnotations(marks); }, "a highlight affects nearby blur");
        checkEdit([&] { renderer.setTextAnnotationsVisible(false); },
                  "hiding highlights clears their blur");
        QImage replacement(patch.size(), original.format());
        replacement.fill(Qt::black);
        checkEdit([&] { renderer.setOcrFilteredImage(replacement, patch); },
                  "OCR replacement pixels affect nearby blur");
        checkEdit([&] { renderer.clearOcrFilteredImage(); }, "clearing OCR clears its blur");
        require(before == baseline, "clearing backdrop edits restores the original screenshot");
        if (pinned) {
            // The host renders these layers before annotations on whichever grid is active.
            const QRect distant(5, 5, 12, 10);
            QPainterPath highlight;
            highlight.addRect(distant);
            ScreenshotTextAnnotationRenderSnapshot snapshot;
            snapshot.items.append({highlight, Qt::black, true});
            snapshot.bounds = distant;
            renderer.setTextAnnotations(snapshot);
            for (const bool ocr : {false, true}) {
                renderer.setTextAnnotationsVisible(!ocr);
                if (ocr) {
                    QImage tile(distant.size(), original.format());
                    tile.fill(Qt::black);
                    renderer.setOcrFilteredImage(tile, distant);
                }
                QApplication::processEvents();
                auto previous = renderCanvas(canvas);
                for (const bool undo : {true, false}) {
                    observer.begin();
                    require(undo ? canvas.undo() : canvas.redo(), "toggle the only filter");
                    QApplication::processEvents();
                    const auto damage = observer.region();
                    const auto current = renderCanvas(canvas);
                    require(previous != current, "the backdrop switches raster grids");
                    requireChangedPixelsCoveredByDirtyRegion(
                        previous, current, damage, "filter transitions must repaint host layers");
                    previous = current;
                }
            }
        } else {
            renderer.setRenderMode(ScreenshotCanvasRenderer::RenderMode::ScrollingCapture);
            // Keep the image identity stable so only the guide changes.
            const auto preview = original.copy(patch);
            renderer.setScrollingResultPreview(preview, patch, {});
            QApplication::processEvents();
            before = renderCanvas(canvas);
            // Cross a sampled row of the reduced blur kernel.
            checkEdit(
                [&] {
                    renderer.setScrollingResultPreview(preview, patch, {Qt::Horizontal, {0.55}});
                },
                "scrolling crop guides affect nearby blur");
        }
        canvas.setCustomRenderer(nullptr);
    }
}

void compoundBackgroundBlurRepaintsAnnotationFilters() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(360, 260);
    canvas.setClearBackgroundEnabled(false);
    canvas.show();
    QApplication::processEvents();
    require(canvas.setViewportCamera(180, 130, 1), "compound blur filter viewport");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);

    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 80, 120));
    QPainter capturePainter(&capture);
    capturePainter.fillRect(QRect(130, 0, 230, 260), Qt::red);
    capturePainter.end();
    renderer.setImage(capture, QRectF(capture.rect()));

    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(30, 30, 300, 200);
    state.present = true;
    state.handlesVisible = false;
    state.borderVisible = false;
    state.effectPreviewVisible = true;
    state.region = QRegion(state.bounds.toRect()).subtracted(QRect(130, 30, 160, 200));
    state.backgroundOpacityPercent = 100;
    state.backgroundBlurPercent = 54;
    renderer.applySelectionState(state);

    canvas.setInteractionEnabled(true);
    require(runtime.setQuickSelectionDisabledTools({SnowCanvasTool::RectangleFilter}),
            "disable quick selection for the compound blur filter fixture");
    require(canvas.setCanvasFilterStyle({SnowCanvasFilterType::GaussianBlur, 0.8, 1, 30},
                                        SnowCanvasFilterStylePropertyType |
                                            SnowCanvasFilterStylePropertyStrength |
                                            SnowCanvasFilterStylePropertyOpacity),
            "configure the annotation blur");
    require(canvas.setCanvasTool(SnowCanvasTool::RectangleFilter), "activate the annotation blur");
    using canvas_quick_selection_test::mouse;
    require(mouse(canvas, QEvent::MouseButtonPress, {75, 65}, Qt::LeftButton, Qt::LeftButton),
            "start an annotation blur inside the selection");
    mouse(canvas, QEvent::MouseMove, {290, 194}, Qt::NoButton, Qt::LeftButton);
    require(mouse(canvas, QEvent::MouseButtonRelease, {290, 194}, Qt::LeftButton, Qt::NoButton),
            "finish the annotation blur across the gap");
    require(canvas.resetEditingStatePreservingTool(), "clear the annotation editing state");
    canvas.setInteractionEnabled(false);
    QApplication::processEvents();

    const auto before = renderCanvas(canvas);
    CanvasPaintRegionObserver observer;
    canvas.installEventFilter(&observer);
    observer.begin();
    state.backgroundBlurPercent = 100;
    renderer.applySelectionState(state);
    QApplication::processEvents();
    const auto damage = observer.region();
    canvas.removeEventFilter(&observer);
    const auto after = renderCanvas(canvas);
    require(before != after && !damage.contains(QPoint(10, 10)),
            "background blur updates the annotation without repainting unrelated pixels");
    requireChangedPixelsCoveredByDirtyRegion(before, after, damage,
                                             "background blur damage reaches annotation filters");
    const QRect patch(164, 100, 32, 40);
    QImage edited = capture.copy();
    QPainter painter(&edited);
    painter.fillRect(patch, Qt::white);
    painter.end();
    observer.begin();
    canvas.installEventFilter(&observer);
    renderer.setImageSource(ScreenshotImageSource::fromImage(edited, canvas.rect()), patch);
    QApplication::processEvents();
    const auto captureDamage = observer.region();
    canvas.removeEventFilter(&observer);
    const auto changed = renderCanvas(canvas);
    require(changed != after && !captureDamage.contains(QPoint(10, 10)),
            "a capture edit beneath both blurs stays local");
    requireChangedPixelsCoveredByDirtyRegion(after, changed, captureDamage,
                                             "capture edits propagate through both blurs");
    canvas.setCustomRenderer(nullptr);
}

void largeOpacityPreviewRetainsExposedTiles() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(3840, 2160);
    ScreenshotCanvasRenderer renderer(canvas);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180, 128));
    renderer.setImage(capture, QRectF(capture.rect()));
    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(20, 20, 3800, 2120);
    state.region = QRegion(state.bounds.toRect()).subtracted(QRect(1280, 0, 1280, 2160));
    state.present = true;
    state.handlesVisible = false;
    state.toolbarHovered = true;
    state.cornerRadius = 18;
    state.effectWidth = 16;
    state.backgroundOpacityPercent = 50;
    auto next = state;
    next.backgroundOpacityPercent = 51;
    const auto damage =
        planScreenshotSelectionDamage(state, next, canvas.rect(), QTransform(), true);
    SnowCanvasRenderContext context{canvas.rect(), damage, QTransform(), 2};
    const auto paint = [&] {
        QImage image(canvas.size() * 2, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(2);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setClipRegion(context.exposedRegion);
        renderer.renderBeforeCanvas(painter, context);
        renderer.renderAfterCanvas(painter, context);
        return image;
    };
    renderer.applySelectionState(state);
    static_cast<void>(paint());
    renderer.applySelectionState(next);
    resetSelectionRenderDiagnosticsForCurrentThread();
    const auto cached = paint();
    const auto work = selectionRenderDiagnosticsForCurrentThread();
    require(work.backgroundTileBuilds == 0 && work.previewMaskBuilds == 0 &&
                work.geometryBuilds == 0,
            "4K at 2x opacity damage must reuse its exposed background and coverage tiles");
    require(cached == paint(), "partial opacity repaints must preserve cached preview pixels");
    require(renderer.selectionBackgroundCacheBytes() <= 64 * 1024 * 1024 &&
                renderer.selectionMaskCacheBytes() <= 16 * 1024 * 1024,
            "large opacity preview must retain tiles within the existing memory budgets");
    context.exposedRegion = canvas.rect();
    const auto complete = paint();
    resetSelectionRenderDiagnosticsForCurrentThread();
    require(complete == paint(), "full opacity repaint must preserve cached preview pixels");
    const auto completeWork = selectionRenderDiagnosticsForCurrentThread();
    require(completeWork.backgroundTileBuilds == 0 && completeWork.previewMaskBuilds == 0,
            "full repaints must retain uncovered backdrop and boundary coverage without "
            "allocating unused selected-interior tiles");
    require(renderer.selectionBackgroundCacheBytes() <= 64 * 1024 * 1024,
            "full repaint backdrop working set must stay within its memory budget");
    renderer.clearRenderState();
    require(renderer.selectionBackgroundCacheBytes() == 0 &&
                renderer.selectionMaskCacheBytes() == 0,
            "releasing render state must release all preview tiles");
    require(complete == paint(), "large cached opacity preview must match a fresh rasterization");
}

void largeCoveragePreviewRetainsOnlyBoundaryTiles() {
    struct Fixture {
        QSize size;
        qreal dpr;
        bool custom;
    };
    for (const auto& fixture : {Fixture{{7680, 4320}, 1, false}, Fixture{{3840, 2160}, 1.5, false},
                                Fixture{{3840, 2160}, 1.5, true}}) {
        const auto& [size, dpr, custom] = fixture;
        SnowCanvasRuntime canvasRuntime;
        SnowCanvasWidget canvas{canvasRuntime};
        canvas.resize(size);
        ScreenshotCanvasRenderer renderer(canvas);
        ScreenshotSelectionVisualState state;
        state.bounds = QRectF(20, 20, size.width() - 40, size.height() - 40);
        state.region = QRegion(state.bounds.toRect())
                           .subtracted(QRect(size.width() / 3, 0, size.width() / 3, size.height()));
        QTransform transform;
        if (custom) {
            QPainterPath curves;
            curves.setFillRule(Qt::OddEvenFill);
            curves.addEllipse(state.bounds.adjusted(.25, .5, -.25, -.5));
            curves.addEllipse(QRectF(size.width() / 3.0, size.height() / 3.0, size.width() / 3.0,
                                     size.height() / 3.0));
            state.region = ScreenshotRegionGeometry::fromPath(curves, ScreenshotRegionType::Curve);
            state.bounds = state.region->boundingRect();
            transform.translate(.25, .5);
        }
        state.present = true;
        state.handlesVisible = false;
        state.borderVisible = false;
        state.toolbarHovered = true;
        state.cornerRadius = 18;
        auto next = state;
        next.backgroundOpacityPercent = 1;
        const auto damage =
            planScreenshotSelectionDamage(state, next, canvas.rect(), transform, true);
        const SnowCanvasRenderContext context{canvas.rect(), damage, transform, dpr};
        const QSize pixels(qCeil(size.width() * dpr), qCeil(size.height() * dpr));
        const auto paint = [&] {
            QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(dpr);
            image.fill(QColor(40, 100, 180));
            QPainter painter(&image);
            painter.setClipRegion(damage);
            renderer.renderBeforeCanvas(painter, context);
            renderer.renderAfterCanvas(painter, context);
            return image;
        };
        renderer.applySelectionState(state);
        const auto first = paint();
        resetSelectionRenderDiagnosticsForCurrentThread();
        const auto cached = paint();
        require(selectionRenderDiagnosticsForCurrentThread().previewMaskBuilds == 0,
                "large coverage must retain boundary masks without caching solid and empty tiles");
        require(renderer.selectionMaskCacheBytes() > 0 &&
                    renderer.selectionMaskCacheBytes() <= 16 * 1024 * 1024,
                "large boundary coverage must remain inside the coverage memory budget");
        require(first == cached, "warm boundary coverage must preserve every preview pixel");

        // Compare against one complete positive-coverage mask, independently of the
        // preview's tile classification and cache. This also exercises rounded edges.
        QImage expected(pixels, QImage::Format_ARGB32_Premultiplied);
        expected.setDevicePixelRatio(dpr);
        expected.fill(QColor(40, 100, 180));
        QImage mask(pixels, QImage::Format_Alpha8);
        mask.setDevicePixelRatio(dpr);
        mask.fill(0);
        const auto path = transform.map(screenshotRegionPath(*state.region, state.cornerRadius));
        if (custom) {
            // Qt clips/subdivides cubics against the raster bounds. Preserve the
            // original per-tile curve quantization, assembling every tile here
            // without the preview's classification or reuse optimizations.
            const auto device = QTransform::fromScale(dpr, dpr);
            const auto coveragePixels =
                device.mapRect(path.boundingRect()).toAlignedRect().intersected(mask.rect());
            for (int y = coveragePixels.top(); y <= coveragePixels.bottom(); y += 256) {
                for (int x = coveragePixels.left(); x <= coveragePixels.right(); x += 256) {
                    const QRect rect = QRect(x, y, 256, 256).intersected(coveragePixels);
                    QImage tile(rect.size(), QImage::Format_Alpha8);
                    tile.fill(0);
                    {
                        QPainter raster(&tile);
                        raster.setRenderHint(QPainter::Antialiasing);
                        raster.translate(-rect.topLeft());
                        raster.setTransform(device, true);
                        raster.fillPath(path, Qt::white);
                    }
                    for (int row = 0; row < rect.height(); ++row)
                        std::copy_n(tile.constScanLine(row), rect.width(),
                                    mask.scanLine(y + row) + x);
                }
            }
        } else {
            QPainter raster(&mask);
            raster.setRenderHint(QPainter::Antialiasing);
            raster.fillPath(path, Qt::white);
        }
        {
            QPainter painter(&expected);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setClipRegion(damage);
            painter.setClipRect(transform.mapRect(state.bounds), Qt::IntersectClip);
            painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            painter.drawImage(QPoint(), mask);
            painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
            painter.fillRect(transform.mapRect(state.bounds),
                             adqt::widgets::themedCheckerboardBrush(&canvas));
        }
        if (cached != expected) {
            for (int y = 0; y < pixels.height(); ++y) {
                bool found = false;
                for (int x = 0; x < pixels.width(); ++x) {
                    if (cached.pixel(x, y) != expected.pixel(x, y)) {
                        std::cerr << "coverage mismatch dpr=" << dpr << " custom=" << custom
                                  << " at " << x << ',' << y
                                  << " actual=" << cached.pixelColor(x, y).name().toStdString()
                                  << " expected=" << expected.pixelColor(x, y).name().toStdString()
                                  << '\n';
                        found = true;
                        break;
                    }
                }
                if (found)
                    break;
            }
        }
        require(cached == expected,
                "boundary tiles must match independently assembled positive coverage exactly");

        // Confirming the outline changes view geometry but leaves effective coverage intact.
        state.confirmedRegion = *state.region;
        renderer.applySelectionState(state);
        resetSelectionRenderDiagnosticsForCurrentThread();
        require(cached == paint(), "confirming an invisible outline must preserve preview pixels");
        require(selectionRenderDiagnosticsForCurrentThread().geometryBuilds == 1 &&
                    selectionRenderDiagnosticsForCurrentThread().previewMaskBuilds == 0,
                "outline updates must reuse unchanged effective coverage");
        renderer.clearRenderState();
        require(renderer.selectionMaskCacheBytes() == 0,
                "releasing render state must release independent coverage storage");
    }
}

void effectPreviewCachesPreservePixelsAcrossStyleChanges() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(600, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(300, 200, 1), "effect cache camera");
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180, 128));
    for (const qreal dpr : {1.0, 1.25, 2.0}) {
        ScreenshotCanvasRenderer renderer(canvas);
        canvas.setCustomRenderer(&renderer);
        renderer.setImage(capture, QRectF(capture.rect()));
        renderer.setMaskVisible(true);
        ScreenshotSelectionVisualState state;
        state.bounds = QRectF(96, 64, 400, 260);
        state.present = true;
        state.handlesVisible = false;
        state.toolbarHovered = true;
        state.cornerRadius = 20;
        state.effectWidth = 8;
        state.backgroundOpacityPercent = 50;
        renderer.applySelectionState(state);
        auto before = renderCanvas(canvas, dpr);
        for (const int change : {0, 1, 2, 3}) {
            const auto previous = state;
            resetSelectionRenderDiagnosticsForCurrentThread();
            if (change == 0)
                state.effectWidth = 12;
            else if (change == 1)
                state.backgroundOpacityPercent = 37;
            else if (change == 2)
                state.effectColor = Qt::red;
            else
                state.cornerRadius = 28;
            renderer.applySelectionState(state);
            const auto actual = renderCanvas(canvas, dpr);
            const auto work = selectionRenderDiagnosticsForCurrentThread();
            if (change != 3 &&
                (work.geometryBuilds || work.previewMaskBuilds || work.backgroundTileBuilds))
                std::cerr << "cache work dpr=" << dpr << " change=" << change
                          << " geometry=" << work.geometryBuilds
                          << " masks=" << work.previewMaskBuilds
                          << " tiles=" << work.backgroundTileBuilds << '\n';
            if (change != 3)
                require(work.geometryBuilds == 0 && work.previewMaskBuilds == 0 &&
                            work.backgroundTileBuilds == 0,
                        "shadow width/color and opacity must reuse coverage and background tiles");
            else
                require(work.geometryBuilds == 1 && work.previewMaskBuilds == 1 &&
                            work.backgroundTileBuilds > 0,
                        "radius edits must invalidate coverage-dependent cached pixels");
            const auto damage = planScreenshotSelectionDamage(previous, state, canvas.rect(),
                                                              canvas.canvasToViewTransform(), true);
            requireChangedPixelsCoveredByDirtyRegion(
                before, actual, damage, "effect damage must cover every changed cached pixel");
            if (change == 1)
                require(!damage.contains(QPoint(300, 200)),
                        "opacity edits must preserve translucent selected interiors");
            SnowCanvasRuntime freshRuntime;
            SnowCanvasWidget freshCanvas(freshRuntime);
            freshCanvas.resize(canvas.size());
            freshCanvas.setClearBackgroundEnabled(false);
            require(freshCanvas.setViewportCamera(300, 200, 1), "fresh effect camera");
            ScreenshotCanvasRenderer fresh(freshCanvas);
            freshCanvas.setCustomRenderer(&fresh);
            fresh.setImage(capture, QRectF(capture.rect()));
            fresh.setMaskVisible(true);
            fresh.applySelectionState(state);
            require(actual == renderCanvas(freshCanvas, dpr),
                    "cached effect preview must match a fresh renderer exactly");
            before = actual;
        }
        resetSelectionRenderDiagnosticsForCurrentThread();
        auto replacement = capture.copy();
        replacement.fill(Qt::green);
        renderer.setImage(replacement, QRectF(capture.rect()));
        require(renderCanvas(canvas, dpr) != before &&
                    selectionRenderDiagnosticsForCurrentThread().backgroundTileBuilds > 0,
                "new capture pixels must invalidate retained background tiles");
        require(renderer.selectionBackgroundCacheBytes() <= 64 * 1024 * 1024,
                "background tiles must respect their memory budget");
        canvas.setCustomRenderer(nullptr);
    }
}

void selectionBackgroundPreviewMatchesComposition() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(160, 140);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(80, 70, 1), "background preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage capture(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    capture.fill(QColor(40, 100, 180));
    QImage cursor(8, 8, QImage::Format_ARGB32_Premultiplied);
    cursor.fill(QColor(230, 40, 80));
    const auto setSources = [&] {
        renderer.setImageSource(ScreenshotImageSource::fromLayers(
            {{capture, QRectF(capture.rect()), QRectF(capture.rect()), true},
             {cursor, QRectF(76, 66, 8, 8), QRectF(76, 66, 8, 8), false}}));
    };
    setSources();
    renderer.setMaskVisible(true);
    ScreenshotSelectionVisualState state;
    state.bounds = QRectF(20, 20, 120, 100);
    state.present = true;
    state.handlesVisible = false;
    state.toolbarHovered = true;
    state.cornerRadius = 12;
    const auto checker = adqt::widgets::themedCheckerboardBrush(&canvas);
    for (const auto fixture : {std::pair{255, 0}, std::pair{255, 12}, std::pair{128, 12}}) {
        capture.fill(QColor(40, 100, 180, fixture.first));
        setSources();
        state.cornerRadius = fixture.second;
        for (bool compound : {false, true}) {
            state.region.reset();
            if (compound)
                state.region = QRegion(QRect(20, 20, 40, 100)) + QRect(100, 20, 40, 100);
            for (int shadow : {0, 6}) {
                state.effectWidth = shadow;
                QImage previous;
                auto before = state;
                for (int percent : {0, 1, 50, 100}) {
                    state.backgroundOpacityPercent = percent;
                    renderer.applySelectionState(state);
                    const auto actual = renderCanvas(canvas);
                    QImage original = capture.copy();
                    QPainter sourcePainter(&original);
                    sourcePainter.drawImage(QPoint(76, 66), cursor);
                    sourcePainter.end();
                    ScreenshotResultStyle style{state.cornerRadius, shadow, state.effectColor};
                    style.backgroundOpacityPercent = percent;
                    if (state.region)
                        style.region = state.region->translated(-state.bounds.topLeft().toPoint());
                    const QRect output =
                        state.bounds.toRect().adjusted(-shadow, -shadow, shadow, shadow);
                    const auto result = ScreenshotResultCompositor::compose(
                        original.copy(state.bounds.toRect()), style, 1, 1, original.copy(output));
                    QImage expected(canvas.size(), QImage::Format_ARGB32_Premultiplied);
                    expected.fill(Qt::transparent);
                    QPainter painter(&expected);
                    painter.fillRect(output, checker);
                    painter.drawImage(output.topLeft(), result);
                    painter.end();
                    QList<QPoint> samples{{20, 20}, {40, 70}, {20 - shadow, 70}};
                    if (compound)
                        samples.append({QPoint(80, 70), QPoint(70, 65)});
                    for (int y = output.top(); y <= output.bottom(); ++y)
                        for (int x = output.left(); x <= output.right(); ++x)
                            samples.append(QPoint(x, y));
                    // QWidget rendering uses RGBA8888; exports use premultiplied ARGB.
                    // Their integer blend paths can differ by two levels after three layers.
                    for (const auto& point : samples) {
                        const auto a = actual.pixelColor(point), e = expected.pixelColor(point);
                        if (std::abs(a.red() - e.red()) > 2 ||
                            std::abs(a.green() - e.green()) > 2 ||
                            std::abs(a.blue() - e.blue()) > 2)
                            std::cerr << "preview mismatch: alpha=" << fixture.first
                                      << " radius=" << fixture.second << " compound=" << compound
                                      << " shadow=" << shadow << " opacity=" << percent << " at "
                                      << point.x() << ',' << point.y()
                                      << " actual=" << a.name().toStdString()
                                      << " expected=" << e.name().toStdString() << '\n';
                        require(
                            std::abs(a.red() - e.red()) <= 2 &&
                                std::abs(a.green() - e.green()) <= 2 &&
                                std::abs(a.blue() - e.blue()) <= 2,
                            "preview must match exported opacity at corners, shadow padding, gaps "
                            "and cursor overlays");
                    }
                    if (!previous.isNull())
                        requireChangedPixelsCoveredByDirtyRegion(
                            previous, actual,
                            planScreenshotSelectionDamage(before, state, canvas.rect(),
                                                          canvas.canvasToViewTransform(), true),
                            "opacity damage must include every changed background pixel");
                    previous = actual;
                    before = state;
                }
            }
        }
    }
    const auto old = renderCanvas(canvas);
    cursor.fill(Qt::green);
    setSources();
    require(renderCanvas(canvas).pixelColor(80, 70) != old.pixelColor(80, 70),
            "capture-source changes must invalidate the flattened preview cache");
    canvas.setCustomRenderer(nullptr);
}

void compoundSelectionPreviewPreservesGapAnnotations() {
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(120, 120);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(60, 60, 1), "gap annotation preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(background.rect()));
    renderer.setMaskVisible(true);
    require(
        !runtime
             .applyAnnotationTransaction(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[0,55,120,10],"style":{"fill":[230,30,70,128],"stroke":[0,0,0,0]}}]})")
             .isEmpty(),
        "preview gap annotation fixture");
    for (bool hole : {false, true}) {
        ScreenshotSelectionVisualState state;
        state.region = hole ? QRegion(QRect(10, 10, 100, 100)).subtracted(QRect(40, 40, 40, 40))
                            : QRegion(QRect(10, 10, 30, 100)) + QRect(80, 10, 30, 100);
        state.bounds = state.region->boundingRect();
        state.confirmedRegion = *state.region;
        state.present = true;
        state.handlesVisible = false;
        state.effectWidth = 4;
        for (int opacity : {0, 50, 100}) {
            state.backgroundOpacityPercent = opacity;
            for (bool hovered : {true, false, true}) {
                state.toolbarHovered = hovered;
                renderer.applySelectionState(state);
                if (!hovered)
                    continue;
                require(runtime.undo(), "hide preview annotation for background reference");
                QImage expected = renderCanvas(canvas);
                const QColor margin = expected.pixelColor(7, 60);
                require(runtime.redo(), "restore preview annotation");
                const auto actual = renderCanvas(canvas);
                QPainter painter(&expected);
                painter.fillRect(QRect(0, 55, 120, 10), QColor(230, 30, 70, 128));
                painter.end();
                const auto a = actual.pixelColor(60, 60), e = expected.pixelColor(60, 60);
                require(std::abs(a.red() - e.red()) <= 2 && std::abs(a.green() - e.green()) <= 2 &&
                            std::abs(a.blue() - e.blue()) <= 2,
                        "preview must preserve translucent annotations across gaps and holes");
                require(actual.pixelColor(7, 60) == margin,
                        "preview must clip crossing annotations out of the shadow margin");
            }
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void hoveredCompoundSelectionShowsCheckerboardInTransparentGaps() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(120, 120);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(60, 60, 1), "compound preview camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(120, 120, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 120, 120));
    renderer.setMaskVisible(true);

    const QRegion disjoint = QRegion(QRect(10, 20, 30, 80)).united(QRect(80, 20, 30, 80));
    const QRegion withHole = QRegion(QRect(10, 10, 100, 100)).subtracted(QRect(40, 40, 40, 40));
    const QImage tile = adqt::widgets::themedCheckerboardTile(&canvas);
    const QColor light = tile.pixelColor(0, 7);
    const QColor dark = tile.pixelColor(7, 7);
    const QPoint gap(60, 60);
    for (const QRegion& region : {disjoint, withHole}) {
        for (const int shadowWidth : {0, 4}) {
            renderer.setSelection(QRectF(region.boundingRect()), false, 0, shadowWidth);
            renderer.setSelectionRegion(region, region, {}, false, Qt::red);
            const QImage bordered = renderCanvas(canvas);
            ScreenshotSelectionVisualState hovered;
            hovered.bounds = region.boundingRect();
            hovered.present = true;
            hovered.region = region;
            hovered.confirmedRegion = region;
            hovered.handlesVisible = false;
            hovered.effectWidth = shadowWidth;
            auto unhovered = hovered;
            hovered.toolbarHovered = true;

            renderer.setSelectionToolbarHovered(true);
            const QImage preview = renderCanvas(canvas);
            require(preview.pixelColor(gap) == light || preview.pixelColor(gap) == dark,
                    "hovering a compound selection must show checkerboard in transparent gaps");
            require(preview.pixelColor(25, 60) == QColor(Qt::white),
                    "checkerboard must not cover selected screenshot pixels");
            requireChangedPixelsCoveredByDirtyRegion(
                bordered, preview,
                planScreenshotSelectionDamage(unhovered, hovered, canvas.rect(),
                                              canvas.canvasToViewTransform(), true),
                "compound hover damage must cover the checkerboard in transparent gaps");
            renderer.setSelectionToolbarHovered(false);
            require(renderCanvas(canvas).pixelColor(gap) == bordered.pixelColor(gap),
                    "leaving the toolbar must remove the checkerboard from transparent gaps");
        }
    }
    canvas.setCustomRenderer(nullptr);
}

void offsetPreviewReleasesCachesOnStateChanges() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(480, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(240, 200, 1), "region effect camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, background.rect());
    renderer.setMaskVisible(true);
    const QRegion region = QRegion(-55, 60, 350, 260) - QRect(60, 120, 130, 120);
    ScreenshotSelectionVisualState state;
    state.region = region;
    state.confirmedRegion = region;
    state.bounds = region.boundingRect();
    state.present = state.toolbarHovered = true;
    state.effectWidth = 12;
    state.cornerRadius = 24;
    state.effectColor = QColor(35, 100, 210);
    for (auto type :
         {ScreenshotSelectionBorderType::Shadow, ScreenshotSelectionBorderType::Border}) {
        state.borderType = type;
        state.effectOffset = {64, -5};
        renderer.applySelectionState(state);
        const auto before = renderCanvas(canvas);
        const auto previous = state;
        state.effectOffset = {-7, 39};
        renderer.applySelectionState(state);
        const auto after = renderCanvas(canvas);
        requireChangedPixelsCoveredByDirtyRegion(
            before, after,
            planScreenshotSelectionDamage(previous, state, canvas.rect(),
                                          canvas.canvasToViewTransform(), true),
            "directional damage must cover holes and effects entering from another screen");
        if (type == ScreenshotSelectionBorderType::Shadow)
            require(renderer.selectionRegionHoverCacheBytes() > 0, "shadow preview caches tiles");
        else
            require(renderer.selectionRegionHoverCacheBytes() == 0 &&
                        renderer.selectionBorderCacheBytes() > 0,
                    "border preview replaces shadow storage");
    }
    state.toolbarHovered = false;
    renderer.applySelectionState(state);
    require(renderer.selectionBorderCacheBytes() == 0, "hiding the preview releases the border");

    state.toolbarHovered = true;
    renderer.applySelectionState(state);
    static_cast<void>(renderCanvas(canvas));
    require(renderer.selectionBorderCacheBytes() > 0, "reopening the preview caches the border");
    renderer.setPinnedResultSurface(background.rect());
    static_cast<void>(renderCanvas(canvas));
    require(renderer.selectionBorderCacheBytes() == 0 &&
                renderer.selectionRegionHoverCacheBytes() == 0,
            "switching to a bitmap pin releases preview caches without rebuilding them");
    canvas.setCustomRenderer(nullptr);
}

void compoundSelectionDamageCoversChangedPixels() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(480, 400);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(240, 200, 1), "compound damage camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 480, 400));
    renderer.setMaskVisible(true);

    const QRegion donut = QRegion(QRect(60, 50, 320, 280)).subtracted(QRect(150, 130, 130, 110));
    ScreenshotSelectionVisualState before;
    before.region = donut;
    before.confirmedRegion = donut;
    before.bounds = donut.boundingRect();
    before.present = true;
    before.handlesVisible = false;
    before.effectWidth = 8;
    ScreenshotSelectionVisualState after = before;
    after.region = donut.translated(1, 0);
    after.confirmedRegion = *after.region;
    after.bounds = after.region->boundingRect();

    for (const int radius : {0, 8, 64}) {
        before.cornerRadius = radius;
        after.cornerRadius = radius;
        for (const bool hovered : {false, true}) {
            before.toolbarHovered = hovered;
            after.toolbarHovered = hovered;
            renderer.applySelectionState(before);
            const QImage oldFrame = renderCanvas(canvas);
            renderer.applySelectionState(after);
            const QImage newFrame = renderCanvas(canvas);
            const QRegion dirty = planScreenshotSelectionDamage(
                before, after, canvas.rect(), canvas.canvasToViewTransform(), true);
            requireChangedPixelsCoveredByDirtyRegion(
                oldFrame, newFrame, dirty,
                "compound movement damage must cover every changed pixel");
            if (radius == 0)
                require(regionArea(dirty) < 480 * 400 / 3,
                        "compound movement must not repaint the full selection bounds");
            if (hovered) {
                require(renderer.selectionRegionHoverCacheBytes() > 0,
                        "hover preview should retain a translated region shadow");
            }
        }
    }

    ScreenshotSelectionVisualState hidden = after;
    hidden.present = false;
    renderer.applySelectionState(after);
    const QImage visibleFrame = renderCanvas(canvas);
    renderer.applySelectionState(hidden);
    const QImage hiddenFrame = renderCanvas(canvas);
    requireChangedPixelsCoveredByDirtyRegion(
        visibleFrame, hiddenFrame,
        planScreenshotSelectionDamage(after, hidden, canvas.rect(), canvas.canvasToViewTransform(),
                                      true),
        "compound visibility damage must cover the selection interior");

    ScreenshotSelectionVisualState noSelection;
    renderer.applySelectionState(noSelection);
    const QImage emptyFrame = renderCanvas(canvas);
    ScreenshotSelectionVisualState draftOnly;
    draftOnly.draftPath.moveTo(30, 30);
    draftOnly.draftPath.lineTo(430, 350);
    renderer.applySelectionState(draftOnly);
    const QImage draftFrame = renderCanvas(canvas);
    requireChangedPixelsCoveredByDirtyRegion(
        emptyFrame, draftFrame,
        planScreenshotSelectionDamage(noSelection, draftOnly, canvas.rect(),
                                      canvas.canvasToViewTransform(), true),
        "draft-only state must invalidate its painted line");
    QPainterPath ellipse;
    ellipse.addEllipse(QRectF(60, 50, 320, 280));
    const auto confirmed = ScreenshotRegionGeometry::fromPath(ellipse, ScreenshotRegionType::Curve);
    ScreenshotSelectionVisualState previewBefore;
    previewBefore.confirmedRegion = confirmed;
    previewBefore.marquee = QRectF(350, 170, 24, 24);
    previewBefore.region = confirmed.united(QRect(350, 170, 24, 24));
    previewBefore.bounds = QRectF(previewBefore.region->boundingRect());
    previewBefore.present = true;
    previewBefore.effectWidth = 8;
    ScreenshotSelectionVisualState previewAfter = previewBefore;
    previewAfter.marquee = QRectF(380, 170, 24, 24);
    previewAfter.region = confirmed.united(QRect(380, 170, 24, 24));
    previewAfter.bounds = QRectF(previewAfter.region->boundingRect());
    renderer.applySelectionState(previewBefore);
    const QImage previewOldFrame = renderCanvas(canvas);
    renderer.applySelectionState(previewAfter);
    const QImage previewNewFrame = renderCanvas(canvas);
    const QRegion previewDamage = planScreenshotSelectionDamage(
        previewBefore, previewAfter, canvas.rect(), canvas.canvasToViewTransform(), true);
    requireChangedPixelsCoveredByDirtyRegion(
        previewOldFrame, previewNewFrame, previewDamage,
        "custom additive preview damage must cover every changed pixel");
    // Committing an addition replaces the confirmed rounded outline while the
    // effective selection mask stays the same. The old arc is inside the raw
    // rectangle edge where the two operands overlap.
    const QRegion lowerLeft(QRect(60, 170, 150, 150));
    const QRect upperRight(130, 100, 150, 150);
    const QRegion merged = lowerLeft.united(upperRight);
    ScreenshotSelectionVisualState cornerPreview;
    cornerPreview.region = merged;
    cornerPreview.confirmedRegion = lowerLeft;
    cornerPreview.marquee = upperRight;
    cornerPreview.bounds = merged.boundingRect();
    cornerPreview.present = true;
    cornerPreview.handlesVisible = false;
    cornerPreview.cornerRadius = 50;
    ScreenshotSelectionVisualState cornerCommitted = cornerPreview;
    cornerCommitted.confirmedRegion = merged;
    cornerCommitted.marquee = {};
    renderer.setMaskVisible(false);
    renderer.applySelectionState(cornerPreview);
    const QImage cornerPreviewFrame = renderCanvas(canvas);
    ScreenshotSelectionVisualState cornerRadiusChanged = cornerPreview;
    cornerRadiusChanged.cornerRadius = 20;
    renderer.applySelectionState(cornerRadiusChanged);
    const QImage cornerRadiusChangedFrame = renderCanvas(canvas);
    requireChangedPixelsCoveredByDirtyRegion(
        cornerPreviewFrame, cornerRadiusChangedFrame,
        planScreenshotSelectionDamage(cornerPreview, cornerRadiusChanged, canvas.rect(),
                                      canvas.canvasToViewTransform(), false),
        "changing a pending merge radius must repaint the confirmed rounded outline");
    renderer.applySelectionState(cornerPreview);
    renderer.applySelectionState(cornerCommitted);
    const QImage cornerCommittedFrame = renderCanvas(canvas);
    require(cornerPreviewFrame.pixel(183, 174) != cornerCommittedFrame.pixel(183, 174),
            "the old rounded border must disappear inside the merged selection");
    requireChangedPixelsCoveredByDirtyRegion(
        cornerPreviewFrame, cornerCommittedFrame,
        planScreenshotSelectionDamage(cornerPreview, cornerCommitted, canvas.rect(),
                                      canvas.canvasToViewTransform(), false),
        "committing merged rounded selections must erase the previous inner arc");
    renderer.setMaskVisible(true);
    QRegion islands;
    for (int row = 0; row < 7; ++row)
        for (int column = 0; column < 9; ++column)
            islands += QRect(10 + column * 46, 10 + row * 45, 32, 32);
    ScreenshotSelectionVisualState many;
    many.region = islands;
    many.confirmedRegion = islands;
    many.bounds = islands.boundingRect();
    many.present = true;
    many.cornerRadius = 4;
    renderer.applySelectionState(many);
    const auto manyOldFrame = renderCanvas(canvas);
    auto movedMany = many;
    movedMany.region = ScreenshotRegionGeometry(islands.translated(1, 1));
    movedMany.confirmedRegion = *movedMany.region;
    movedMany.bounds = movedMany.region->boundingRect();
    renderer.applySelectionState(movedMany);
    const auto manyNewFrame = renderCanvas(canvas);
    const auto manyDamage = planScreenshotSelectionDamage(many, movedMany, canvas.rect(),
                                                          canvas.canvasToViewTransform(), true);
    requireChangedPixelsCoveredByDirtyRegion(manyOldFrame, manyNewFrame, manyDamage,
                                             "coalesced contour damage covers every changed pixel");
    require(manyDamage.rectCount() < 128,
            "fragmented contours coalesce into inexpensive paint clips");
    canvas.setCustomRenderer(nullptr);
}

void rendererResetReleasesSharedGeometryWithoutCanvasNotifications() {
    enum class Binding { Standalone, Installed, Detached };
    for (const auto binding : {Binding::Standalone, Binding::Installed, Binding::Detached}) {
        for (const bool withImage : {false, true}) {
            auto runtime = std::make_unique<SnowCanvasRuntime>();
            SnowCanvasWidget canvas{*runtime};
            canvas.resize(320, 240);
            ScreenshotCanvasRenderer renderer(canvas);
            if (binding != Binding::Standalone)
                canvas.setCustomRenderer(&renderer);
            if (withImage) {
                QImage image(canvas.size(), QImage::Format_RGB32);
                image.fill(Qt::white);
                renderer.setImage(image, image.rect());
            }
            if (binding == Binding::Detached)
                runtime.reset();

            QPainterPath ellipse;
            ellipse.addEllipse(QRectF(20, 20, 180, 150));
            const auto retainedGeometry =
                ScreenshotRegionGeometry::fromPath(ellipse, ScreenshotRegionType::Curve)
                    .subtracted(QRect(70, 60, 60, 50));
            retainedGeometry.clearDerivedCache();
            const auto coldBytes = retainedGeometry.retainedBytesEstimate();
            renderer.setSelectionRegion(retainedGeometry, retainedGeometry, {}, false, Qt::red);
            require(retainedGeometry.retainedBytesEstimate() > coldBytes,
                    "the renderer must derive session geometry before reset");
            renderer.reset();
            require(retainedGeometry.retainedBytesEstimate() == coldBytes &&
                        renderer.baseImageSources().isEmpty(),
                    "reset must release derived contours and sources in every canvas binding");
            canvas.setCustomRenderer(nullptr);
        }
    }
}

void translatedRasterCachesMatchDirectPainting() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(320, 240);
    canvas.setClearBackgroundEnabled(false);
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 320, 240));
    renderer.setMaskVisible(true);
    const QRegion region = QRegion(QRect(20, 20, 180, 150)).subtracted(QRect(70, 60, 60, 50)) +
                           QRegion(QRect(240, 40, 60, 80)) + QRegion(QRect(240, 150, 60, 30)) +
                           QRegion(QRect(20, 200, 180, 20));
    for (const qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
        require(canvas.setViewportCamera(160.25, 120.5, 1), "raster cache camera");
        for (const auto offset : {QPoint(), QPoint(1, 0), QPoint(2, 0), QPoint(-40, -30),
                                  QPoint(200, 200), QPoint(-400, -300), QPoint()}) {
            ScreenshotSelectionVisualState state;
            state.region = ScreenshotRegionGeometry(region.translated(offset));
            state.confirmedRegion = *state.region;
            state.present = true;
            state.bounds = state.region->boundingRect();
            state.cornerRadius = 12;
            renderer.applySelectionState(state);
            const auto cached = renderCanvas(canvas, dpr);
            require(renderer.selectionMaskCacheBytes() > 0,
                    "complex contours exercise the mask raster cache");
            state.confirmedRegion = {};
            renderer.applySelectionState(state);
            const auto direct = renderCanvas(canvas, dpr);
            require(cached.size() == direct.size(), "cached/direct frame dimensions");
            for (int y = 0; y < direct.height(); ++y)
                for (int x = 0; x < direct.width(); ++x) {
                    const auto a = cached.pixelColor(x, y), b = direct.pixelColor(x, y);
                    const bool equal = std::abs(a.red() - b.red()) <= 1 &&
                                       std::abs(a.green() - b.green()) <= 1 &&
                                       std::abs(a.blue() - b.blue()) <= 1 && a.alpha() == b.alpha();
                    if (!equal)
                        std::cerr << "Raster mismatch dpr=" << dpr << " offset=" << offset.x()
                                  << "," << offset.y() << " pixel=" << x << "," << y
                                  << " cached=" << a.name(QColor::HexArgb).toStdString()
                                  << " direct=" << b.name(QColor::HexArgb).toStdString() << '\n';
                    require(equal,
                            "cached movement must preserve direct rendering at fractional DPI");
                }
            require(renderer.selectionOutlineCacheBytes() <= 64 * 1024 * 1024 &&
                        renderer.selectionMaskCacheBytes() <= 64 * 1024 * 1024,
                    "selection raster caches remain bounded");
        }
    }
    renderer.reset();
    require(renderer.selectionOutlineCacheBytes() == 0 && renderer.selectionMaskCacheBytes() == 0,
            "reset releases selection raster caches");
    canvas.setCustomRenderer(nullptr);
}

void nonRectangularSelectionDraftLeavesInteriorUnchanged() {
    SnowCanvasRuntime canvasRuntime;
    SnowCanvasWidget canvas{canvasRuntime};
    canvas.resize(100, 100);
    canvas.setClearBackgroundEnabled(false);
    require(canvas.setViewportCamera(50, 50, 1), "draft selection camera");
    ScreenshotCanvasRenderer renderer(canvas);
    canvas.setCustomRenderer(&renderer);
    QImage background(100, 100, QImage::Format_ARGB32_Premultiplied);
    background.fill(Qt::white);
    renderer.setImage(background, QRectF(0, 0, 100, 100));
    renderer.setMaskVisible(true);

    QPainterPath draft;
    draft.moveTo(10, 10);
    draft.lineTo(90, 10);
    draft.lineTo(50, 90);
    draft.closeSubpath();
    const auto region = ScreenshotRegionGeometry::fromPath(draft, ScreenshotRegionType::Polyline);
    renderer.setSelectionRegion(region, region, {}, false, Qt::red);
    renderer.setSelectionBorderVisible(false);
    renderer.setSelectionDraft(draft, {QPointF(10, 10), QPointF(90, 10), QPointF(50, 90)});

    const QImage output = renderCanvas(canvas);
    require(output.pixelColor(50, 40) == QColor(Qt::white),
            "a non-rectangular draft must leave the selected image pixels unchanged");
    const QColor outline = output.pixelColor(50, 10);
    require(outline.blue() > outline.red() + 80,
            "a non-rectangular draft must keep its visible blue outline");
    require(output.pixelColor(10, 80).red() < 200,
            "the screenshot mask must still dim pixels outside the draft");

    renderer.setSelectionDraft(draft, {});
    require(renderCanvas(canvas) == output,
            "polyline draft vertices must not add control points to the visible outline");

    QPainterPath curve;
    curve.moveTo(10, 10);
    curve.cubicTo(40, 0, 80, 0, 90, 10);
    curve.cubicTo(90, 60, 70, 90, 50, 90);
    curve.cubicTo(30, 90, 10, 60, 10, 10);
    curve.closeSubpath();
    const auto curveRegion = ScreenshotRegionGeometry::fromPath(curve, ScreenshotRegionType::Curve);
    renderer.setSelectionRegion(curveRegion, curveRegion, {}, false, Qt::red);
    renderer.setSelectionDraft(curve, {QPointF(10, 10), QPointF(90, 10), QPointF(50, 90)});
    const QImage curveWithVertices = renderCanvas(canvas);
    renderer.setSelectionDraft(curve, {});
    require(renderCanvas(canvas) == curveWithVertices,
            "curve draft vertices must not add control points to the visible outline");
}

void overlayWindowHasNoNativeShadow() {
    NoopOverlayEventSink eventSink;
    SnowCanvasRuntime overlayRuntime;
    ScreenshotOverlayWindow overlay(eventSink, new SnowCanvasWidget(overlayRuntime));
    overlay.resize(320, 240);
    QImage image(320, 240, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.fillRect(QRect(60, 60, 200, 120), Qt::white);
    painter.end();
    overlay.setScreenshotImage(image, image.rect());
    overlay.setScreenshotMaskVisible(false);
    const auto verify = [&]() {
#ifdef Q_OS_MACOS
        require(overlay.windowFlags().testFlag(Qt::NoDropShadowWindowHint),
                "screenshot overlay must disable native shadows at opaque/transparent boundaries");
        if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
            require(overlay.internalWinId() != 0, "screenshot overlay has a native surface");
            require(!macWindowHasShadow(&overlay),
                    "screenshot native surface must not cast a shadow");
        }
#endif
    };
    for (int surface = 0; surface < 2; ++surface) {
        overlay.restoreNativeSurface();
        overlay.warmPresentationSurface();
        verify();
        overlay.showPreparedFrame();
        QApplication::processEvents();
        verify();
        overlay.hide();
        overlay.showPreparedFrame();
        QApplication::processEvents();
        verify();
        overlay.releaseNativeSurface();
        require(overlay.internalWinId() == 0, "overlay releases its native surface for reuse");
    }
}

void runScreenshotCursorTests();
void runScreenshotSelectionEffectEditorTests();
void runScreenshotOverlayInputTests();
void runScreenshotSessionInputCleanupTests();
#if defined(SNOW_SHOT_CURSOR_BENCHMARK)
void runScreenshotCursorBenchmark();
#endif
#if defined(SNOW_SHOT_OCR_HIGHLIGHTING_BENCHMARK)
void runScreenshotOcrHighlightingBenchmark();
#endif

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir storageDirectory;
    require(storageDirectory.isValid(), "canvas tests require isolated application storage");
    auto& applicationStorage = snow_shot::storage::ApplicationStorage::instance();
    const auto storageLifetime = qScopeGuard([&] { applicationStorage.shutdown(); });
    require(applicationStorage
                .initialize({storageDirectory.filePath(QStringLiteral("bin")),
                             storageDirectory.filePath(QStringLiteral("data")), 60000})
                .success,
            "initialize isolated canvas application storage");
    if (application.arguments().contains(QStringLiteral("--background-opacity-only"))) {
        compoundSelectionPreviewPreservesGapAnnotations();
        tiledBackgroundMatchesExportAtFractionalDpi();
        tiledBlurPreviewMatchesExportAtFractionalDpi();
        blurRepaintsBeyondLocalCaptureChange();
        compoundBackgroundBlurRepaintsAnnotationFilters();
        largeOpacityPreviewRetainsExposedTiles();
        largeCoveragePreviewRetainsOnlyBoundaryTiles();
        effectPreviewCachesPreservePixelsAcrossStyleChanges();
        compoundBackgroundPreviewDamageCoversTransitions();
        selectionBackgroundChangesPreserveDecorationDamage();
        selectionBackgroundPreviewMatchesComposition();
        hoveredSelectionToolbarInvalidatesOnlyPreviewRing();
        hoveredCompoundSelectionShowsCheckerboardInTransparentGaps();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-glyph-margins-only"))) {
#ifdef Q_OS_WIN
        require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >=
                    0,
                "the OCR glyph margin test requires a system TrueType font");
#endif
        ocrGlyphCachingPreservesOriginalAndCffFontCoverage();
        ocrGlyphCachesCropTransparentMarginsWithoutChangingPhase();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-background-rasters-only"))) {
#ifdef Q_OS_WIN
        require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >=
                    0,
                "the OCR background test requires a system TrueType font");
#endif
        ocrBackgroundRastersPreserveSourceRowExposureAndDpi();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-line-box-rendering-only"))) {
#ifdef Q_OS_WIN
        require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >=
                    0,
                "the OCR preview test requires a system TrueType font");
#endif
        ocrColorPublicationReusesGeometryAndUnaffectedGlyphs();
        ocrLineBoxPreviewMatchesEngineVisuals();
        ocrLineBoxSelectionUpdatesOnlyChangedItemsAndDamage();
        ocrMarqueeDamageRetainsInteriorsAndMatchesFullPainting();
        ocrRectangularPreviewCachesRetainOnlyEdgesAndExactInterior();
        ocrLineBoxBatchRetainsOverlappingReversedQuads();
        ocrLineBoxDamageClampsHugeGeometryAndRejectsNonfiniteQuads();
        ocrLineBoxSelectionPreservesRendererBackgroundCaches();
        ocrDeviceCachesRetainWholeQuadsAfterClippedFirstPaint();
        ocrBackgroundRastersPreserveSourceRowExposureAndDpi();
        ocrGlyphDeviceCachesMatchDirectPaintingAndInvalidate();
        ocrGlyphCachingPreservesOriginalAndCffFontCoverage();
        ocrGlyphCachesCropTransparentMarginsWithoutChangingPhase();
        return 0;
    }
#if defined(SNOW_SHOT_OCR_HIGHLIGHTING_BENCHMARK)
    if (application.arguments().contains(QStringLiteral("--ocr-highlighting-benchmark"))) {
        runScreenshotOcrHighlightingBenchmark();
        return 0;
    }
#endif
    if (application.arguments().contains(QStringLiteral("--magnifier-only"))) {
        magnifierSourcesTrackOriginalImageLayersAndCaptureModes();
        magnifiersSampleEveryCapturedDisplayWithoutChangingLocalBackgrounds();
        materializedMagnifierBypassesPhysicalViewportPlacement();
        originalImageDamageRepaintsDistantMagnifiers();
        mixedVisibleAndOffscreenOriginalDamageRepaintsMagnifiers();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pointer-presentation-only"))) {
        pointerPresentationRespectsOverlayInputGate();
        nativeTabletBarrelButtonsPreserveOverlayBrushOwnership();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--background-coverage-only"))) {
        imageSourceOpacityMetadataIsSharedAndTracksPixelChanges();
        rendererCoversTheWidgetRectOnceAScreenshotFillsTheViewport();
        rendererCoveragePreservesAlphaAndDisplayGaps();
        overlayPaintSkipsRedundantTransparentClearWhenRendererCoversTheRect();
        return 0;
    }
    if (application.arguments().contains(
            QStringLiteral("--rectangular-selection-rendering-only"))) {
        rectangularMaskAndBorderMatchPathRasterizationAtFractionalDprs();
        captureViewportsSharePixelAlignedBorders();
        captureBorderReachesAdjacentDisplay();
        partialRoundedMaskMatchesFullViewportMaskAtFractionalDpr();
        ocrPresentationSelectionBorderIgnoresRoundedCorners();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--guide-rendering-only"))) {
        runGuideRenderingTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--shortcut-hints-only"))) {
        snow_shot::shortcuts::ShortcutDisplayServiceTestAccess::switchLayouts(
            Qt::Key_Q, QStringLiteral("A"),
            [](const QString&) { shortcutHintStagesUseTheExactRequiredLines(); });
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--eraser-source-only"))) {
        originalEraserSourceExcludesPresentationOverlays();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--selection-effect-editors-only"))) {
        runScreenshotSelectionEffectEditorTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--selection-effect-preview-only"))) {
        offsetPreviewReleasesCachesOnStateChanges();
        borderPreviewUsesSolidExteriorAndInvalidatesTypeChanges();
        offsetPreviewMatchesExportAndRepaintsBothFootprints();
        hoveredSelectionToolbarHidesBorderAndRendersShadowPreview();
        roundedSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow();
        changingRoundedSelectionShadowRepaintsCornerPixels();
        squareSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow();
        changingSelectionCornerRadiusRepaintsRoundedMaskAndBorder();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--cursor-only"))) {
        runScreenshotCursorTests();
        canvasCursorLayersKeepToolCursorAfterScreenshotSelection();
        overlaySelectionCursorUpdatesAreIdempotentWhileSelecting();
        initialNativeSelectionCursorBelongsToThePointerOverlay();
        return 0;
    }
#if defined(SNOW_SHOT_CURSOR_BENCHMARK)
    if (application.arguments().contains(QStringLiteral("--cursor-benchmark"))) {
        runScreenshotCursorBenchmark();
        return 0;
    }
#endif
    if (application.arguments().contains(QStringLiteral("--window-shadow-only"))) {
        overlayWindowHasNoNativeShadow();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-filter-reference-only"))) {
        pinnedFiltersUseTheSourceResolution();
        backdropEditsRepaintFilteredPixels();
        pinnedResultDownscaleUsesLinearFiltering();
        pinnedCheckerboardStaysBehindTransparentPixels();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-boundary-input"))) {
        runScreenshotOverlayInputTests();
#ifdef Q_OS_MACOS
        if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
            if (!macCanPostMouseEvents())
                return 77;
            MacCursorRestore restore;
            overlayReceivesDisplayBoundaryInput(true);
            return 0;
        }
#endif
        overlayReceivesDisplayBoundaryInput(false);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-safe-area"))) {
        overlayCanvasCoversDisplaySafeAreas();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--region-rendering-only"))) {
        sessionTeardownClearsThreadCachesWithoutOverlays();
        translatedRasterCachesMatchDirectPainting();
        compoundSelectionRendersUnifiedMaskAndOutline();
        addingShapedRegionRepaintsRectangleHandles();
        compoundSelectionPreviewPreservesGapAnnotations();
        hoveredCompoundSelectionShowsCheckerboardInTransparentGaps();
        compoundSelectionDamageCoversChangedPixels();
        nonRectangularSelectionDraftLeavesInteriorUnchanged();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--magnifier-wheel-only"))) {
        overlayMagnifierWheelPreservesCreationStyle();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--angle-wheel-only"))) {
        overlayAngleWheel();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--bracket-wheel-only"))) {
        overlayBracketWheel();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--region-input-only"))) {
        regionEventsRemainOwnedByOverlay();
        canvasDragKeepsMouseEventsAcrossSelectionBorder();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--region-snapping-only"))) {
        regionSnapGuidesRepaintIncrementally();
        selectionDamagePlannerAvoidsFullCanvasFallback();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--fractional-dpi"))) {
        overlayCameraPreservesDesktopPixels();
        physicalViewportRenderingPreservesEveryPixelAtFractionalDprs();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-result-scaling"))) {
        customFillRulesAgreeAcrossOverlayAndPin();
        pinnedRegionKeepsCaptureAndAnnotationMasksSeparate();
        pinnedResultDownscaleUsesLinearFiltering();
        pinnedResultUpscaleUsesLinearFiltering();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--text-wheel-only"))) {
        overlayPreservesWheelGestureMetadata();
        overlayPassesTextDraftWheelToCanvas();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--text-wrap-only"))) {
        overlayTextWrapUsesScreenshotSelection();
        unchangedOverlaySelectionDoesNotScheduleRepaint();
        return 0;
    }
#ifdef Q_OS_WIN
    if (close_release_native_test::receiverRequested()) {
        return close_release_native_test::runReceiver();
    }
#endif

    if (application.arguments().contains(QStringLiteral("--right-quick-selection-only"))) {
        overlayRightQuickSelection();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--canvas-preferences-only"))) {
        canvas_preferences_test::exercise([](auto verify) {
            SnowCanvasRuntime runtime;
            NoopOverlayEventSink sink;
            ScreenshotOverlayWindow overlay(sink, new ScreenshotOverlayCanvasWidget(runtime));
            verify(*overlay.canvas());
        });
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--session-input-cleanup-only"))) {
        runScreenshotSessionInputCleanupTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--close-release-only")) ||
        application.arguments().contains(QStringLiteral("--close-release-native"))) {
#ifdef Q_OS_WIN
        return close_release_native_test::run([&] {
            overlayRightClickClosesOnRelease(
                application.arguments().contains(QStringLiteral("--close-release-native")));
        });
#else
        overlayRightClickClosesOnRelease();
        return 0;
#endif
    }
    if (application.arguments().contains(QStringLiteral("--direct-capture-history-rendering"))) {
        directCaptureHistoryUsesTheEditorCoordinateSystem();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-native-surface-release"))) {
        overlayNativeSurfaceIsReleasedBeforeDeferredObjectDeletion();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-native-surface-retirement"))) {
        overlayNativeSurfaceIsReleasedBeforeDeferredObjectDeletion();
        overlayNativeSurfaceRetirementPreservesReusableRenderState();
#ifdef Q_OS_MACOS
        overlayPoolPrewarmRestoresRetainedNativeSurfaces();
        overlaySurfaceHistorySurvivesPreparationCancellation();
        cancelledShowDoesNotRecreateRetiredSurface();
#endif
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QStringLiteral("windows")) {
            cancelledRevealKeepsPooledWindowHidden();
            overlayReusesWindowWithFreshPixels();
            unsupportedOverlaySurfaceIsDestroyed();
        }
#endif
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--scrolling-overlay"))) {
        scrollingResultPreviewPreservesSourcePixelsAcrossDisplayDprs();
        scrollingCropGuidesTrackTrimAcrossDisplayDprs();
        scrollingResultPreviewRestoresTransparencyAndReadout();
        scrollingThumbnailKeepsOwnerAcrossPopupAndSurfaceLifecycles();
        scrollingModeRendersTransparentSelectionWithoutWindowMask();
        scrollingThumbnailHasAnIndependentInputWindow();
        scrollingInputModeKeepsNativeSurfacesStable();
        scrollingThumbnailStaysWithinHostDisplayWhenNeitherSideFits();
        scrollingThumbnailAlignsWithTopEdgeSelection();
        horizontalScrollingThumbnailPrefersAboveThenBelowSelection();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-pool-prewarm"))) {
        overlayPoolPrewarmRestoresRetainedNativeSurfaces();
        clearingDisplaysReleasesRestoredHistoryImages();
        rendererResetReleasesSharedGeometryWithoutCanvasNotifications();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--overlay-backing-store-only"))) {
        overlaySurfaceHistorySurvivesPreparationCancellation();
        cancelledShowDoesNotRecreateRetiredSurface();
        cancelledRevealKeepsPooledWindowHidden();
        overlayReusesWindowWithFreshPixels();
        overlayBackingStorePreparationStaysHiddenAndBounded();
        overlayBackingStorePreparationCancelsObsoleteWork();
        overlayBackingStorePreparationModesUseTheSameSurface();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--large-image-slice-rendering"))) {
        largeRasterSourceExtentsRenderWithoutFixedPointWrap();
        smoothLargeImageChunkBoundariesRemainPixelEquivalent();
        extremeImageDownscaleUsesSafePreprocessing();
        indexedLargeImageWindowsPreserveTheirColorTable();
        disjointLargeImageExposureDoesNotPaintItsBoundingInterval();
        ordinaryExposedImageRenderingRemainsPixelEquivalent();
        chunkedImagePaintersRenderPastTheRasterCoordinateLimit();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--guide-line-initialization"))) {
        guideLinesInitializeFromGlobalCursorPosition();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-theme-background"))) {
        ocrFilteredImageBlendsTowardTheSuppliedThemeBackground();
        ocrFilteredCropMatchesFullFrameReference();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-reset-only"))) {
        rendererResetReleasesOcrFilteredImages();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--cursor-layer-priority"))) {
        canvasCursorLayersKeepToolCursorAfterScreenshotSelection();
        overlaySelectionCursorUpdatesAreIdempotentWhileSelecting();
        initialNativeSelectionCursorBelongsToThePointerOverlay();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--screenshot-ui-preferences"))) {
        screenshotUiPreferencesNormalizeAndApplyPickerVisibilityPolicies();
        shortcutHintStagesUseTheExactRequiredLines();
        runGuideRenderingTests();
        return 0;
    }
#if defined(Q_OS_WIN)
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf")) >= 0,
            "the renderer test requires a system TrueType font");
    require(QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc")) >= 0,
            "the vertical OCR renderer test requires a system CJK font");
#endif
    if (application.arguments().contains(QStringLiteral("--ocr-presentation"))) {
        ocrColorPublicationReusesGeometryAndUnaffectedGlyphs();
        ocrLineBoxPreviewMatchesEngineVisuals();
        ocrLineBoxSelectionUpdatesOnlyChangedItemsAndDamage();
        ocrMarqueeDamageRetainsInteriorsAndMatchesFullPainting();
        ocrRectangularPreviewCachesRetainOnlyEdgesAndExactInterior();
        ocrLineBoxBatchRetainsOverlappingReversedQuads();
        ocrLineBoxDamageClampsHugeGeometryAndRejectsNonfiniteQuads();
        ocrLineBoxSelectionPreservesRendererBackgroundCaches();
        ocrDeviceCachesRetainWholeQuadsAfterClippedFirstPaint();
        ocrBackgroundRastersPreserveSourceRowExposureAndDpi();
        ocrGlyphDeviceCachesMatchDirectPaintingAndInvalidate();
        ocrGlyphCachingPreservesOriginalAndCffFontCoverage();
        ocrGlyphCachesCropTransparentMarginsWithoutChangingPhase();
        originalImageVisibilityPreservesLatestOcrRendering();
        rendererResetReleasesOcrFilteredImages();
        mergedParagraphUsesSourceRows();
        ocrBackgroundFillSamplesRobustlyAndChoosesContrastingText();
        ocrSolidFillRendersAdaptiveTextPerBlock();
        mergedParagraphWrapsAndFillsAnalyzedRegion();
        ocrTextAspectFitUsesWidthConstraintWithoutVerticalStretch();
        verticalOcrTextKeepsCjkGraphemesUprightAndSelectable();
        ocrPresentationRendersWhileCanvasContentIsHidden();
        ocrFilteredImageBlendsTowardTheSuppliedThemeBackground();
        ocrFilteredCropMatchesFullFrameReference();
        return 0;
    }
    runScreenshotSessionInputCleanupTests();
    rendererResetReleasesOcrFilteredImages();
    originalEraserSourceExcludesPresentationOverlays();
    ocrLineBoxPreviewMatchesEngineVisuals();
    ocrLineBoxSelectionUpdatesOnlyChangedItemsAndDamage();
    ocrMarqueeDamageRetainsInteriorsAndMatchesFullPainting();
    ocrRectangularPreviewCachesRetainOnlyEdgesAndExactInterior();
    ocrLineBoxBatchRetainsOverlappingReversedQuads();
    ocrLineBoxDamageClampsHugeGeometryAndRejectsNonfiniteQuads();
    ocrLineBoxSelectionPreservesRendererBackgroundCaches();
    ocrDeviceCachesRetainWholeQuadsAfterClippedFirstPaint();
    ocrBackgroundRastersPreserveSourceRowExposureAndDpi();
    ocrGlyphDeviceCachesMatchDirectPaintingAndInvalidate();
    ocrGlyphCachingPreservesOriginalAndCffFontCoverage();
    ocrGlyphCachesCropTransparentMarginsWithoutChangingPhase();
    pointerPresentationRespectsOverlayInputGate();
    nativeTabletBarrelButtonsPreserveOverlayBrushOwnership();
    pinnedFiltersUseTheSourceResolution();
    backdropEditsRepaintFilteredPixels();
    ocrBackgroundFillSamplesRobustlyAndChoosesContrastingText();
    ocrSolidFillRendersAdaptiveTextPerBlock();
    sessionTeardownClearsThreadCachesWithoutOverlays();
    rendererResetReleasesSharedGeometryWithoutCanvasNotifications();
    translatedRasterCachesMatchDirectPainting();
    compoundSelectionRendersUnifiedMaskAndOutline();
    addingShapedRegionRepaintsRectangleHandles();
    compoundBackgroundPreviewDamageCoversTransitions();
    selectionBackgroundChangesPreserveDecorationDamage();
    compoundSelectionPreviewPreservesGapAnnotations();
    hoveredCompoundSelectionShowsCheckerboardInTransparentGaps();
    compoundSelectionDamageCoversChangedPixels();
    nonRectangularSelectionDraftLeavesInteriorUnchanged();
    screenshotImageMaskAndSelectionRenderInTheirOwnedPasses();
    selectionBorderAndHandlesFollowTheConfiguredColor();
    rendererCoversTheWidgetRectOnceAScreenshotFillsTheViewport();
    overlayPaintSkipsRedundantTransparentClearWhenRendererCoversTheRect();
    layeredImageSourceMatchesMaterializedOutput();
    overlayCanvasCoversDisplaySafeAreas();
    overlayCameraPreservesDesktopPixels();
    physicalViewportRenderingPreservesEveryPixelAtFractionalDprs();
    pinnedResultDownscaleUsesLinearFiltering();
    pinnedResultUpscaleUsesLinearFiltering();
    pinnedCheckerboardStaysBehindTransparentPixels();
    largeRasterSourceExtentsRenderWithoutFixedPointWrap();
    smoothLargeImageChunkBoundariesRemainPixelEquivalent();
    extremeImageDownscaleUsesSafePreprocessing();
    indexedLargeImageWindowsPreserveTheirColorTable();
    disjointLargeImageExposureDoesNotPaintItsBoundingInterval();
    ordinaryExposedImageRenderingRemainsPixelEquivalent();
    chunkedImagePaintersRenderPastTheRasterCoordinateLimit();
    partialRoundedMaskMatchesFullViewportMaskAtFractionalDpr();
    rectangularMaskAndBorderMatchPathRasterizationAtFractionalDprs();
    captureViewportsSharePixelAlignedBorders();
    captureBorderReachesAdjacentDisplay();
    imageSourceOpacityMetadataIsSharedAndTracksPixelChanges();
    overlayWatermarkRendersOnlyInsideScreenshotSelection();
    overlayTextWrapUsesScreenshotSelection();
    reusedRendererReplacesScreenshotImage();
    bgraScreenshotImagesRenderWithCorrectColors();
    hoveredSelectionToolbarHidesBorderAndRendersShadowPreview();
    roundedSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow();
    changingRoundedSelectionShadowRepaintsCornerPixels();
    squareSelectionPreviewKeepsTheSameContentBoundsWithAndWithoutShadow();
    hoveredSelectionToolbarInvalidatesOnlyPreviewRing();
    hiddenSelectionBorderRetainsSelectionAndMask();
    changingSelectionCornerRadiusRepaintsRoundedMaskAndBorder();
    ocrPresentationSelectionBorderIgnoresRoundedCorners();
    roundedSelectionHidesCornerHandlesButKeepsEdgeHandles();
    movingSelectionInvalidatesOnlyChangedMaskAndDecorations();
    overlaySelectionMoveDoesNotExpandForInactiveDecorations();
    regionSnapGuidesRepaintIncrementally();
    selectionDamagePlannerAvoidsFullCanvasFallback();
    activeWatermarkAreaMovementUsesUnionDamage();
    unchangedActiveWatermarkAreaDoesNotRepaint();
    activeSpotlightAreaMovementUsesSymmetricDifferenceDamage();
    selectionTransitionsCoverChangedPixelsAtFractionalDprs();
    sharedShadowPreviewMatchesExportAndCacheStaysBounded();
    unchangedOverlaySelectionDoesNotScheduleRepaint();
    selectionTransitionDirtyRegionCoversEveryChangedPixel();
    ocrPresentationRendersWhileCanvasContentIsHidden();
    ocrFilteredImageBlendsTowardTheSuppliedThemeBackground();
    ocrPresentationRendersTextInPinnedResultMode();
    ocrTextAspectFitUsesWidthConstraintWithoutVerticalStretch();
    verticalOcrTextKeepsCjkGraphemesUprightAndSelectable();
    scrollingModeRendersTransparentSelectionWithoutWindowMask();
    scrollingThumbnailHasAnIndependentInputWindow();
    scrollingInputModeKeepsNativeSurfacesStable();
    scrollingThumbnailStaysWithinHostDisplayWhenNeitherSideFits();
    scrollingThumbnailAlignsWithTopEdgeSelection();
    scrollingThumbnailCropHandlesUseVerticalResizeCursor();
    scrollingThumbnailCropHandlesStayInsidePaintBounds();
    scrollingThumbnailHighlightUsesCaptureImageHeight();
    scrollingThumbnailTilesPreserveRowsAndBoundStorage();
    scrollingThumbnailReplacementDiscardsStaleTiles();
    scrollingThumbnailEdgePatchesRefreshOverlap();
    horizontalScrollingThumbnailUsesColumnTilesAndHorizontalInteraction();
    horizontalScrollingThumbnailPrefersAboveThenBelowSelection();
    historyLoadingMessageFollowsVisibility();
    screenshotMessagesFollowSelectionAndRememberTheirOwner();
    screenshotMessagesFallBackWhenNoOverlayIsAvailable();
    canvasLeavesWheelZoomToHost();
    overlayPreservesWheelGestureMetadata();
    overlayPassesTextDraftWheelToCanvas();
    disabledCanvasBlocksWidgetLevelToolInput();
    overlayCanvasesAreDisabledUntilCanvasInteractionIsEnabled();
    overlayNativeSurfaceIsReleasedBeforeDeferredObjectDeletion();
    overlayNativeSurfaceRetirementPreservesReusableRenderState();
    canvasCursorLayersKeepToolCursorAfterScreenshotSelection();
    overlaySelectionCursorUpdatesAreIdempotentWhileSelecting();
    overlayPresenterRespectsSelectionHandleVisibility();
    resettingDisplaySessionEditingStateResetsEveryCanvas();
    screenshotUiPreferencesNormalizeAndApplyPickerVisibilityPolicies();
    shortcutHintStagesUseTheExactRequiredLines();
    runGuideRenderingTests();
    return 0;
}
