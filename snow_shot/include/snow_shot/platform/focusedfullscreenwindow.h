#ifndef SNOW_SHOT_PLATFORM_FOCUSEDFULLSCREENWINDOW_H
#define SNOW_SHOT_PLATFORM_FOCUSEDFULLSCREENWINDOW_H

#include <QRectF>
#include <QSet>
#include <QString>
#include <functional>

class QScreen;

namespace snow_shot::platform {

enum class FullscreenWindowFilter { None, AllWindows, GameWindows };

enum class WindowMatch { Matched, Unmatched, Stale };

struct FocusedWindowRules {
    FullscreenWindowFilter fullscreen = FullscreenWindowFilter::None;
    // Precomputed applicationPathKey() values for this device.
    QSet<QString> appPaths;
};

// Only windows from another process may trigger input suppression.
[[nodiscard]] bool isExternalFocusedWindowProcess(qint64 processId);

[[nodiscard]] bool focusedWindowCoversDisplay(const QRectF& window, const QRectF& display);

// A matcher belongs to one observer of the foreground window. It may retain bounded
// application metadata between samples, never window visibility or fullscreen state.
using FocusedWindowMatcher = std::function<WindowMatch(const FocusedWindowRules&)>;
[[nodiscard]] FocusedWindowMatcher createFocusedWindowMatcher();

// The floating toolbar has its own per-screen fullscreen policy.
[[nodiscard]] bool focusedFullscreenWindowOnScreen(QScreen* screen);

} // namespace snow_shot::platform

#endif // SNOW_SHOT_PLATFORM_FOCUSEDFULLSCREENWINDOW_H
