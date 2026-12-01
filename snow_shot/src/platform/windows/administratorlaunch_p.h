#pragma once

#include <qt_windows.h>
#include <shellapi.h>

namespace snow_shot::platform::windows::detail {

inline SHELLEXECUTEINFOW administratorHelperLaunchInfo(const wchar_t* executable,
                                                       const wchar_t* arguments) {
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    info.lpFile = executable;
    info.lpParameters = arguments;
    // After a committed restart, the windowless helper becomes the GUI in the same process.
    // Windows applies this value to its first ShowWindow call.
    info.nShow = SW_SHOWNORMAL;
    return info;
}

} // namespace snow_shot::platform::windows::detail
