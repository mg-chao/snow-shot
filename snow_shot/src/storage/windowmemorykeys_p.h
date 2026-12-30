// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/windowmemorysettings.h"

#include <array>

namespace snow_shot::storage::window_memory {

inline constexpr char16_t mainGeometry[] = u"interface/main_window_geometry";
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
inline constexpr char16_t translationGeometry[] = u"interface/translation_window_geometry";
inline constexpr char16_t translationSize[] = u"interface/translation_window_size";
#endif

struct PinPreference {
    ToolWindowKind kind;
    QStringView key;
    bool defaultValue;
};

inline constexpr std::array pinPreferences{
    PinPreference{ToolWindowKind::ImageEditing, u"interface/image_editing_window_always_on_top",
                  true},
    PinPreference{ToolWindowKind::ImageStitching, u"interface/image_stitching_window_always_on_top",
                  true},
    PinPreference{ToolWindowKind::ImageSplitting, u"interface/image_splitting_window_always_on_top",
                  true},
    PinPreference{ToolWindowKind::ImageCompression,
                  u"interface/image_compression_window_always_on_top", true},
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    PinPreference{ToolWindowKind::StandaloneTranslation,
                  u"interface/translation_window_always_on_top", false},
#endif
};

// The enum indexes this table directly. Require a matching row for every tool in each edition.
static_assert([] {
    if (pinPreferences.size() != static_cast<std::size_t>(ToolWindowKind::Count))
        return false;
    for (std::size_t i = 0; i < pinPreferences.size(); ++i) {
        if (pinPreferences[i].kind != static_cast<ToolWindowKind>(i))
            return false;
    }
    return true;
}());

// All keys in this file are static UTF-16 literals, so a QString can share their storage.
inline QString keyString(QStringView key) {
    return QString::fromRawData(key.data(), key.size());
}

inline QString alwaysOnTopKey(ToolWindowKind kind) {
    return keyString(pinPreferences.at(static_cast<std::size_t>(kind)).key);
}

} // namespace snow_shot::storage::window_memory
