// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshot_selection_presentation_fixture.h"
#include "snow_shot/presentation/screenshotoriginalimagepreviewwindow.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "../../test-support/memorysnapshot.h"

#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>

#include <QBackingStore>
#include <QPointer>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSysInfo>
#include <QTimer>
#include <iostream>
#include <stdexcept>
#include <time.h>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

qint64 footprint() {
    const auto bytes = snow::test_support::memorySnapshot().footprintBytes;
    require(bytes != 0, "Mach physical footprint unavailable");
    return static_cast<qint64>(bytes);
}

qint64 guiCpuNs() {
    timespec value{};
    require(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) == 0, "GUI CPU clock unavailable");
    return static_cast<qint64>(value.tv_sec) * 1000000000 + value.tv_nsec;
}

void settle(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

template <typename Predicate> void waitUntil(Predicate ready) {
    if (ready())
        return;
    QEventLoop loop;
    QTimer poll;
    poll.setTimerType(Qt::PreciseTimer);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (ready())
            loop.quit();
    });
    poll.start(1);
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    loop.exec();
    require(ready(), "timed out waiting for Cocoa");
}

IOSurfaceRef presentedSurface(CALayer* layer) {
    id contents = layer.contents;
    if (contents && CFGetTypeID(reinterpret_cast<CFTypeRef>(contents)) == IOSurfaceGetTypeID())
        return reinterpret_cast<IOSurfaceRef>(contents);
    for (CALayer* child in layer.sublayers) {
        if (auto* surface = presentedSurface(child))
            return surface;
    }
    return nullptr;
}

IOSurfaceRef currentFrame(QWidget& widget) {
    auto* view = reinterpret_cast<NSView*>(widget.internalWinId());
    return presentedSurface(view.layer);
}

void checkPixels(IOSurfaceRef frame, const QColor& expected) {
    require(frame && IOSurfaceGetBytesPerElement(frame) == 4, "no BGRA layer");
    require(IOSurfaceLock(frame, kIOSurfaceLockReadOnly, nullptr) == 0, "surface lock failed");
    const auto* bytes = static_cast<const unsigned char*>(IOSurfaceGetBaseAddress(frame)) +
                        IOSurfaceGetHeight(frame) / 2 * IOSurfaceGetBytesPerRow(frame) +
                        IOSurfaceGetWidth(frame) / 2 * 4;
    const QColor actual(bytes[2], bytes[1], bytes[0], bytes[3]);
    require(IOSurfaceUnlock(frame, kIOSurfaceLockReadOnly, nullptr) == 0, "surface unlock failed");
    require(actual == expected, "the reopened window presented stale or incorrect pixels");
}

QJsonArray mappedSurfaces() {
    QProcess process;
    process.start(
        QStringLiteral("/usr/bin/vmmap"),
        {QStringLiteral("-summary"), QString::number(QCoreApplication::applicationPid())});
    require(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit &&
                process.exitCode() == 0,
            "vmmap failed");
    const auto summary = process.readAllStandardOutput();
    require(summary.contains("REGION TYPE") && summary.contains("TOTAL"),
            "incomplete vmmap report");
    QJsonArray rows;
    for (const auto& line : summary.split('\n')) {
        const auto row = line.trimmed();
        if (row.startsWith("IOSurface ") || row.startsWith("owned unmapped "))
            rows.append(QString::fromUtf8(row));
    }
    return rows;
}

void showOverlay(ScreenshotOverlayWindow& overlay, const QImage& image, QSize logical) {
    overlay.setScreenshotImage(image, QRectF(QPointF(), QSizeF(logical)));
    overlay.setScreenshotSelection(QRectF(logical.width() / 4., logical.height() / 4.,
                                          logical.width() / 2., logical.height() / 2.),
                                   false, 0);
    overlay.showPreparedFrame(true);
}

QJsonObject run(const QString& kind, int cycles, QSize pixels) {
    using namespace selection_presentation_test;
    NoopOverlayEvents events;
    SnowCanvasRuntime runtime;
    NoopToolbarCommands commands;
    ScreenshotOverlayWindow overlay(events, new SnowCanvasWidget(runtime));
    ScreenshotToolbarWindow toolbar(commands);
    ScreenshotOriginalImagePreviewWindow preview;
    QWidget& widget = kind == "preview"   ? static_cast<QWidget&>(preview)
                      : kind == "toolbar" ? static_cast<QWidget&>(toolbar)
                                          : static_cast<QWidget&>(overlay);
    auto* screen = QGuiApplication::primaryScreen();
    const qreal dpr = screen->devicePixelRatio();
    const QSize logical = pixels / dpr;
    const auto bounds = screen->availableGeometry();
    const bool capture = &widget == &overlay;
    const bool unused = kind == "unused";
    const bool partial = kind == "partial";
    const bool presented = !unused && !partial && kind != "prepared";
    if (capture) {
        overlay.setCaptureGeometry(QRect(bounds.topLeft(), logical));
        overlay.restoreNativeSurface();
    }
    QImage sources[2];
    if (presented && kind != "toolbar") {
        for (int i = 0; i < 2; ++i) {
            sources[i] = QImage(pixels, QImage::Format_RGBA8888);
            sources[i].fill(QColor(55, 73 + 4 * i, 96));
        }
    }
    settle(60);
    const auto initial = footprint();
    QJsonArray records;
    for (int i = 0; i < cycles; ++i) {
        QJsonObject record;
        @autoreleasepool {
            auto& image = sources[i % 2];
            if (capture && !unused)
                overlay.resetBackingStorePreparationCountersForTesting();
            const auto before = footprint();
            QElapsedTimer elapsed;
            elapsed.start();
            const auto startCpu = guiCpuNs();
            if (capture && !unused) {
                overlay.canvas()->setViewportCamera(logical.width() / 2.0, logical.height() / 2.0,
                                                    1.0);
                overlay.prepareBackingStore();
                if (partial) {
                    QCoreApplication::sendPostedEvents(&overlay);
                    require(overlay.isBackingStorePreparationPendingForTesting(),
                            "partial fixture needs a frame larger than one slice");
                } else {
                    waitUntil(
                        [&] { return !overlay.isBackingStorePreparationPendingForTesting(); });
                    require(overlay.hasValidFullPreparationSampleForTesting(),
                            "hidden backing-store preparation was canceled or incomplete");
                }
                require(overlay.backingStore() &&
                            overlay.backingStore()->size() == overlay.size() &&
                            !overlay.isVisible(),
                        "expected hidden raster preparation");
            }
            if (kind == "overlay") {
                showOverlay(overlay, image, logical);
            } else if (kind == "preview") {
                ScreenshotOriginalImagePreviewState state;
                state.image = image;
                state.resultRect = QRect(bounds.topLeft(), logical);
                state.imageRectInViewport = QRectF(QPointF(), QSizeF(logical));
                require(preview.present(state), "preview presentation failed");
            } else if (kind == "toolbar") {
                toolbar.setPlacementContext(screen, bounds);
                toolbar.restoreNativeSurface();
                toolbar.prepareForDisplay();
                toolbar.moveContentTo(bounds.center());
                toolbar.show();
            }
            if (presented)
                waitUntil(
                    [&] { return widget.windowHandle()->isExposed() && currentFrame(widget); });
            const auto openWall = elapsed.nsecsElapsed();
            const auto openCpu = guiCpuNs() - startCpu;
            if (presented) {
                if (!image.isNull())
                    checkPixels(currentFrame(widget), image.pixelColor(0, 0));
                // Exercise more than the very first buffer. A single paint can make
                // empty-paint appear to free an entire Cocoa swap chain.
                for (int paint = 0; paint < 2; ++paint) {
                    widget.repaint();
                    settle(30);
                }
            }
            const auto live = footprint();
            const QPointer<QWindow> original = widget.windowHandle();
            const auto size = widget.backingStore()->size();
            elapsed.restart();
            const auto releaseCpu = guiCpuNs();
            if (capture) {
                overlay.hideForCaptureEnd();
                overlay.resetScreenshotRendering();
                overlay.releasePresentationBuffers();
                overlay.prewarmNativeSurface();
            } else if (kind == "preview") {
                preview.suspend();
            } else {
                toolbar.releasePresentationBuffers();
            }
            const auto closeWall = elapsed.nsecsElapsed();
            const auto closeCpu = guiCpuNs() - releaseCpu;
            require(widget.isHidden(), "window must be hidden");
            if (presented) {
                require(!original && !widget.internalWinId() && !widget.backingStore(),
                        "displayed surface must be destroyed before idle");
            } else {
                require(original && original == widget.windowHandle() && widget.internalWinId(),
                        "hidden preparation must preserve the native window");
            }
            // Account for the work moved out of close separately. Deliver only this
            // overlay's posted events, excluding unrelated run loop and timer work.
            qint64 prewarmCpu = 0;
            qint64 prewarmWall = 0;
            if (capture) {
                elapsed.restart();
                const auto startPrewarm = guiCpuNs();
                QCoreApplication::sendPostedEvents(&overlay);
                prewarmWall = elapsed.nsecsElapsed();
                prewarmCpu = guiCpuNs() - startPrewarm;
                require(overlay.internalWinId() && overlay.updatesEnabled() &&
                            overlay.backingStore() && overlay.backingStore()->size().isEmpty(),
                        "expected an empty prewarmed window");
            }
            const auto immediate = footprint();
            record = QJsonObject{{"cycle", i},
                                 {"width", size.width()},
                                 {"height", size.height()},
                                 {"before", before},
                                 {"live", live},
                                 {"immediate", immediate},
                                 {"open_cpu_ms", openCpu / 1e6},
                                 {"open_wall_ms", openWall / 1e6},
                                 {"close_cpu_ms", closeCpu / 1e6},
                                 {"close_wall_ms", closeWall / 1e6},
                                 {"prewarm_cpu_ms", prewarmCpu / 1e6},
                                 {"prewarm_wall_ms", prewarmWall / 1e6}};
        }
        // Let the autorelease pool drain and WindowServer process the retirement.
        settle(100);
        record.insert("idle", footprint());
        require(!currentFrame(widget), "hidden window retained its layer contents");
        records.append(record);
    }
    settle(500);
    const auto settled = footprint();
    const auto mappings = mappedSurfaces();
    if (!presented) {
        // Cancellation must still allow an ordinary capture. Check after measuring idle
        // memory so the verification frame and its source cannot influence the result.
        QImage image(pixels, QImage::Format_RGBA8888);
        image.fill(QColor(55, 73, 96));
        overlay.canvas()->setViewportCamera(logical.width() / 2.0, logical.height() / 2.0, 1.0);
        showOverlay(overlay, image, logical);
        waitUntil([&] { return overlay.windowHandle()->isExposed() && currentFrame(overlay); });
        checkPixels(currentFrame(overlay), image.pixelColor(0, 0));
        overlay.releaseNativeSurface();
    }
    return {{"fixture", kind},
            {"qt", qVersion()},
            {"os", QSysInfo::prettyProductName()},
            {"dpr", dpr},
            {"source_width", pixels.width()},
            {"source_height", pixels.height()},
            {"initial", initial},
            {"records", records},
            {"settled", settled},
            {"vmmap", mappings}};
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption(
        {"fixture", "overlay, unused, partial, prepared, preview or toolbar", "name", "overlay"});
    parser.addOption({"cycles", "Window lifetimes including warmup", "count", "10"});
    parser.addOption({"width", "Source width in pixels", "pixels", "3840"});
    parser.addOption({"height", "Source height in pixels", "pixels", "2160"});
    parser.process(app);
    try {
        require(QGuiApplication::platformName() == "cocoa", "requires Cocoa");
        const auto kind = parser.value("fixture");
        const auto cycles = parser.value("cycles").toInt();
        const QSize size(parser.value("width").toInt(), parser.value("height").toInt());
        require(kind == "overlay" || kind == "preview" || kind == "toolbar" || kind == "unused" ||
                    kind == "partial" || kind == "prepared",
                "unknown fixture");
        require(cycles > 0 && cycles <= 100 && !size.isEmpty() && size.width() <= 7680 &&
                    size.height() <= 4320,
                "invalid dimensions or cycles");
        selection_presentation_test::IsolatedStorage storage;
        snow_shot::presentation::styles::ThemeManager::instance();
        const auto report = run(kind, cycles, size);
        std::cout << QJsonDocument(report).toJson().constData();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
