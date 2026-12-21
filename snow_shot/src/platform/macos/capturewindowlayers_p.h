#ifndef SNOW_SHOT_PLATFORM_MACOS_CAPTUREWINDOWLAYERS_P_H
#define SNOW_SHOT_PLATFORM_MACOS_CAPTUREWINDOWLAYERS_P_H

#include <CoreGraphics/CoreGraphics.h>
#include <QVariant>
#include <QWindow>
#include <algorithm>
#include <array>

class QWidget;
#ifdef __OBJC__
@class NSWindow;
// Native content surfaces own their level and below-owner ordering as part of
// their renderer. They are not auxiliary panels and must not inherit the
// dialog policy that promotes native descendants above their capture owner.
@protocol SnowCaptureContentWindow
@end
#endif

namespace snow_shot::platform::detail {
inline constexpr auto kScreenshotLayer = "snowScreenshotWindowLayer";
inline constexpr auto kCaptureFamily = "snowCaptureWindowFamily";
inline constexpr auto kScreenshotImeTextEditing = "snowScreenshotImeTextEditing";
inline constexpr int kOverlayLayer = 0;
inline constexpr int kRecognitionLayer = 1;
inline constexpr int kToolbarLayer = 2;
inline constexpr int kPopupLayer = 3;
inline constexpr int kCaptureBandSize = 128;

enum class CaptureFamily { Screenshot, Recording, GlobalCanvas, Pinned, DesktopToolbar, Count };
using ModalFloors = std::array<int, static_cast<std::size_t>(CaptureFamily::Count)>;

struct CaptureLayer {
    CaptureFamily family = CaptureFamily::Screenshot;
    int layer = -1;

    bool valid() const {
        return layer >= 0;
    }
    std::size_t index() const {
        return static_cast<std::size_t>(family);
    }
    int offset() const {
        if (family == CaptureFamily::Screenshot)
            return layer;
        if (family == CaptureFamily::DesktopToolbar)
            return std::min(layer, kCaptureBandSize - 1);
        if (family == CaptureFamily::Pinned)
            return kCaptureBandSize + std::min(layer, kCaptureBandSize - 1);
        return std::min(layer, kCaptureBandSize - 1) - kCaptureBandSize;
    }
};

// Keep system chrome < pins < the shared recording/canvas band < screenshots.
// Each band includes its tools, dialogs, and nested popups. Descendants must
// inherit the same policy without crossing into another capture family's band.
inline CGWindowLevel captureWindowLevel(CaptureLayer role) {
    // AppKit does not deliver content drags above its dragging window. Pins and
    // desktop tools need separate bands below it, including their transient popups.
    if (role.family == CaptureFamily::DesktopToolbar || role.family == CaptureFamily::Pinned)
        return CGWindowLevelForKey(kCGStatusWindowLevelKey) + role.offset();
    return CGWindowLevelForKey(kCGScreenSaverWindowLevelKey) + role.offset();
}
// Third-party input methods place candidate panels at kCGPopUpMenuWindowLevel
// (101), far below the screen-saver-level capture bands. While the full-screen
// screenshot overlay hosts an inline text editor, keep only that surface below
// the candidate band; it still covers application windows, the Dock, and the
// menu bar. Tools, popups, and the other capture families keep their levels.
inline CGWindowLevel inputMethodSafeCaptureWindowLevel(CaptureLayer role) {
    if (role.family == CaptureFamily::Screenshot && role.layer == kOverlayLayer)
        return CGWindowLevelForKey(kCGPopUpMenuWindowLevelKey) - 1;
    return captureWindowLevel(role);
}
inline CGWindowLevel pinnedWindowLevel() {
    return captureWindowLevel({CaptureFamily::Pinned, kOverlayLayer});
}

// PinnedWindowPlatform retains geometry/input responsibilities; stacking and
// transient descendants use the same policy as recording and screenshots.
void setPinnedWindowLayer(QWidget* widget, bool enabled);
#ifdef __OBJC__
// A replaced view can no longer resolve the old window through QWidget.
void releaseNativeWindowLayer(NSWindow* window);
#endif

// Explicit roles survive on QWidget; inherited roles follow the current Qt
// transient owner, including pooled popups moving between capture families.
inline CaptureLayer captureLayer(QWindow* window, const ModalFloors& floors = {}) {
    if (!window)
        return {};
    CaptureLayer result;
    const QVariant role = window->property(kScreenshotLayer);
    if (role.isValid()) {
        result = {static_cast<CaptureFamily>(window->property(kCaptureFamily).toInt()),
                  role.toInt()};
    } else {
        result = captureLayer(window->transientParent(), floors);
        if (!result.valid())
            return result;
        result.layer = std::max(kPopupLayer, result.layer + 1);
    }
    if (window->modality() != Qt::NonModal)
        result.layer = std::max(result.layer, floors[result.index()]);
    return result;
}

// AppKit sheets have no QWindow transient parent. Use the originating capture's
// modal floor, including its floating tools, and keep nested sheets above it.
inline CaptureLayer nativePanelLayer(CaptureLayer owner, const ModalFloors& floors,
                                     int sheetDepth = 1) {
    if (!owner.valid())
        return {};
    owner.layer = std::max(owner.layer + 1, floors[owner.index()]) + sheetDepth - 1;
    return owner;
}
} // namespace snow_shot::platform::detail
#endif
