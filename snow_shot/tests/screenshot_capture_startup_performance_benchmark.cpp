#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QVector>
#include <QStringList>

#include <Windows.h>
#include <UIAutomation.h>
#include <dwmapi.h>
#include <objbase.h>
#include <psapi.h>

#include "screenshot_capture_desktop_probe.h"
#include "screenshot_capture_reveal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <cwchar>

namespace {
using namespace std::chrono_literals;
using namespace capture_startup;

template <typename T> class ComPtr final {
  public:
    ComPtr() = default;
    ComPtr(ComPtr&& other) noexcept : m_value(other.m_value) {
        other.m_value = nullptr;
    }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset(other.m_value);
            other.m_value = nullptr;
        }
        return *this;
    }
    ~ComPtr() {
        reset();
    }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    T* get() const {
        return m_value;
    }
    T** put() {
        reset();
        return &m_value;
    }
    void reset(T* value = nullptr) {
        if (m_value) {
            m_value->Release();
            m_value = value;
        }
    }

  private:
    T* m_value = nullptr;
};

class ScopedCom final {
  public:
    ScopedCom() : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ScopedCom() {
        if (SUCCEEDED(m_result))
            CoUninitialize();
    }
    HRESULT result() const {
        return m_result;
    }

  private:
    HRESULT m_result;
};

class ChildProcess final {
  public:
    ~ChildProcess() {
        stop();
    }
    bool start(const QString& executable) {
        std::wstring path = executable.toStdWString();
        std::wstring command =
            L"\"" + path + L"\" --show-main-window --e2e-allow-overlay-capture --e2e-instance-id=" +
            std::to_wstring(GetCurrentProcessId());
        std::vector<wchar_t> commandLine(command.begin(), command.end());
        commandLine.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(path.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            nullptr, &startup, &process))
            return false;
        CloseHandle(process.hThread);
        m_process = process.hProcess;
        m_pid = process.dwProcessId;
        return true;
    }
    DWORD pid() const {
        return m_pid;
    }
    bool alive() const {
        return m_process && WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT;
    }
    DWORD exitCode() const {
        DWORD code = 0;
        if (m_process)
            GetExitCodeProcess(m_process, &code);
        return code;
    }
    qint64 workingSetBytes(bool peak) const {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (!m_process ||
            !GetProcessMemoryInfo(m_process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                  sizeof(counters))) {
            return 0;
        }
        return static_cast<qint64>(peak ? counters.PeakWorkingSetSize : counters.WorkingSetSize);
    }
    void stop() {
        if (!m_process)
            return;
        if (alive()) {
            TerminateProcess(m_process, 1);
            WaitForSingleObject(m_process, 5000);
        }
        CloseHandle(m_process);
        m_process = nullptr;
    }

  private:
    HANDLE m_process = nullptr;
    DWORD m_pid = 0;
};

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

ComPtr<IUIAutomation> createAutomation() {
    ComPtr<IUIAutomation> automation;
    require(SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(automation.put()))),
            "UI Automation initialization failed");
    return automation;
}

ComPtr<IUIAutomationElement> findByAutomationIdSuffix(IUIAutomation& automation, DWORD pid,
                                                      const wchar_t* suffix) {
    ComPtr<IUIAutomationElement> root;
    if (FAILED(automation.GetRootElement(root.put())))
        return {};
    VARIANT value{};
    value.vt = VT_I4;
    value.lVal = static_cast<LONG>(pid);
    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation.CreatePropertyCondition(UIA_ProcessIdPropertyId, value, condition.put())))
        return {};
    ComPtr<IUIAutomationElementArray> elements;
    if (FAILED(root.get()->FindAll(TreeScope_Descendants, condition.get(), elements.put())))
        return {};
    int length = 0;
    elements.get()->get_Length(&length);
    for (int i = 0; i < length; ++i) {
        ComPtr<IUIAutomationElement> element;
        if (FAILED(elements.get()->GetElement(i, element.put())))
            continue;
        BSTR id = nullptr;
        if (FAILED(element.get()->get_CurrentAutomationId(&id)))
            continue;
        const bool match = id != nullptr && wcsstr(id, suffix) != nullptr;
        SysFreeString(id);
        if (match)
            return element;
    }
    return {};
}

// Drains this thread's message queue while sleeping. The reveal probe fixture
// window is owned by this thread; Windows flags it unresponsive and DWM drops
// it from composition unless its queue keeps draining.
void pumpMessagesFor(int milliseconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    MSG message{};
    while (std::chrono::steady_clock::now() < deadline) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        std::this_thread::sleep_for(1ms);
    }
}

template <typename Finder> ComPtr<IUIAutomationElement> waitFor(Finder finder, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = finder();
        if (result.get() != nullptr)
            return result;
        pumpMessagesFor(25);
    }
    return {};
}

bool invoke(IUIAutomationElement& element) {
    ComPtr<IUIAutomationInvokePattern> pattern;
    if (SUCCEEDED(element.GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(pattern.put()))))
        return SUCCEEDED(pattern.get()->Invoke());
    return false;
}

void dismissWithRightClick() {
    INPUT buttons[2]{};
    buttons[0].type = buttons[1].type = INPUT_MOUSE;
    buttons[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    buttons[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    require(SendInput(2, buttons, sizeof(INPUT)) == 2, "could not dismiss the screenshot");
}

bool probeColorNear(COLORREF actual, COLORREF expected, int tolerance = 24) {
    return std::abs(static_cast<int>(GetRValue(actual)) - static_cast<int>(GetRValue(expected))) <=
               tolerance &&
           std::abs(static_cast<int>(GetGValue(actual)) - static_cast<int>(GetGValue(expected))) <=
               tolerance &&
           std::abs(static_cast<int>(GetBValue(actual)) - static_cast<int>(GetBValue(expected))) <=
               tolerance;
}

QString probeColorName(COLORREF color) {
    return QStringLiteral("rgb(%1,%2,%3)")
        .arg(static_cast<int>(GetRValue(color)))
        .arg(static_cast<int>(GetGValue(color)))
        .arg(static_cast<int>(GetBValue(color)));
}

// The two topmost windows supply distinct captured pixels inside and outside the
// selection. Alternating their colors exposes a stale image on either side.
class RevealProbeFixture final {
  public:
    explicit RevealProbeFixture(const RECT& workArea)
        : m_center{(workArea.left + workArea.right) / 2, (workArea.top + workArea.bottom) / 2} {
        require(workArea.right - workArea.left >= 800 && workArea.bottom - workArea.top >= 450,
                "the fixture requires a work area of at least 800 by 450 physical pixels");
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = &paint;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"SnowShotRevealProbeFixture";
        require(RegisterClassExW(&windowClass) != 0,
                "could not register the reveal probe fixture class");
        m_target = createWindow(m_center.x - 180, m_center.y - 120, 360, 240,
                                L"Snow Shot selection target");
        m_outside = createWindow(m_center.x - 375, m_center.y - 80, 160, 160,
                                 L"Snow Shot background probe");
        setVerificationColors();
    }

    ~RevealProbeFixture() {
        DestroyWindow(m_outside);
        DestroyWindow(m_target);
        UnregisterClassW(L"SnowShotRevealProbeFixture", GetModuleHandleW(nullptr));
    }

    [[nodiscard]] POINT cursor() const {
        return m_center;
    }

    [[nodiscard]] UINT dpi() const {
        return GetDpiForWindow(m_target);
    }

    [[nodiscard]] ProbePoints points() const {
        // A manual or timed-out frame can show the picker below the cursor.
        return {{{m_center.x - 120, m_center.y - 65},
                 {m_center.x + 120, m_center.y - 65},
                 {m_center.x - 330, m_center.y - 45},
                 {m_center.x - 260, m_center.y + 45}}};
    }

    ProbePixels setCaptureColors(int captureIndex) {
        const bool odd = captureIndex % 2 != 0;
        return setColors(odd ? RGB(14, 205, 68) : RGB(226, 25, 126),
                         odd ? RGB(220, 46, 20) : RGB(29, 140, 232));
    }

    ProbePixels setVerificationColors() {
        return setColors(RGB(40, 63, 251), RGB(104, 230, 20));
    }

  private:
    static LRESULT CALLBACK paint(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message != WM_PAINT)
            return DefWindowProcW(window, message, wparam, lparam);
        PAINTSTRUCT painting{};
        const HDC dc = BeginPaint(window, &painting);
        SetDCBrushColor(dc, static_cast<COLORREF>(GetWindowLongPtrW(window, GWLP_USERDATA)));
        FillRect(dc, &painting.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(window, &painting);
        return 0;
    }

    static HWND createWindow(int x, int y, int width, int height, const wchar_t* title) {
        const HWND window = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"SnowShotRevealProbeFixture", title, WS_POPUP, x, y,
            width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(window != nullptr, "could not create the desktop probe window");
        ShowWindow(window, SW_SHOWNOACTIVATE);
        return window;
    }

    static void setColor(HWND window, COLORREF color) {
        SetWindowLongPtrW(window, GWLP_USERDATA, color);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }

    ProbePixels setColors(COLORREF target, COLORREF outside) {
        setColor(m_target, target);
        setColor(m_outside, outside);
        return {target, target, outside, outside};
    }

    POINT m_center;
    HWND m_target = nullptr;
    HWND m_outside = nullptr;
};

struct Monitor {
    HMONITOR handle;
    RECT bounds;
    RECT workArea;
    DWORD refreshRate;
};

QVector<Monitor> monitors() {
    QVector<Monitor> result;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(monitor, reinterpret_cast<LPMONITORINFO>(&info)))
                return TRUE;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            const DWORD refreshRate =
                EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode, 0)
                    ? mode.dmDisplayFrequency
                    : 0;
            static_cast<QVector<Monitor>*>(reinterpret_cast<void*>(data))
                ->push_back({monitor, info.rcMonitor, info.rcWork, refreshRate});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}

ProbePixels screenPixels(const ProbePoints& points) {
    const HDC screen = GetDC(nullptr);
    require(screen != nullptr, "could not access the desktop DC");
    ProbePixels pixels{};
    for (std::size_t i = 0; i < points.size(); ++i)
        pixels[i] = GetPixel(screen, points[i].x, points[i].y);
    ReleaseDC(nullptr, screen);
    require(std::none_of(pixels.begin(), pixels.end(),
                         [](COLORREF pixel) { return pixel == CLR_INVALID; }),
            "could not read the desktop probe pixels");
    return pixels;
}

bool pixelsNear(const ProbePixels& actual, const ProbePixels& expected, int tolerance = 10) {
    return std::equal(actual.begin(), actual.end(), expected.begin(),
                      [tolerance](auto a, auto b) { return probeColorNear(a, b, tolerance); });
}

COLORREF dimmed(COLORREF pixel) {
    // The fixture uses the default #00000080 screenshot selection mask.
    return RGB(GetRValue(pixel) / 2, GetGValue(pixel) / 2, GetBValue(pixel) / 2);
}

ProbePixels expectedOverlayPixels(ProbePixels live, bool smartSelection) {
    for (std::size_t i = smartSelection ? 2 : 0; i < live.size(); ++i)
        live[i] = dimmed(live[i]);
    return live;
}

// DuplicateOutput may deliver linear values scaled by Windows' SDR white level
// on an HDR monitor. Match the monitor by GDI source name, outside the timed path.
double desktopWhiteScale(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    UINT32 paths = 0;
    UINT32 modes = 0;
    if (!GetMonitorInfoW(monitor, reinterpret_cast<LPMONITORINFO>(&info)) ||
        GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS)
        return 1.0;
    std::vector<DISPLAYCONFIG_PATH_INFO> pathList(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modeList(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, pathList.data(), &modes, modeList.data(),
                           nullptr) != ERROR_SUCCESS)
        return 1.0;
    for (UINT32 i = 0; i < paths; ++i) {
        const auto& path = pathList[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
            std::wcscmp(name.viewGdiDeviceName, info.szDevice) != 0)
            continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white),
                        path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel)
            return white.SDRWhiteLevel / 1000.0;
    }
    return 1.0;
}

ProbePixels desktopPixels(ProbePixels srgb, bool linear, double scale = 1.0) {
    if (!linear)
        return srgb;
    const auto channel = [scale](std::uint8_t byte) {
        const double value = byte / 255.0;
        const double linearValue =
            value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        return qRound(255.0 * std::min(1.0, scale * linearValue));
    };
    for (auto& pixel : srgb) {
        pixel =
            RGB(channel(GetRValue(pixel)), channel(GetGValue(pixel)), channel(GetBValue(pixel)));
    }
    return srgb;
}

struct RevealPixels {
    ProbePixels masked;
    ProbePixels selected;

    [[nodiscard]] OverlayFrame classify(const ProbePixels& pixels) const {
        if (pixelsNear(pixels, selected))
            return OverlayFrame::Selected;
        if (pixelsNear(pixels, masked))
            return OverlayFrame::Masked;
        return OverlayFrame::Invalid;
    }
};

struct RevealResult {
    OverlayFrame first;
    bool frozen;
    bool lateSelection;
    bool firstFrameOk;
};

RevealResult checkReveal(const RevealExpectation& expectation, const RevealPixels& expected,
                         const DesktopFrame& first, const ProbePixels& settled,
                         const ProbePixels& settledSrgb, const RevealPixels& expectedSrgb,
                         double scale) {
    const auto initial = expected.classify(first.pixels);
    const auto finalFrame = expected.classify(settled);
    const bool lateSelection = expectation.allowsChange(initial, finalFrame);
    // HDR output can clip highlights. Verify the unscaled colors of the observed final mask.
    const bool colorsOk = scale <= 1.0 || expectedSrgb.classify(settledSrgb) == finalFrame;
    const bool unchanged = initial != OverlayFrame::Invalid && initial == finalFrame &&
                           pixelsNear(settled, first.pixels);
    const bool frozen = colorsOk && (lateSelection || unchanged);
    return {initial, frozen, lateSelection,
            first.accumulatedFrames == 1 && expectation.acceptsFirst(initial) && frozen};
}

QJsonArray reportPixels(const ProbePixels& pixels) {
    QJsonArray values;
    for (const auto pixel : pixels)
        values.append(probeColorName(pixel));
    return values;
}

template <typename Predicate>
DesktopFrame waitForDesktopFrame(DesktopProbe& desktop, std::int64_t after, int timeoutMs,
                                 Predicate matches) {
    const std::unique_ptr<void, decltype(&CloseHandle)> ready(
        CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    require(ready != nullptr, "could not create a desktop observer event");
    DesktopFrame result;
    std::exception_ptr error;
    // Keep the fixture's HWND owner responsive to the app's native accessibility queries
    // while DXGI waits for the next display frame.
    std::jthread observer([&] {
        try {
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                const DesktopFrame frame = desktop.nextFrame(4);
                if (frame.presentCounter > after && matches(frame.pixels)) {
                    result = frame;
                    break;
                }
            }
        } catch (...) {
            error = std::current_exception();
        }
        SetEvent(ready.get());
    });
    const HANDLE waitHandle = ready.get();
    MSG message{};
    for (;;) {
        const DWORD state =
            MsgWaitForMultipleObjectsEx(1, &waitHandle, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (state == WAIT_OBJECT_0)
            break;
        require(state == WAIT_OBJECT_0 + 1, "desktop observer message wait failed");
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    observer.join();
    if (error)
        std::rethrow_exception(error);
    require(result.presentCounter != 0, "timed out waiting for a composed desktop change");
    return result;
}

void triggerShortcut() {
    INPUT key[2]{};
    key[0].type = key[1].type = INPUT_KEYBOARD;
    key[0].ki.wVk = key[1].ki.wVk = VK_F22;
    key[1].ki.dwFlags = KEYEVENTF_KEYUP;
    require(SendInput(2, key, sizeof(INPUT)) == 2, "could not send the screenshot shortcut");
}

qint64 idleWorkingSet(ChildProcess& child) {
    std::array<qint64, 3> samples{};
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (i != 0)
            pumpMessagesFor(100);
        samples[i] = child.workingSetBytes(false);
    }
    std::sort(samples.begin(), samples.end());
    require(samples.front() > 0, "could not read the application working set");
    return samples[1];
}

bool revealPaintOrderValid(const QJsonObject& record) {
    const qint64 displaysApplied = milestoneNs(record, QStringLiteral("capture.displays_applied"));
    const qint64 selectionReady = milestoneNs(record, QStringLiteral("selector.initial_resolved"));
    const qint64 expired = milestoneNs(record, QStringLiteral("selector.initial_wait_expired"));
    const qint64 revealBegin = milestoneNs(record, QStringLiteral("presentation.reveal_begin"));
    const qint64 paintBegin =
        milestoneNs(record, QStringLiteral("presentation.window.canvas.paint_begin"));
    const qint64 paintEnd =
        milestoneNs(record, QStringLiteral("presentation.window.canvas.paint_end"));
    const qint64 opacityRestored =
        milestoneNs(record, QStringLiteral("presentation.window.opacity_restored"));
    const qint64 composited = milestoneNs(record, QStringLiteral("presentation.composited"));
    return displaysApplied > 0 && displaysApplied <= revealBegin && selectionReady <= revealBegin &&
           (expired == 0 || selectionWaitExpired(record)) && revealBegin <= paintBegin &&
           paintBegin <= paintEnd && paintEnd <= opacityRestored && opacityRestored <= composited;
}

qint64 spanNs(const QJsonObject& record, const QString& name) {
    return record.value(QStringLiteral("spans_ns")).toObject().value(name).toInteger();
}

double asMilliseconds(double nanoseconds) {
    return nanoseconds / 1e6;
}

struct MetricSource {
    QString name;
    std::function<qint64(const QJsonObject&)> valueNs;
};

QVector<MetricSource> derivedMetrics() {
    const auto milestone = [](const char* name) {
        const QString key = QString::fromLatin1(name);
        return [key](const QJsonObject& record) { return milestoneNs(record, key); };
    };
    const auto interval = [](const char* beginName, const char* endName) {
        const QString beginKey = QString::fromLatin1(beginName);
        const QString endKey = QString::fromLatin1(endName);
        return [beginKey, endKey](const QJsonObject& record) {
            const qint64 begin = milestoneNs(record, beginKey);
            const qint64 end = milestoneNs(record, endKey);
            return begin > 0 && end >= begin ? end - begin : 0;
        };
    };
    const auto span = [](const char* name) {
        const QString key = QString::fromLatin1(name);
        return [key](const QJsonObject& record) { return spanNs(record, key); };
    };
    return {
        {QStringLiteral("end_to_end"),
         [](const QJsonObject& record) {
             return record.value(QStringLiteral("trigger_to_first_frame_ns")).toInteger();
         }},
        {QStringLiteral("workflow_to_dwm_flush"),
         [](const QJsonObject& record) {
             return record.value(QStringLiteral("end_to_end_ns")).toInteger();
         }},
        {QStringLiteral("capture_image_acquired_native"), milestone("capture.native_returned")},
        {QStringLiteral("capture_image_applied"), milestone("capture.displays_applied")},
        {QStringLiteral("capture_worker_dispatch"), milestone("capture.worker_entry")},
        {QStringLiteral("capture_ui_marshalling"),
         interval("capture.native_returned", "capture.ui_finish_entry")},
        {QStringLiteral("capture_native_ffi"), span("capture.native_ffi")},
        {QStringLiteral("smart_selection_first_result"), milestone("selector.initial_resolved")},
        {QStringLiteral("selector_refresh_latency"),
         interval("selector.refresh_dispatched", "selector.refresh_finished")},
        {QStringLiteral("selector_hit_test_latency"),
         interval("selector.hit_test_dispatched", "selector.hit_test_finished")},
        {QStringLiteral("selector_service_create"), span("selector.service_create")},
        {QStringLiteral("reveal_span"),
         interval("presentation.reveal_begin", "presentation.composited")},
        {QStringLiteral("native_to_composited"),
         interval("capture.native_returned", "presentation.composited")},
        {QStringLiteral("overlay_sync_reveal_total"), span("presentation.window.sync_reveal")},
        {QStringLiteral("overlay_surface_commit"), span("presentation.window.surface_commit")},
        {QStringLiteral("overlay_show"), span("presentation.window.show")},
        {QStringLiteral("overlay_surface_warm"), span("presentation.window.surface_warm")},
        {QStringLiteral("overlay_surface_warmed"), milestone("presentation.window.surface_warmed")},
        {QStringLiteral("overlay_surface_warm_after_dispatch"),
         interval("capture.async_dispatched", "presentation.surface_warmed")},
        {QStringLiteral("overlay_canvas_paint"), span("presentation.window.canvas.paint_event")},
        {QStringLiteral("overlay_opacity_restore"), span("presentation.window.opacity_restore")},
    };
}

QJsonObject statistics(const QVector<double>& source, const QString& unit = QStringLiteral("ms")) {
    if (source.isEmpty())
        return {};
    QVector<double> values = source;
    std::sort(values.begin(), values.end());
    auto at = [&values](double p) {
        return values[std::min(values.size() - 1,
                               static_cast<qsizetype>(std::ceil(p * values.size()) - 1))];
    };
    const double mean = std::accumulate(values.cbegin(), values.cend(), 0.0) / values.size();
    double variance = 0.0;
    for (double value : values)
        variance += (value - mean) * (value - mean);
    const auto key = [&unit](const char* name) {
        return QString::fromLatin1(name) + QLatin1Char('_') + unit;
    };
    return {{QStringLiteral("count"), values.size()},
            {key("min"), values.first()},
            {key("mean"), mean},
            {key("p50"), at(.50)},
            {key("p90"), at(.90)},
            {key("p95"), at(.95)},
            {key("p99"), at(.99)},
            {key("max"), values.last()},
            {key("stddev"), std::sqrt(variance / values.size())}};
}

QString htmlEscape(QString value) {
    return value.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;");
}

QJsonObject milestoneStatistics(const QVector<QJsonObject>& records, const QString& key) {
    QVector<double> values;
    for (const QJsonObject& record : records) {
        const qint64 nanoseconds = milestoneNs(record, key);
        if (nanoseconds > 0)
            values.push_back(asMilliseconds(nanoseconds));
    }
    return statistics(values);
}

QJsonObject spanStatistics(const QVector<QJsonObject>& records, const QString& key) {
    QVector<double> values;
    for (const QJsonObject& record : records) {
        const qint64 nanoseconds = spanNs(record, key);
        if (nanoseconds > 0)
            values.push_back(asMilliseconds(nanoseconds));
    }
    return statistics(values);
}

QJsonObject counterStatistics(const QVector<QJsonObject>& records, const QString& key) {
    QVector<double> values;
    for (const QJsonObject& record : records) {
        const QJsonValue value = record.value(QStringLiteral("counters")).toObject().value(key);
        if (!value.isUndefined())
            values.push_back(value.toDouble());
    }
    return statistics(values, QStringLiteral("count"));
}

QStringList collectKeys(const QVector<QJsonObject>& records, const char* container) {
    QStringList keys;
    for (const QJsonObject& record : records) {
        const QJsonObject object = record.value(QLatin1String(container)).toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (!keys.contains(it.key()))
                keys.push_back(it.key());
        }
    }
    keys.sort();
    return keys;
}

bool validSampleCounts(int launches, int captures) {
    return launches > 0 && captures > 0;
}

void checkRevealPixels() {
    const ProbePixels fixture{RGB(14, 205, 68), RGB(14, 205, 68), RGB(220, 46, 20),
                              RGB(220, 46, 20)};
    const RevealPixels expected{expectedOverlayPixels(fixture, false),
                                expectedOverlayPixels(fixture, true)};
    const RevealExpectation manual{false, false}, smart{true, false}, expired{true, true};
    const auto check = [&](RevealExpectation expectation, const ProbePixels& first,
                           const ProbePixels& settled, UINT frames = 1) {
        return checkReveal(expectation, expected, DesktopFrame{1, frames, first}, settled, settled,
                           expected, 1.0);
    };
    const auto& masked = expected.masked;
    const auto& selected = expected.selected;
    auto changed = selected;
    changed.back() = RGB(104, 230, 20);
    auto partial = masked;
    partial.front() = selected.front();
    const auto late = check(expired, masked, selected);
    require(check(manual, masked, masked).firstFrameOk &&
                !check(manual, masked, selected).firstFrameOk,
            "manual captures must remain fully masked");
    require(check(smart, selected, selected).firstFrameOk &&
                !check(smart, masked, selected).firstFrameOk,
            "a fast selector must be visible on the first frame");
    require(check(expired, masked, masked).firstFrameOk &&
                check(expired, selected, selected).firstFrameOk,
            "a timed-out selector can finish before or after the probe interval");
    require(late.firstFrameOk && late.lateSelection &&
                !check(expired, selected, masked).firstFrameOk,
            "only a fully masked frame may transition to the selected target");
    require(!check(expired, masked, changed).firstFrameOk &&
                !check(expired, partial, selected).firstFrameOk &&
                !check(expired, fixture, fixture).firstFrameOk &&
                !check(expired, masked, selected, 2).firstFrameOk,
            "timeout must not admit changed, partial, live or skipped frames");

    const RevealPixels hdr{desktopPixels(masked, true, 3.5), desktopPixels(selected, true, 3.5)};
    const auto hdrCheck = [&](const ProbePixels& unscaled) {
        return checkReveal(expired, hdr, DesktopFrame{1, 1, hdr.masked}, hdr.selected, unscaled,
                           expected, 3.5)
            .firstFrameOk;
    };
    require(hdrCheck(selected) && !hdrCheck(changed) && !hdrCheck(masked),
            "HDR verification must match the unscaled pixels of the final selection");
}

bool runSelfTest() {
    if (!validSampleCounts(1, 1) || validSampleCounts(1, 0) || validSampleCounts(0, 1))
        return false;
    const QVector<double> values{1.0, 2.0, 3.0, 4.0, 5.0};
    if (!qFuzzyCompare(statistics(values).value(QStringLiteral("p50_ms")).toDouble() + 1.0, 4.0)) {
        return false;
    }
    QJsonObject record;
    QJsonObject milestones;
    milestones[QStringLiteral("capture.native_returned")] = 5000000;
    milestones[QStringLiteral("capture.ui_finish_entry")] = 8000000;
    record.insert(QStringLiteral("milestones_ns"), milestones);
    record.insert(QStringLiteral("trigger_to_first_frame_ns"), 20000000);
    const auto metrics = derivedMetrics();
    bool hasEndToEnd = false;
    bool hasMarshalling = false;
    for (const MetricSource& metric : metrics) {
        if (metric.name == QStringLiteral("end_to_end")) {
            hasEndToEnd = metric.valueNs(record) == 20000000;
        }
        if (metric.name == QStringLiteral("capture_ui_marshalling")) {
            hasMarshalling = metric.valueNs(record) == 3000000;
        }
    }
    if (!hasEndToEnd || !hasMarshalling || revealPaintOrderValid(record)) {
        return false;
    }

    milestones[QStringLiteral("capture.displays_applied")] = 10000000;
    milestones[QStringLiteral("selector.initial_resolved")] = 11000000;
    milestones[QStringLiteral("presentation.reveal_begin")] = 12000000;
    milestones[QStringLiteral("presentation.window.canvas.paint_begin")] = 13000000;
    milestones[QStringLiteral("presentation.window.canvas.paint_end")] = 14000000;
    milestones[QStringLiteral("presentation.window.opacity_restored")] = 15000000;
    milestones[QStringLiteral("presentation.composited")] = 16000000;
    record.insert(QStringLiteral("milestones_ns"), milestones);
    if (!revealPaintOrderValid(record)) {
        return false;
    }
    auto timeout = milestones;
    timeout.remove(QStringLiteral("selector.initial_resolved"));
    timeout.insert(QStringLiteral("selector.initial_wait_expired"), 11000000);
    record.insert(QStringLiteral("milestones_ns"), timeout);
    checkRevealPixels();
    if (!selectionWaitExpired(record) || !revealPaintOrderValid(record))
        return false;
    timeout.insert(QStringLiteral("selector.initial_wait_expired"), 13000000);
    record.insert(QStringLiteral("milestones_ns"), timeout);
    if (selectionWaitExpired(record) || revealPaintOrderValid(record))
        return false;
    for (const QString& key : milestones.keys()) {
        QJsonObject missing = milestones;
        missing.remove(key);
        record.insert(QStringLiteral("milestones_ns"), missing);
        const bool optional = key == QStringLiteral("capture.native_returned") ||
                              key == QStringLiteral("capture.ui_finish_entry") ||
                              key == QStringLiteral("selector.initial_resolved");
        if (revealPaintOrderValid(record) != optional) {
            return false;
        }
    }
    const auto rejects = [&record, &milestones](const QString& key, qint64 value) {
        QJsonObject invalid = milestones;
        invalid.insert(key, value);
        record.insert(QStringLiteral("milestones_ns"), invalid);
        return !revealPaintOrderValid(record);
    };
    const ProbePixels live{RGB(10, 200, 100), RGB(10, 200, 100), RGB(208, 50, 20),
                           RGB(208, 50, 20)};
    const ProbePixels hdr = desktopPixels(live, true, 3.5);
    if (hdr[0] != RGB(3, 255, 114) || hdr[2] != RGB(255, 28, 6) ||
        desktopPixels(live, false, 3.5) != live || pixelsNear(desktopPixels(live, true), hdr))
        return false;
    const ProbePixels selected = expectedOverlayPixels(live, true);
    const ProbePixels manual = expectedOverlayPixels(live, false);
    return selected == ProbePixels{live[0], live[1], RGB(104, 25, 10), RGB(104, 25, 10)} &&
           manual == ProbePixels{RGB(5, 100, 50), RGB(5, 100, 50), selected[2], selected[3]} &&
           !pixelsNear(selected, manual) && !pixelsNear(selected, live) &&
           rejects(QStringLiteral("presentation.window.canvas.paint_begin"), 9000000) &&
           rejects(QStringLiteral("presentation.window.canvas.paint_end"), 17000000) &&
           rejects(QStringLiteral("selector.initial_resolved"), 13500000) &&
           rejects(QStringLiteral("selector.initial_wait_expired"), 11000000) &&
           rejects(QStringLiteral("presentation.window.opacity_restored"), 13000000);
}

int run(const QCommandLineParser& parser) {
    const QString appPath = parser.value(QStringLiteral("app"));
    const QString output = QDir::cleanPath(parser.value(QStringLiteral("output")));
    const int captures = parser.value(QStringLiteral("captures")).toInt();
    const int launches = parser.value(QStringLiteral("launches")).toInt();
    const int settleMs = parser.value(QStringLiteral("settle-ms")).toInt();
    const int idleMs = parser.value(QStringLiteral("idle-memory-ms")).toInt();
    const int timeout = parser.value(QStringLiteral("timeout-ms")).toInt();
    const int screenIndex = parser.value(QStringLiteral("screen-index")).toInt();
    const QString revealStrategy = parser.value(QStringLiteral("reveal-strategy")).trimmed();
    const QString selectionMode = parser.value(QStringLiteral("selection-mode"));
    const bool smartSelection = selectionMode != QStringLiteral("disabled");
    const bool useShortcut = parser.isSet(QStringLiteral("global-shortcut"));
    require(!appPath.isEmpty() && validSampleCounts(launches, captures) && settleMs >= 0 &&
                idleMs >= 0 && timeout > 0,
            "invalid benchmark arguments");
    require(!smartSelection || selectionMode == QStringLiteral("window") ||
                selectionMode == QStringLiteral("window_sub_element"),
            "unsupported smart-selection mode");
    const QStringList supportedRevealStrategies{
        QStringLiteral("single-repaint"), QStringLiteral("posted-update"),
        QStringLiteral("native-update"), QStringLiteral("native-invalidate"),
        QStringLiteral("native-invalidate-suppressed")};
    require(revealStrategy.isEmpty() || supportedRevealStrategies.contains(revealStrategy),
            "unsupported reveal strategy");
    const QVector<Monitor> displayList = monitors();
    require(screenIndex >= 0 && screenIndex < displayList.size(), "monitor index unavailable");
    const Monitor screen = displayList.at(screenIndex);
    const double whiteScale = desktopWhiteScale(screen.handle);

    QDir().mkpath(output);
    const QString tracePath = QDir(output).filePath(QStringLiteral("app-trace.jsonl"));
    QFile::remove(tracePath);
    _putenv_s("SNOW_SHOT_CAPTURE_PERF_TRACE", tracePath.toLocal8Bit().constData());
    _putenv_s("SNOW_SHOT_CAPTURE_REVEAL_STRATEGY", revealStrategy.toLocal8Bit().constData());

    ScopedCom com;
    require(SUCCEEDED(com.result()), "COM initialization failed");
    auto automation = createAutomation();
    QVector<QJsonObject> records;
    RevealProbeFixture revealProbe(screen.workArea);
    const POINT cursor = revealProbe.cursor();
    const ProbePoints points = revealProbe.points();
    DesktopProbe desktop(screen.handle, points);
    int line = 0;
    for (int launch = 1; launch <= launches; ++launch) {
        ChildProcess child;
        require(child.start(appPath), "could not start snow_shot");
        const auto quickScreenshotItem = [&]() {
            if (!child.alive()) {
                throw std::runtime_error(
                    QStringLiteral("snow_shot exited before capture (code 0x%1)")
                        .arg(child.exitCode(), 8, 16, QLatin1Char('0'))
                        .toStdString());
            }
            return findByAutomationIdSuffix(*automation.get(), child.pid(),
                                            L"settings-item-quick-screenshot");
        };
        require(waitFor(quickScreenshotItem, timeout).get() != nullptr,
                "settings quick screenshot item did not appear");
        pumpMessagesFor(idleMs);
        const qint64 idleBeforeFirst = idleWorkingSet(child);

        for (int capture = 1; capture <= captures; ++capture) {
            require(SetCursorPos(cursor.x, cursor.y) != FALSE, "could not park the cursor");
            const ProbePixels srgb =
                revealProbe.setCaptureColors((launch - 1) * captures + capture);
            const ProbePixels linear = desktopPixels(srgb, true);
            const ProbePixels scaled = desktopPixels(srgb, true, whiteScale);
            const DesktopFrame fixture =
                waitForDesktopFrame(desktop, 0, timeout, [&](const auto& pixels) {
                    return pixelsNear(pixels, srgb) || pixelsNear(pixels, linear) ||
                           pixelsNear(pixels, scaled);
                });
            // Desktop Duplication can expose linear samples on a color-managed output.
            // Calibrate against the known desktop colors before starting the clock.
            const bool scaledOutput = pixelsNear(fixture.pixels, scaled);
            const bool linearOutput = scaledOutput || pixelsNear(fixture.pixels, linear);
            const double scale = scaledOutput ? whiteScale : 1.0;
            const RevealPixels expectedSrgb{expectedOverlayPixels(srgb, false),
                                            expectedOverlayPixels(srgb, true)};
            const RevealPixels expected{desktopPixels(expectedSrgb.masked, linearOutput, scale),
                                        desktopPixels(expectedSrgb.selected, linearOutput, scale)};

            auto screenshot = useShortcut ? ComPtr<IUIAutomationElement>{}
                                          : waitFor(quickScreenshotItem, timeout);
            const auto triggeredAt = performanceCounter();
            if (useShortcut)
                triggerShortcut();
            else
                require(screenshot.get() != nullptr && invoke(*screenshot.get()),
                        "could not invoke screenshot capture");
            const DesktopFrame first =
                waitForDesktopFrame(desktop, triggeredAt, timeout, [&fixture](const auto& pixels) {
                    return !pixelsNear(pixels, fixture.pixels);
                });

            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
            while (traceLineCount(tracePath) <= line && child.alive() &&
                   std::chrono::steady_clock::now() < deadline) {
                pumpMessagesFor(2);
            }
            require(traceLineCount(tracePath) > line, "capture trace sample timed out");
            QJsonObject record = readTraceLine(tracePath, ++line);
            require(record.value(QStringLiteral("success")).toBool(),
                    "capture sample was not presented successfully");

            // The captured image must stay frozen when both live markers change.
            const ProbePixels verification = revealProbe.setVerificationColors();
            require(SUCCEEDED(DwmFlush()), "reveal probe could not flush verification colors");
            const ProbePixels settledSrgb = screenPixels(points);
            const ProbePixels settled = desktopPixels(settledSrgb, linearOutput, scale);
            const RevealExpectation expectation{smartSelection, selectionWaitExpired(record)};
            const auto result = checkReveal(expectation, expected, first, settled, settledSrgb,
                                            expectedSrgb, scale);
            record.insert(QStringLiteral("reveal_first_frame_ok"), result.firstFrameOk);
            record.insert(QStringLiteral("reveal_paint_order_ok"), revealPaintOrderValid(record));
            record.insert(QStringLiteral("reveal_settled_ok"), result.frozen);
            record.insert(QStringLiteral("reveal_late_selection"), result.lateSelection);
            record.insert(QStringLiteral("post_recolor_srgb_pixels"), reportPixels(settledSrgb));
            record.insert(QStringLiteral("post_recolor_pixels"), reportPixels(settled));
            const bool masked = !smartSelection ||
                                (expectation.waitExpired && result.first == OverlayFrame::Masked);
            record.insert(QStringLiteral("expected_first_frame_pixels"),
                          reportPixels(masked ? expected.masked : expected.selected));
            record.insert(QStringLiteral("first_frame_pixels"), reportPixels(first.pixels));
            record.insert(QStringLiteral("pre_trigger_pixels"), reportPixels(fixture.pixels));
            record.insert(QStringLiteral("dxgi_accumulated_frames"),
                          static_cast<qint64>(first.accumulatedFrames));
            record.insert(QStringLiteral("trigger_to_first_frame_ns"),
                          qRound64(millisecondsBetween(triggeredAt, first.presentCounter) * 1e6));
            record.insert(QStringLiteral("capture_index"), capture);
            record.insert(QStringLiteral("launch"), launch);
            record.insert(QStringLiteral("group"),
                          capture == 1 ? QStringLiteral("first") : QStringLiteral("subsequent"));
            record.insert(QStringLiteral("invoke_to_trace_line_ms"),
                          millisecondsBetween(triggeredAt, performanceCounter()));
            record.insert(QStringLiteral("working_set_bytes"), child.workingSetBytes(false));
            record.insert(QStringLiteral("peak_working_set_bytes"), child.workingSetBytes(true));

            const auto dismissedAt = performanceCounter();
            dismissWithRightClick();
            const ProbePixels liveAfterClose = desktopPixels(verification, linearOutput, scale);
            const DesktopFrame dismissed = waitForDesktopFrame(
                desktop, dismissedAt, timeout, [&liveAfterClose](const auto& pixels) {
                    return pixelsNear(pixels, liveAfterClose);
                });
            record.insert(
                QStringLiteral("dismiss_to_desktop_ns"),
                qRound64(millisecondsBetween(dismissedAt, dismissed.presentCounter) * 1e6));
            pumpMessagesFor(settleMs);
            records.push_back(std::move(record));
        }
        pumpMessagesFor(idleMs);
        records[records.size() - captures].insert(QStringLiteral("idle_before_first_bytes"),
                                                  idleBeforeFirst);
        records.last().insert(QStringLiteral("idle_after_final_close_bytes"),
                              idleWorkingSet(child));
        child.stop();
    }

    QFile raw(QDir(output).filePath(QStringLiteral("raw.jsonl")));
    require(raw.open(QIODevice::WriteOnly | QIODevice::Truncate), "could not write raw report");
    for (const QJsonObject& record : records) {
        raw.write(QJsonDocument(record).toJson(QJsonDocument::Compact));
        raw.write("\n");
    }
    raw.close();

    QVector<double> idleBefore;
    QVector<double> idleAfter;
    constexpr double bytesPerMiB = 1024.0 * 1024.0;
    for (const QJsonObject& record : records) {
        if (record.contains(QStringLiteral("idle_before_first_bytes")))
            idleBefore.push_back(
                record.value(QStringLiteral("idle_before_first_bytes")).toDouble() / bytesPerMiB);
        if (record.contains(QStringLiteral("idle_after_final_close_bytes")))
            idleAfter.push_back(
                record.value(QStringLiteral("idle_after_final_close_bytes")).toDouble() /
                bytesPerMiB);
    }

    const QStringList groups{QStringLiteral("first"), QStringLiteral("subsequent")};
    const auto metrics = derivedMetrics();
    QJsonArray groupReports;
    for (const QString& group : groups) {
        QVector<QJsonObject> groupRecords;
        for (const QJsonObject& record : records) {
            if (record.value(QStringLiteral("group")).toString() == group) {
                groupRecords.push_back(record);
            }
        }
        if (groupRecords.isEmpty())
            continue;

        QJsonObject metricsReport;
        for (const MetricSource& metric : metrics) {
            QVector<double> values;
            for (const QJsonObject& record : groupRecords) {
                const qint64 nanoseconds = metric.valueNs(record);
                if (nanoseconds > 0)
                    values.push_back(asMilliseconds(nanoseconds));
            }
            metricsReport.insert(metric.name, statistics(values));
        }
        QVector<double> invokeToLine;
        QVector<double> workingSet;
        QVector<double> firstFrameOk;
        QVector<double> paintOrderOk;
        QVector<double> settledOk;
        for (const QJsonObject& record : groupRecords) {
            invokeToLine.push_back(
                record.value(QStringLiteral("invoke_to_trace_line_ms")).toDouble());
            workingSet.push_back(record.value(QStringLiteral("working_set_bytes")).toDouble() /
                                 (1024.0 * 1024.0));
            firstFrameOk.push_back(
                record.value(QStringLiteral("reveal_first_frame_ok")).toBool() ? 1.0 : 0.0);
            paintOrderOk.push_back(
                record.value(QStringLiteral("reveal_paint_order_ok")).toBool() ? 1.0 : 0.0);
            settledOk.push_back(record.value(QStringLiteral("reveal_settled_ok")).toBool() ? 1.0
                                                                                           : 0.0);
        }
        metricsReport.insert(QStringLiteral("invoke_to_trace_line"), statistics(invokeToLine));
        metricsReport.insert(QStringLiteral("working_set"),
                             statistics(workingSet, QStringLiteral("mb")));
        metricsReport.insert(QStringLiteral("reveal_first_frame_ok"),
                             statistics(firstFrameOk, QStringLiteral("ratio")));
        metricsReport.insert(QStringLiteral("reveal_paint_order_ok"),
                             statistics(paintOrderOk, QStringLiteral("ratio")));
        metricsReport.insert(QStringLiteral("reveal_settled_ok"),
                             statistics(settledOk, QStringLiteral("ratio")));

        QJsonObject milestonesReport;
        for (const QString& key : collectKeys(groupRecords, "milestones_ns")) {
            milestonesReport.insert(key, milestoneStatistics(groupRecords, key));
        }
        QJsonObject spansReport;
        for (const QString& key : collectKeys(groupRecords, "spans_ns")) {
            spansReport.insert(key, spanStatistics(groupRecords, key));
        }
        QJsonObject countersReport;
        for (const QString& key : collectKeys(groupRecords, "counters")) {
            countersReport.insert(key, counterStatistics(groupRecords, key));
        }

        groupReports.append(QJsonObject{{QStringLiteral("id"), group},
                                        {QStringLiteral("count"), groupRecords.size()},
                                        {QStringLiteral("metrics"), metricsReport},
                                        {QStringLiteral("milestones"), milestonesReport},
                                        {QStringLiteral("spans"), spansReport},
                                        {QStringLiteral("counters"), countersReport}});
    }

    const QJsonObject report{
        {QStringLiteral("schema_version"), 2},
        {QStringLiteral("benchmark"), QStringLiteral("screenshot_capture_startup")},
        {QStringLiteral("generated_utc"),
         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("captures"), captures},
        {QStringLiteral("launches"), launches},
        {QStringLiteral("idle_memory_ms"), idleMs},
        {QStringLiteral("idle_working_set"),
         QJsonObject{
             {QStringLiteral("before_first"), statistics(idleBefore, QStringLiteral("mib"))},
             {QStringLiteral("after_final_close"), statistics(idleAfter, QStringLiteral("mib"))}}},
        {QStringLiteral("trigger"),
         useShortcut ? QStringLiteral("F22") : QStringLiteral("UI Automation")},
        {QStringLiteral("selection_mode"), selectionMode},
        {QStringLiteral("screen_index"), screenIndex},
        {QStringLiteral("sdr_white_scale"), whiteScale},
        {QStringLiteral("settle_ms"), settleMs},
        {QStringLiteral("reveal_strategy"),
         revealStrategy.isEmpty() ? QStringLiteral("default") : revealStrategy},
        {QStringLiteral("groups"), groupReports},
        {QStringLiteral("environment"),
         QJsonObject{{QStringLiteral("os"), QSysInfo::prettyProductName()},
                     {QStringLiteral("qt"), QString::fromLatin1(qVersion())},
                     {QStringLiteral("architecture"), QSysInfo::currentCpuArchitecture()},
                     {QStringLiteral("monitor_count"), displayList.size()},
                     {QStringLiteral("monitor_width"),
                      static_cast<int>(screen.bounds.right - screen.bounds.left)},
                     {QStringLiteral("monitor_height"),
                      static_cast<int>(screen.bounds.bottom - screen.bounds.top)},
                     {QStringLiteral("monitor_dpi"), static_cast<int>(revealProbe.dpi())},
                     {QStringLiteral("refresh_hz"), static_cast<int>(screen.refreshRate)}}}};
    QFile reportFile(QDir(output).filePath(QStringLiteral("report.json")));
    require(reportFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "could not write report.json");
    reportFile.write(QJsonDocument(report).toJson(QJsonDocument::Indented));
    reportFile.close();
    QFile html(QDir(output).filePath(QStringLiteral("report.html")));
    require(html.open(QIODevice::WriteOnly | QIODevice::Truncate), "could not write report.html");
    html.write(
        ("<!doctype html><meta charset=utf-8><title>Snow Shot capture startup "
         "performance</title><h1>Capture startup performance</h1><pre>" +
         htmlEscape(QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Indented))) +
         "</pre>")
            .toUtf8());
    html.close();
    require(std::all_of(records.cbegin(), records.cend(),
                        [](const QJsonObject& record) {
                            return record.value(QStringLiteral("reveal_first_frame_ok")).toBool();
                        }),
            "capture reveal correctness failed; inspect raw.jsonl and report.json");
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    // Physical coordinates everywhere: the probe fixture position, GetPixel
    // reads, and the app's captured frames must all share one coordinate space
    // for the first-frame pixel verification to be meaningful.
    static_cast<void>(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    QCoreApplication application(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("snow-shot-capture-startup-performance-benchmark"));
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Native Windows screenshot capture startup performance benchmark"));
    parser.addHelpOption();
    parser.addOption(
        {QStringLiteral("app"), QStringLiteral("snow_shot executable"), QStringLiteral("path")});
    parser.addOption({QStringLiteral("output"), QStringLiteral("output directory"),
                      QStringLiteral("directory"), QStringLiteral("capture-startup-performance")});
    parser.addOption({QStringLiteral("screen-index"), QStringLiteral("monitor index"),
                      QStringLiteral("index"), QStringLiteral("0")});
    parser.addOption({QStringLiteral("captures"),
                      QStringLiteral("number of captures per process launch"),
                      QStringLiteral("count"), QStringLiteral("12")});
    parser.addOption({QStringLiteral("launches"), QStringLiteral("number of fresh app processes"),
                      QStringLiteral("count"), QStringLiteral("1")});
    parser.addOption({QStringLiteral("settle-ms"), QStringLiteral("idle delay between captures"),
                      QStringLiteral("milliseconds"), QStringLiteral("500")});
    parser.addOption({QStringLiteral("idle-memory-ms"),
                      QStringLiteral("settling time for pre-capture and post-dismissal memory"),
                      QStringLiteral("milliseconds"), QStringLiteral("2000")});
    parser.addOption({QStringLiteral("selection-mode"),
                      QStringLiteral("smart-selection mode configured in the app profile"),
                      QStringLiteral("mode"), QStringLiteral("window_sub_element")});
    parser.addOption(
        {QStringLiteral("global-shortcut"),
         QStringLiteral("inject F22, which must be bound to the standard screenshot")});
    parser.addOption({QStringLiteral("timeout-ms"), QStringLiteral("sample timeout"),
                      QStringLiteral("milliseconds"), QStringLiteral("30000")});
    parser.addOption({QStringLiteral("reveal-strategy"),
                      QStringLiteral("prepared-overlay reveal strategy"),
                      QStringLiteral("strategy")});
    parser.addOption({QStringLiteral("self-test"), QStringLiteral("run report self-tests")});
    parser.process(application);
    try {
        if (parser.isSet(QStringLiteral("self-test")))
            return runSelfTest() ? 0 : 1;
        return run(parser);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
