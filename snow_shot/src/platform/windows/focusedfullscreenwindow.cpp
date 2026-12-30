#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "snow_shot/platform/gamewindowclassification.h"
#include "../focusedwindowrules_p.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <qt_windows.h>
#include <dwmapi.h>
#include <QtGui/qscreen_platform.h>
#include "focusedfullscreenwindow_p.h"

#include <cstdlib>
#include <optional>
#include <QScreen>
#include <QScopeGuard>
#include <QUuid>
#include <utility>
#include <vector>

namespace snow_shot::platform::windows {
namespace {
bool coordinatesMatch(LONG lhs, LONG rhs) {
    constexpr LONG tolerance = 2;
    return std::abs(static_cast<long long>(lhs) - rhs) <= tolerance;
}

bool boundsMatchMonitor(const RECT& window, const RECT& monitor) {
    return coordinatesMatch(window.left, monitor.left) &&
           coordinatesMatch(window.top, monitor.top) &&
           coordinatesMatch(window.right, monitor.right) &&
           coordinatesMatch(window.bottom, monitor.bottom);
}

QStringList registryStrings(HKEY key, const wchar_t* valueName, DWORD type) {
    DWORD bytes = 0;
    constexpr DWORD maximumBytes = 128 * 1024;
    if (RegGetValueW(key, nullptr, valueName, type, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes == 0 || bytes > maximumBytes || bytes % sizeof(wchar_t) != 0)
        return {};
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    if (RegGetValueW(key, nullptr, valueName, type, nullptr, buffer.data(), &bytes) !=
        ERROR_SUCCESS)
        return {};
    return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(bytes / sizeof(wchar_t)))
        .split(QChar(u'\0'), Qt::SkipEmptyParts);
}

QStringList registeredGamePaths(const QString& parentKey) {
    // Undocumented, read-only best effort. Use the filename index rather than enumerate all games.
    // Format reference: SpecialK/src/wgc/wgc_registrar.cpp (GetSha1Utf16Le/Parents/Children).
    const QString parentPath = QStringLiteral("System\\GameConfigStore\\Parents\\") + parentKey;
    HKEY parent = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(parentPath.utf16()), 0,
                      KEY_QUERY_VALUE, &parent) != ERROR_SUCCESS)
        return {};
    const auto closeParent = qScopeGuard([parent] { RegCloseKey(parent); });
    const auto children = registryStrings(parent, L"Children", RRF_RT_REG_MULTI_SZ);
    QStringList paths;
    for (const QString& child : children) {
        if (QUuid(child).isNull())
            continue;
        const QString childPath = QStringLiteral("System\\GameConfigStore\\Children\\") + child;
        HKEY record = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(childPath.utf16()), 0,
                          KEY_QUERY_VALUE, &record) != ERROR_SUCCESS)
            continue;
        const auto closeRecord = qScopeGuard([record] { RegCloseKey(record); });
        const auto gameIds = registryStrings(record, L"GameDVR_GameGUID", RRF_RT_REG_SZ);
        if (gameIds.size() == 1 && !QUuid(gameIds.first()).isNull()) {
            const auto matched = registryStrings(record, L"MatchedExeFullPath", RRF_RT_REG_SZ);
            if (matched.size() == 1)
                paths.append(matched.first());
        }
    }
    return paths;
}

// Keep the process handle only for this inspection. A listed app needs the path
// but never incurs a game metadata query, even under the game fullscreen filter.
class ForegroundProcess {
  public:
    explicit ForegroundProcess(DWORD id) : m_id(id) {}
    ForegroundProcess(const ForegroundProcess&) = delete;
    ForegroundProcess& operator=(const ForegroundProcess&) = delete;
    ~ForegroundProcess() {
        if (m_process)
            CloseHandle(m_process);
    }

    const QString& path() {
        if (m_path)
            return *m_path;
        m_path.emplace();
        m_process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, m_id);
        if (m_process) {
            QString buffer(32768, Qt::Uninitialized);
            DWORD size = static_cast<DWORD>(buffer.size());
            if (QueryFullProcessImageNameW(m_process, 0, reinterpret_cast<wchar_t*>(buffer.data()),
                                           &size)) {
                buffer.truncate(size);
                *m_path = std::move(buffer);
            }
        }
        return *m_path;
    }

    bool isGame(HWND window, WindowsGameMetadataCache& cache) {
        if (path().isEmpty())
            return false;
        FILETIME creation{}, exit{}, kernel{}, user{};
        quint64 created = 0;
        if (GetProcessTimes(m_process, &creation, &exit, &kernel, &user))
            created =
                (static_cast<quint64>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
        wchar_t windowClass[256]{};
        const int classSize = GetClassNameW(window, windowClass, 256);
        return cache.matches({static_cast<quint32>(m_id), created, *m_path,
                              QString::fromWCharArray(windowClass, classSize)},
                             registeredGamePaths);
    }

  private:
    DWORD m_id;
    HANDLE m_process = nullptr;
    std::optional<QString> m_path;
};
} // namespace

bool detail::matchesFullscreenWindow(LONG_PTR style, const RECT& monitorBounds, bool gamesOnly,
                                     const FullscreenWindowQueries& queries) {
    constexpr LONG_PTR maximizedWindowWithBorder = WS_MAXIMIZE | WS_BORDER;
    if ((style & maximizedWindowWithBorder) == maximizedWindowWithBorder)
        return false;

    RECT bounds{};
    if ((!queries.windowBounds(bounds) || !boundsMatchMonitor(bounds, monitorBounds)) &&
        (!queries.visibleFrameBounds(bounds) || !boundsMatchMonitor(bounds, monitorBounds))) {
        return false;
    }
    if (!gamesOnly || queries.isKnownGame())
        return true;

    // The shell reports a session-wide state. Use it only after checking the foreground bounds.
    QUERY_USER_NOTIFICATION_STATE state{};
    return queries.notificationState(&state) == S_OK && state == QUNS_RUNNING_D3D_FULL_SCREEN;
}

namespace {
bool matchesVisibleWindow(HWND window, const QScreen* screen, FullscreenWindowFilter required,
                          const auto& isGame) {
    DWORD cloaked = 0;
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) ||
        cloaked != 0) {
        return false;
    }
    if (required == FullscreenWindowFilter::None)
        return true;

    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    if (monitor == nullptr) {
        return false;
    }
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (GetMonitorInfoW(monitor, &monitorInfo) == 0) {
        return false;
    }

    if (screen) {
        const auto* native = screen->nativeInterface<QNativeInterface::QWindowsScreen>();
        if (!native || native->handle() != monitor)
            return false;
    }
    const detail::FullscreenWindowQueries queries{
        .windowBounds = [window](RECT& bounds) { return GetWindowRect(window, &bounds) != 0; },
        .visibleFrameBounds =
            [window](RECT& bounds) {
                return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds,
                                                       sizeof(bounds)));
            },
        .isKnownGame = isGame,
        .notificationState = SHQueryUserNotificationState,
    };
    return detail::matchesFullscreenWindow(
        GetWindowLongPtrW(window, GWL_STYLE), monitorInfo.rcMonitor,
        required == FullscreenWindowFilter::GameWindows, queries);
}

WindowMatch matchesForeground(const FocusedWindowRules& rules, const QScreen* screen,
                              WindowsGameMetadataCache& cache) {
    const HWND foreground = GetForegroundWindow();
    const auto missing = [foreground] {
        return GetForegroundWindow() == foreground ? WindowMatch::Unmatched : WindowMatch::Stale;
    };
    if (!foreground || !IsWindow(foreground) || !IsWindowVisible(foreground))
        return missing();
    const HWND root = GetAncestor(foreground, GA_ROOT);
    const HWND window = root ? root : foreground;
    if (IsIconic(window) || window == GetDesktopWindow() || window == GetShellWindow())
        return missing();
    DWORD processId = 0;
    if (!GetWindowThreadProcessId(window, &processId))
        return missing();

    ForegroundProcess process(processId);
    return platform::detail::matchesFocusedWindowRules(
        processId, rules, [&]() -> const QString& { return process.path(); },
        [&](FullscreenWindowFilter required) {
            return matchesVisibleWindow(window, screen, required,
                                        [&] { return process.isGame(window, cache); });
        },
        [=] {
            DWORD finalProcessId = 0;
            return GetForegroundWindow() == foreground &&
                   GetWindowThreadProcessId(window, &finalProcessId) != 0 &&
                   finalProcessId == processId;
        });
}
} // namespace
} // namespace snow_shot::platform::windows

namespace snow_shot::platform {
FocusedWindowMatcher createFocusedWindowMatcher() {
    return [cache = WindowsGameMetadataCache{}](const FocusedWindowRules& rules) mutable {
        return windows::matchesForeground(rules, nullptr, cache);
    };
}
bool focusedFullscreenWindowOnScreen(QScreen* screen) {
    WindowsGameMetadataCache cache;
    return screen && windows::matchesForeground({FullscreenWindowFilter::AllWindows, {}}, screen,
                                                cache) == WindowMatch::Matched;
}
} // namespace snow_shot::platform
