#include "snow_shot/platform/windows/windowchrome.h"
#include "snow_shot/presentation/screenshotcapturecoordinator.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_capture.h"

#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <functional>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

#include <qt_windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

QCursor markerCursor(bool editor) {
    QPixmap pixels(24, 24);
    pixels.fill(editor ? QColor(240, 20, 30) : QColor(20, 240, 30));
    if (editor) {
        QPainter painter(&pixels);
        painter.fillRect(12, 0, 12, 24, QColor(20, 30, 240));
    }
    return QCursor(pixels, 0, 0);
}

class Surface final : public QWidget {
  public:
    explicit Surface(QWidget* parent = nullptr) : QWidget(parent) {}
    bool editor = false;
    bool chrome = false;
    std::function<void()> entered;

  protected:
    bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override {
        if (chrome && snow_shot::platform::windows::handleNativeWindowEvent(
                          findChild<QWidget*>(QStringLiteral("title")), message, result))
            return true;
        return QWidget::nativeEvent(type, message, result);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::white);
    }
    void enterEvent(QEnterEvent* event) override {
        QWidget::enterEvent(event);
        if (entered) {
            QTimer::singleShot(0, this, entered);
        }
        if (editor) {
            // A setup handshake after natural entry, never used by the refresh under test.
            QTimer::singleShot(0, this, [] { std::cout << "ENTER\n" << std::flush; });
        }
    }
    void leaveEvent(QEvent* event) override {
        QWidget::leaveEvent(event);
        if (editor) {
            QTimer::singleShot(0, this, [] { std::cout << "LEAVE\n" << std::flush; });
        }
    }
};

int runEditor(QApplication& app) {
    Surface window;
    window.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    const QRect available = app.primaryScreen()->availableGeometry();
    window.setGeometry(QRect(available.center() - QPoint(250, 180), QSize(500, 360)));
    Surface canvas(&window);
    canvas.setGeometry(40, 40, 420, 280);
    canvas.editor = true;
    canvas.setMouseTracking(true);
    canvas.setCursor(markerCursor(true));
    window.show();
    QTimer::singleShot(0, &window, [&] {
        window.repaint();
        const QPoint logical = canvas.mapTo(&window, canvas.rect().center());
        const qreal scale = window.devicePixelRatioF();
        POINT physical{qRound(logical.x() * scale), qRound(logical.y() * scale)};
        ClientToScreen(reinterpret_cast<HWND>(window.winId()), &physical);
        std::cout << "READY " << physical.x << ' ' << physical.y << '\n' << std::flush;
    });
    return app.exec();
}

HCURSOR createNativeMarkerCursor() {
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = 24;
    bitmap.bmiHeader.biHeight = -24;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &bitmap, DIB_RGB_COLORS, &pixels, nullptr, 0);
    require(color != nullptr, "native cursor bitmap creation failed");
    for (int y = 0; y < 24; ++y) {
        for (int x = 0; x < 24; ++x) {
            static_cast<DWORD*>(pixels)[y * 24 + x] = x < 12 ? 0xfff0141e : 0xff141ef0;
        }
    }
    const BYTE maskPixels[96]{};
    const HBITMAP mask = CreateBitmap(24, 24, 1, 1, maskPixels);
    ICONINFO icon{};
    icon.hbmColor = color;
    icon.hbmMask = mask;
    const HCURSOR cursor = static_cast<HCURSOR>(CreateIconIndirect(&icon));
    DeleteObject(color);
    DeleteObject(mask);
    require(cursor != nullptr, "native class cursor creation failed");
    return cursor;
}

LRESULT CALLBACK nativeEditorWindowProcedure(HWND window, UINT message, WPARAM wparam,
                                             LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    if (message == WM_PAINT && GetWindowLongPtrW(window, GWLP_USERDATA) != 0) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        const int width = client.right - client.left;
        const int brushes[] = {BLACK_BRUSH, GRAY_BRUSH, WHITE_BRUSH};
        for (int i = 0; i < 3; ++i) {
            const RECT band{client.left + width * i / 3, client.top,
                            client.left + width * (i + 1) / 3, client.bottom};
            FillRect(dc, &band, static_cast<HBRUSH>(GetStockObject(brushes[i])));
        }
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        QCoreApplication::quit();
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int runNativeEditor(QApplication& app) {
    const bool stockCrosshair = app.arguments().contains(QStringLiteral("--stock-crosshair"));
    // LoadCursorW returns a borrowed shared resource. Only the marker cursor is owned here.
    const HCURSOR cursor =
        stockCrosshair ? LoadCursorW(nullptr, IDC_CROSS) : createNativeMarkerCursor();
    require(cursor != nullptr, "native editor cursor was unavailable");
    WNDCLASSW klass{};
    klass.lpfnWndProc = nativeEditorWindowProcedure;
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.hCursor = cursor;
    klass.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    klass.lpszClassName = L"SnowRecaptureNativeEditor";
    require(RegisterClassW(&klass), "native editor class registration failed");
    const int x = GetSystemMetrics(SM_CXSCREEN) / 2;
    const int y = GetSystemMetrics(SM_CYSCREEN) / 2;
    int stockBackground = 0;
    const HWND window = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, klass.lpszClassName, L"Native cursor regression",
        (stockCrosshair ? WS_OVERLAPPEDWINDOW : WS_POPUP) | WS_VISIBLE, x - 300, y - 220, 600, 440,
        nullptr, nullptr, klass.hInstance, stockCrosshair ? &stockBackground : nullptr);
    require(window != nullptr, "native editor creation failed");
    UpdateWindow(window);
    RECT client{};
    require(GetClientRect(window, &client), "native editor client geometry was unavailable");
    POINT center{(client.right - client.left) / 2, (client.bottom - client.top) / 2};
    require(ClientToScreen(window, &center), "native editor desktop position was unavailable");
    std::cout << "READY " << center.x << ' ' << center.y << '\n' << std::flush;
    QTimer setup;
    QObject::connect(&setup, &QTimer::timeout, &app, [cursor, &setup] {
        CURSORINFO current{sizeof(CURSORINFO)};
        if (GetCursorInfo(&current) && current.hCursor == cursor) {
            setup.stop();
            std::cout << "ENTER\n" << std::flush;
        }
    });
    setup.start(10);
    const int result = app.exec();
    if (IsWindow(window)) {
        DestroyWindow(window);
    }
    UnregisterClassW(klass.lpszClassName, klass.hInstance);
    if (!stockCrosshair) {
        DestroyCursor(cursor);
    }
    return result;
}

class EditorProcess final {
  public:
    QProcess process;
    explicit EditorProcess(bool native = false, bool stockCrosshair = false) {
        QStringList arguments{native ? QStringLiteral("--native-editor")
                                     : QStringLiteral("--editor"),
                              QStringLiteral("--run-native")};
        if (stockCrosshair) {
            arguments.push_back(QStringLiteral("--stock-crosshair"));
        }
        process.start(QCoreApplication::applicationFilePath(), arguments);
        require(process.waitForStarted(5000), "editor process did not start");
    }
    ~EditorProcess() {
        process.terminate();
        if (!process.waitForFinished(1000)) {
            process.kill();
            process.waitForFinished(1000);
        }
    }
    QByteArray waitLine(const QByteArray& prefix) {
        QElapsedTimer deadline;
        deadline.start();
        while (!deadline.hasExpired(5000)) {
            while (process.canReadLine()) {
                const QByteArray line = process.readLine().trimmed();
                if (line.startsWith(prefix)) {
                    return line;
                }
            }
            process.waitForReadyRead(100);
        }
        throw std::runtime_error("editor setup handshake timed out");
    }
};

struct RestorePointer {
    POINT original{};
    RestorePointer() {
        GetCursorPos(&original);
    }
    ~RestorePointer() {
        SetCursorPos(original.x, original.y);
    }
};

// This regression is specifically about a stationary pointer. Prevent physical mouse
// input on the interactive desktop from changing the fixture while capture is pending.
struct StationaryPointer {
    RECT previous{};
    explicit StationaryPointer(const QPoint& position) {
        require(GetClipCursor(&previous), "could not save pointer confinement");
        confine(position);
    }
    void confine(const QPoint& position) {
        const RECT stationary{position.x(), position.y(), position.x() + 1, position.y() + 1};
        require(ClipCursor(&stationary), "could not keep the regression pointer stationary");
        require(SetCursorPos(position.x(), position.y()), "could not position regression pointer");
    }
    ~StationaryPointer() {
        ClipCursor(&previous);
    }
};

struct ShutdownStorage {
    ~ShutdownStorage() {
        snow_shot::storage::ApplicationStorage::instance().shutdown();
    }
};

// Move in the first posted batch after desktop handover, before CursorRefresh's
// second batch commits capture. This reproduces movement without a shape change.
class CursorHandoverObserver final : public QObject {
  public:
    explicit CursorHandoverObserver(std::function<void()> observed)
        : observed_(std::move(observed)) {
        require(active_ == nullptr, "only one handover observer may be active");
        hook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_NAMECHANGE, nullptr, cursorChanged,
                                0, 0, WINEVENT_OUTOFCONTEXT);
        require(hook_ != nullptr, "could not observe desktop cursor handover");
        active_ = this;
    }
    ~CursorHandoverObserver() override {
        UnhookWinEvent(hook_);
        active_ = nullptr;
    }

  private:
    static void CALLBACK cursorChanged(HWINEVENTHOOK hook, DWORD event, HWND, LONG object, LONG,
                                       DWORD thread, DWORD) {
        auto* observer = active_;
        if (!observer || observer->hook_ != hook || !observer->observed_ ||
            object != OBJID_CURSOR || thread == GetCurrentThreadId() ||
            (event != EVENT_OBJECT_NAMECHANGE && event != EVENT_OBJECT_SHOW &&
             event != EVENT_OBJECT_HIDE))
            return;
        QTimer::singleShot(0, observer, std::exchange(observer->observed_, {}));
    }

    inline static CursorHandoverObserver* active_ = nullptr;
    HWINEVENTHOOK hook_ = nullptr;
    std::function<void()> observed_;
};

ScreenshotCaptureResult capture(ScreenshotCaptureCoordinator& coordinator) {
    QEventLoop loop;
    ScreenshotCaptureResult result;
    bool received = false;
    const auto connection =
        QObject::connect(&coordinator, &ScreenshotCaptureCoordinator::captureFinished, &loop,
                         [&](const ScreenshotCaptureResult& value) {
                             result = value;
                             received = true;
                             loop.quit();
                         });
    ScreenshotCaptureRequest request;
    request.requestId = 1;
    request.captureCursor = true;
    request.purpose = ScreenshotCapturePurpose::Recapture;
    coordinator.captureAsync(request);
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    if (!received) {
        loop.exec();
    }
    QObject::disconnect(connection);
    require(received && result.succeeded, "real desktop capture failed or timed out");
    return result;
}

// Observe the pointer independently of the sampler's DPI and registry calculations.
// Release this duplication before the screenshot worker opens its own on the same output.
Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplicatePointerOutput(const QPoint& position) {
    using Microsoft::WRL::ComPtr;
    const HMONITOR monitor = MonitorFromPoint({position.x(), position.y()}, MONITOR_DEFAULTTONULL);
    require(monitor != nullptr, "fixture monitor was unavailable");
    ComPtr<IDXGIFactory1> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory failed");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT next = factory->EnumAdapters1(i, &adapter);
        if (next == DXGI_ERROR_NOT_FOUND)
            break;
        require(SUCCEEDED(next), "DXGI adapter enumeration failed");
        for (UINT j = 0;; ++j) {
            ComPtr<IDXGIOutput> output;
            const HRESULT result = adapter->EnumOutputs(j, &output);
            if (result == DXGI_ERROR_NOT_FOUND)
                break;
            require(SUCCEEDED(result), "DXGI output enumeration failed");
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor)
                continue;
            ComPtr<ID3D11Device> device;
            require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                                nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                                                nullptr)),
                    "fixture D3D11 device creation failed");
            ComPtr<IDXGIOutput1> desktop;
            ComPtr<IDXGIOutputDuplication> duplication;
            require(SUCCEEDED(output.As(&desktop)) &&
                        SUCCEEDED(desktop->DuplicateOutput(device.Get(), &duplication)),
                    "fixture desktop duplication failed");
            return duplication;
        }
    }
    throw std::runtime_error("fixture monitor had no DXGI output");
}

QSize stockCrosshairSize(const QPoint& position) {
    const auto duplication = duplicatePointerOutput(position);
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        DXGI_OUTDUPL_FRAME_INFO frame{};
        Microsoft::WRL::ComPtr<IDXGIResource> desktop;
        const HRESULT acquired = duplication->AcquireNextFrame(100, &frame, &desktop);
        if (acquired == DXGI_ERROR_WAIT_TIMEOUT)
            continue;
        require(SUCCEEDED(acquired), "fixture frame acquisition failed");
        const auto release = qScopeGuard([&] { duplication->ReleaseFrame(); });
        if (!frame.PointerShapeBufferSize)
            continue;
        std::vector<BYTE> pixels(frame.PointerShapeBufferSize);
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
        UINT required = 0;
        require(SUCCEEDED(duplication->GetFramePointerShape(frame.PointerShapeBufferSize,
                                                            pixels.data(), &required, &shape)),
                "fixture pointer shape was unavailable");
        // Monochrome images stack the AND and XOR planes vertically.
        const UINT height = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME
                                ? shape.Height / 2
                                : shape.Height;
        require(shape.Width > 0 && height > 0, "fixture pointer shape was empty");
        return {static_cast<int>(shape.Width), static_cast<int>(height)};
    }
    throw std::runtime_error("DXGI did not expose a separate pointer for the fixture");
}

QImage scaledStockCrosshair(const QSize& size, QPoint& hotspot) {
    SnowCaptureCursorImageView view{};
    require(snow_capture_crosshair_cursor_image(&view) != 0,
            "shared Snow Shot crosshair artwork was unavailable");
    const auto width = static_cast<uint32_t>(size.width());
    const auto height = static_cast<uint32_t>(size.height());
    QImage image(size, QImage::Format_RGBA8888);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t sourceX = x * view.width / width;
            const uint32_t sourceY = y * view.height / height;
            const size_t offset = (static_cast<size_t>(sourceY) * view.width + sourceX) * 4;
            const uint8_t* pixel = view.rgba + offset;
            image.setPixelColor(static_cast<int>(x), static_cast<int>(y),
                                QColor(pixel[0], pixel[1], pixel[2], pixel[3]));
        }
    }
    hotspot = QPoint(static_cast<int>(std::min(
                         width - 1, (view.hotspot_x * width + view.width - 1) / view.width)),
                     static_cast<int>(std::min(
                         height - 1, (view.hotspot_y * height + view.height - 1) / view.height)));
    return image;
}

bool verifyCursor(const ScreenshotCaptureResult& result, const QPoint& position,
                  const QString& artifact, bool editorCursor = true, QSize stockSize = {}) {
    for (const auto& display : result.displays) {
        if (!display.physicalRect.contains(position)) {
            continue;
        }
        const QPoint local = position - display.physicalRect.topLeft();
        const QRect cropRect = stockSize.isValid() && editorCursor
                                   ? display.cursorPixelRect
                                   : QRect(local - QPoint(8, 8), QSize(96, 96));
        QImage crop = display.image.copy(cropRect);
        require(result.cursorAvailable && !display.cursorPatch.isNull(),
                "normal capture must retain a separate cursor patch");
        QPainter painter(&crop);
        painter.drawImage(display.cursorPixelRect.topLeft() - cropRect.topLeft(),
                          display.cursorPatch);
        painter.end();
        require(crop.save(artifact), "could not save cursor evidence");
        if (stockSize.isValid() && editorCursor) {
            QPoint hotspot;
            const QImage artwork = scaledStockCrosshair(stockSize, hotspot);
            const QRect expectedRect =
                QRect(local - hotspot, stockSize).intersected(display.image.rect());
            if (display.cursorPixelRect != expectedRect) {
                return false;
            }
            QImage expected =
                display.image.copy(expectedRect).convertToFormat(QImage::Format_RGBA8888);
            QPainter expectedPainter(&expected);
            expectedPainter.drawImage(local - hotspot - expectedRect.topLeft(), artwork);
            expectedPainter.end();
            const bool matched =
                display.cursorPatch.convertToFormat(QImage::Format_RGBA8888) == expected;
            std::cout << artifact.toStdString() << " backend=" << static_cast<int>(display.backend)
                      << " stock_size=" << stockSize.width() << 'x' << stockSize.height()
                      << " normalized_hotspot=" << hotspot.x() << ',' << hotspot.y()
                      << " custom_pixels=" << matched << '\n';
            return matched;
        }
        int red = 0;
        int blue = 0;
        int green = 0;
        for (int y = 0; y < crop.height(); ++y) {
            for (int x = 0; x < crop.width(); ++x) {
                const QColor color = crop.pixelColor(x, y);
                red += color.red() > 180 && color.green() < 80 && color.blue() < 80;
                blue += color.blue() > 180 && color.red() < 80 && color.green() < 80;
                green += color.green() > 180 && color.red() < 80 && color.blue() < 80;
            }
        }
        std::cout << artifact.toStdString() << " backend=" << static_cast<int>(display.backend)
                  << " red=" << red << " blue=" << blue << " overlay_green=" << green << '\n';
        return editorCursor ? red >= 100 && blue >= 100 && green == 0
                            : green >= 100 && red == 0 && blue == 0;
    }
    throw std::runtime_error("cursor monitor was absent from capture result");
}

void runRecapture(QApplication& app) {
    using namespace snow_shot::platform::windows;
    QTemporaryDir settings;
    require(settings.isValid(), "could not create isolated settings");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    static_cast<void>(storage.initialize({settings.filePath(QStringLiteral("bin")),
                                          settings.filePath(QStringLiteral("data")), 60000}));
    ShutdownStorage shutdownStorage;
    require(snow_shot::storage::ScreenshotSettings().setApiMode(QStringLiteral("dxgi")),
            "could not select DXGI");
    RestorePointer restorePointer;
    const QPoint outside = app.primaryScreen()->availableGeometry().topLeft() + QPoint(5, 5);
    SetCursorPos(outside.x(), outside.y());
    const bool stockCrosshair = app.arguments().contains(QStringLiteral("--stock-crosshair"));
    const bool native =
        stockCrosshair || app.arguments().contains(QStringLiteral("--native-target"));
    EditorProcess editor(native, stockCrosshair);
    const auto ready = editor.waitLine("READY ").split(' ');
    require(ready.size() == 3, "invalid editor geometry");
    const QPoint point(ready[1].toInt(), ready[2].toInt());
    StationaryPointer stationaryPointer(point);
    SetCursorPos(point.x(), point.y());
    editor.waitLine("ENTER");
    const QSize stockSize = stockCrosshair ? stockCrosshairSize(point) : QSize{};

    const QString artifacts = QDir::current().absoluteFilePath(
        stockCrosshair ? QStringLiteral("cursor-e2e-evidence/stock-crosshair")
                       : QStringLiteral("cursor-e2e-evidence"));
    require(QDir().mkpath(artifacts), "could not create evidence directory");
    ScreenshotCaptureCoordinator coordinator;
    require(verifyCursor(capture(coordinator), point, artifacts + QStringLiteral("/natural.png"),
                         true, stockSize),
            "setup failed: natural mouse entry did not capture the editor cursor");
    // Leave the editor's child canvas before covering it. Recapture must resolve the child
    // cursor again, rather than accidentally reusing the target's previously cached shape.
    const int parentOffset = qRound(220 * app.primaryScreen()->devicePixelRatio());
    if (!native) {
        stationaryPointer.confine(point + QPoint(parentOffset, 0));
        editor.waitLine("LEAVE");
    }

    Surface overlay;
    overlay.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    overlay.setAttribute(Qt::WA_TranslucentBackground);
    overlay.setGeometry(app.primaryScreen()->geometry());
    overlay.setCursor(markerCursor(false));
    QEventLoop overlayEntry;
    bool enteredOverlay = false;
    overlay.entered = [&] {
        enteredOverlay = true;
        overlayEntry.quit();
    };
    overlay.show();
    overlay.repaint();
    stationaryPointer.confine(point);
    QTimer::singleShot(5000, &overlayEntry, &QEventLoop::quit);
    if (!enteredOverlay) {
        overlayEntry.exec();
    }
    overlay.entered = {};
    require(enteredOverlay && flushWindowComposition(),
            "overlay did not receive native mouse entry");
    // Showing a HWND does not establish input ownership. Verify the stale overlay cursor
    // is actually present before testing the handover to the editor (as in a live session).
    require(verifyCursor(capture(coordinator), point, artifacts + QStringLiteral("/overlay.png"),
                         false),
            "setup failed: overlay cursor was not established before recapture");
    POINT nativePoint{point.x(), point.y()};
    require(WindowFromPoint(nativePoint) == reinterpret_cast<HWND>(overlay.winId()),
            "overlay did not intercept native input before recapture");
    const bool moveAfterHandover =
        app.arguments().contains(QStringLiteral("--move-after-handover"));
    bool movedAfterHandover = false;
    std::unique_ptr<CursorHandoverObserver> handoverObserver;
    if (moveAfterHandover) {
        handoverObserver = std::make_unique<CursorHandoverObserver>([&] {
            stationaryPointer.confine(point + QPoint(3, 0));
            movedAfterHandover = true;
        });
    }
    CursorRefresh refresh(&app);
    if (app.arguments().contains(QStringLiteral("--hide-overlay"))) {
        overlay.hide();
        editor.waitLine("ENTER");
        QCoreApplication::processEvents();
        require(flushWindowComposition(), "hidden overlay composition did not complete");
    } else {
        require(setWindowExcludedFromCapture(&overlay, true), "capture exclusion was unavailable");
        require(setWindowInputTransparent(&overlay, true).has_value(),
                "pass-through was unavailable");
    }
    QEventLoop refreshLoop;
    bool refreshed = false;
    bool completed = false;
    QPoint capturePoint = point;
    ScreenshotCaptureResult result;
    bool laterCursorChanged = false;
    refresh.refresh([&](bool ready) {
        refreshed = ready;
        if (ready) {
            POINT capturedPosition{};
            GetCursorPos(&capturedPosition);
            capturePoint = QPoint(capturedPosition.x, capturedPosition.y);
            if (app.arguments().contains(QStringLiteral("--change-after-ready"))) {
                QTimer::singleShot(0, &refreshLoop, [&] {
                    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                    laterCursorChanged = true;
                });
            }
            // Match the controller: snapshot in the readiness callback, before yielding
            // to later mouse/cursor changes while the capture worker is running.
            result = capture(coordinator);
        }
        completed = true;
        refreshLoop.quit();
    });
    if (app.arguments().contains(QStringLiteral("--move-during-refresh"))) {
        QTimer::singleShot(0, &refreshLoop,
                           [&] { stationaryPointer.confine(point + QPoint(3, 0)); });
    }
    if (!completed) {
        refreshLoop.exec();
    }
    if (!refreshed) {
        const auto diagnostic = capture(coordinator);
        static_cast<void>(verifyCursor(
            diagnostic, point, artifacts + QStringLiteral("/timeout.png"), true, stockSize));
    }
    require(refreshed, "native cursor readiness failed");
    require(!moveAfterHandover || (movedAfterHandover && capturePoint == point + QPoint(3, 0)),
            "handover movement must occur before sampling the current cursor");
    if (moveAfterHandover) {
        bool cursorAtCurrentPoint = false;
        for (const auto& display : result.displays) {
            QPoint hotspot;
            if (stockCrosshair && !display.cursorPatch.isNull()) {
                static_cast<void>(scaledStockCrosshair(stockSize, hotspot));
            }
            cursorAtCurrentPoint |=
                !display.cursorPatch.isNull() &&
                display.physicalRect.topLeft() + display.cursorPixelRect.topLeft() + hotspot ==
                    capturePoint;
        }
        require(cursorAtCurrentPoint,
                "cursor pixels must use the acquired position after movement");
    }
    require(!app.arguments().contains(QStringLiteral("--change-after-ready")) || laterCursorChanged,
            "snapshot fixture must change the live cursor during capture");
    const bool correct = verifyCursor(
        result, capturePoint, artifacts + QStringLiteral("/recapture.png"), true, stockSize);
    require(correct, "REGRESSION: re-capture did not capture the other process's editor cursor");

    QEventLoop restoredEntry;
    bool restored = false;
    overlay.entered = [&] {
        restored = true;
        restoredEntry.quit();
    };
    require(setWindowInputTransparent(&overlay, false).has_value(),
            "overlay input restoration failed");
    require(setWindowExcludedFromCapture(&overlay, false), "capture exclusion restoration failed");
    overlay.show();
    require(refreshCursorUnderPointer(), "restored overlay mouse routing failed");
    QTimer::singleShot(5000, &restoredEntry, &QEventLoop::quit);
    if (!restored) {
        restoredEntry.exec();
    }
    overlay.entered = {};
    require(restored && flushWindowComposition(), "restored overlay did not receive mouse entry");
    require(verifyCursor(capture(coordinator), capturePoint,
                         artifacts + QStringLiteral("/restored.png"), false),
            "restoring input did not restore the overlay cursor");
    overlay.hide();
    coordinator.shutdown();
}

void waitForEntry(Surface& surface, const std::function<void()>& route) {
    QEventLoop loop;
    bool entered = false;
    surface.entered = [&] {
        entered = true;
        loop.quit();
    };
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    route();
    if (!entered)
        loop.exec();
    surface.entered = {};
    require(entered, "fixture did not receive native mouse entry");
}

void runSameThreadRecapture(QApplication& app) {
    using namespace snow_shot::platform::windows;
    RestorePointer restorePointer;
    StationaryPointer stationary(app.primaryScreen()->availableGeometry().topLeft() + QPoint(5, 5));
    const bool sameCursor = app.arguments().contains(QStringLiteral("--same-cursor"));
    const bool nonClient = app.arguments().contains(QStringLiteral("--nonclient"));
    const bool hideOverlay = app.arguments().contains(QStringLiteral("--hide-overlay"));
    Surface target;
    target.chrome = true;
    QWidget title(&target);
    title.setObjectName(QStringLiteral("title"));
    title.setGeometry(0, 0, 300, 40);
    target.setGeometry(app.primaryScreen()->availableGeometry().adjusted(100, 100, -100, -100));
    target.setCursor(Qt::ArrowCursor);
    QWidget content(&target);
    content.setGeometry(80, 80, 220, 100);
    content.setCursor(sameCursor ? Qt::ArrowCursor : Qt::IBeamCursor);
    target.show();
    setupDwmShadow(&target);
    Surface overlay;
    overlay.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    overlay.setAttribute(Qt::WA_TranslucentBackground);
    overlay.setGeometry(target.geometry());
    QPushButton button(QStringLiteral("Recapture"), &overlay);
    button.setGeometry(100, nonClient ? 5 : 100, 160, nonClient ? 30 : 50);
    overlay.show();
    overlay.repaint();
    SetForegroundWindow(reinterpret_cast<HWND>(overlay.winId()));
    const QPoint logical = button.mapTo(&overlay, button.rect().center());
    POINT position{qRound(logical.x() * overlay.devicePixelRatioF()),
                   qRound(logical.y() * overlay.devicePixelRatioF())};
    ClientToScreen(reinterpret_cast<HWND>(overlay.winId()), &position);
    waitForEntry(overlay, [&] { stationary.confine(QPoint(position.x, position.y)); });
    const HCURSOR expected = LoadCursorW(nullptr, sameCursor || nonClient ? IDC_ARROW : IDC_IBEAM);
    for (int iteration = 0; iteration < 3; ++iteration) {
        // Move between clicks to avoid turning successive recaptures into a native
        // double-click. Keep the pointer stationary throughout each handover.
        stationary.confine(QPoint(position.x + iteration * 12, position.y));
        QEventLoop loop;
        bool completed = false;
        bool succeeded = false;
        bool correctCursor = false;
        std::unique_ptr<CursorRefresh> refresh;
        const auto connection = QObject::connect(&button, &QPushButton::clicked, &loop, [&] {
            button.setEnabled(false);
            refresh = std::make_unique<CursorRefresh>(&app);
            if (hideOverlay) {
                overlay.hide();
                require(flushWindowComposition(), "hidden overlay composition failed");
            } else {
                require(setWindowExcludedFromCapture(&overlay, true), "capture exclusion failed");
                require(setWindowInputTransparent(&overlay, true).has_value(),
                        "transparency failed");
            }
            refresh->refresh([&](bool ready) {
                succeeded = ready;
                CURSORINFO current{sizeof(CURSORINFO)};
                correctCursor = GetCursorInfo(&current) && current.hCursor == expected;
                completed = true;
                loop.quit();
            });
        });
        INPUT clicks[2]{};
        clicks[0].type = INPUT_MOUSE;
        clicks[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        clicks[1].type = INPUT_MOUSE;
        clicks[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        require(SendInput(2, clicks, sizeof(INPUT)) == 2, "could not click recapture");
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();
        QObject::disconnect(connection);
        require(completed && succeeded, "same-thread mouse recapture cursor preparation failed");
        require(correctCursor, "capture readiness must include the underlying widget's cursor");
        refresh.reset();

        // The window already owns the pointer and Qt has cached its cursor. Another
        // stationary refresh must preserve it and complete without requiring a change.
        CursorRefresh unchanged(&app);
        completed = false;
        unchanged.refresh([&](bool ready) {
            CURSORINFO current{sizeof(CURSORINFO)};
            succeeded = ready && GetCursorInfo(&current) && current.hCursor == expected;
            completed = true;
            loop.quit();
        });
        if (!completed)
            loop.exec();
        require(succeeded, "unchanged same-thread cursors must remain ready for capture");

        button.setEnabled(true);
        waitForEntry(overlay, [&] {
            if (hideOverlay) {
                overlay.show();
            } else {
                require(setWindowInputTransparent(&overlay, false).has_value(),
                        "overlay input restoration failed");
                require(setWindowExcludedFromCapture(&overlay, false),
                        "capture exclusion restoration failed");
            }
            require(refreshCursorUnderPointer(), "restored overlay mouse routing failed");
        });
    }
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        require(app.arguments().contains(QStringLiteral("--run-native")), "pass --run-native");
        if (app.arguments().contains(QStringLiteral("--editor"))) {
            return runEditor(app);
        }
        if (app.arguments().contains(QStringLiteral("--native-editor"))) {
            return runNativeEditor(app);
        }
        if (app.arguments().contains(QStringLiteral("--same-thread"))) {
            runSameThreadRecapture(app);
            return 0;
        }
        runRecapture(app);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
