// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/edition.h"
#include "snow_shot/storage/persistedwindowgeometry.h"

#include <QStringView>

namespace snow_shot::storage {

enum class ToolWindowKind {
    ImageEditing,
    ImageStitching,
    ImageSplitting,
    ImageCompression,
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    StandaloneTranslation,
#endif
    Count
};

class WindowMemorySettings final {
  public:
    [[nodiscard]] static bool ownsKey(QStringView key);

    // The default for the next opening. Open windows keep their own stacking state.
    [[nodiscard]] bool alwaysOnTop(ToolWindowKind kind) const;
    bool setAlwaysOnTop(ToolWindowKind kind, bool enabled) const;
    [[nodiscard]] std::optional<PersistedWindowGeometry> mainWindowGeometry() const;
    bool setMainWindowGeometry(const QRect& normalGeometry, bool maximized) const;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    [[nodiscard]] std::optional<PersistedWindowGeometry> translationWindowGeometry() const;
    bool setTranslationWindowGeometry(const QRect& normalGeometry) const;
    [[nodiscard]] std::optional<QSize> translationWindowSize() const;
    bool setTranslationWindowSize(const QSize& size) const;
#endif
};

} // namespace snow_shot::storage
