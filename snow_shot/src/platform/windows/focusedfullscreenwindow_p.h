#ifndef SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDFULLSCREENWINDOW_P_H
#define SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDFULLSCREENWINDOW_P_H

#include <functional>
#include <qt_windows.h>
#include <shellapi.h>

namespace snow_shot::platform::windows::detail {

struct FullscreenWindowQueries {
    std::function<bool(RECT&)> windowBounds;
    std::function<bool(RECT&)> visibleFrameBounds;
    std::function<bool()> isKnownGame;
    std::function<HRESULT(QUERY_USER_NOTIFICATION_STATE*)> notificationState;
};

[[nodiscard]] bool matchesFullscreenWindow(LONG_PTR style, const RECT& monitorBounds,
                                           bool gamesOnly, const FullscreenWindowQueries& queries);

} // namespace snow_shot::platform::windows::detail

#endif // SNOW_SHOT_PLATFORM_WINDOWS_FOCUSEDFULLSCREENWINDOW_P_H
