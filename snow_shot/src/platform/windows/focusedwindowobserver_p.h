#ifndef SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDWINDOWOBSERVER_P_H
#define SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDWINDOWOBSERVER_P_H

#include "snow_shot/platform/focusedwindowobserver.h"

#include <qt_windows.h>

namespace snow_shot::platform::windows::detail {

struct FocusedWindowApi {
    decltype(&GetForegroundWindow) foregroundWindow = GetForegroundWindow;
    decltype(&GetWindowThreadProcessId) windowThreadProcessId = GetWindowThreadProcessId;
    decltype(&SetWinEventHook) setWinEventHook = SetWinEventHook;
    decltype(&UnhookWinEvent) unhookWinEvent = UnhookWinEvent;
};

[[nodiscard]] std::unique_ptr<FocusedWindowObserver> observeFocusedWindow(FocusedWindowApi api);

} // namespace snow_shot::platform::windows::detail

#endif // SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDWINDOWOBSERVER_P_H
