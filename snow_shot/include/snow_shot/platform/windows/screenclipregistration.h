// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/windows/screenclipregistry.h"

#include <QUrl>

namespace snow_shot::platform::windows {

struct ScreenClipSettings {
    QUrl page;
    screenclip::Result registration;
};

struct ScreenClipRegistration {
    QString executable;
    QString packageFamily;
    screenclip::Root userSoftware{false};
    screenclip::Root machineSoftware{true};

    [[nodiscard]] ScreenClipSettings prepare() const;
};

// Called only from the Default app button. Windows owns the user's choice.
[[nodiscard]] ScreenClipSettings prepareScreenClipSettings();
} // namespace snow_shot::platform::windows
