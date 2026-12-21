#ifndef SNOW_SHOT_PLATFORM_SCREENSHOTNATIVE_H
#define SNOW_SHOT_PLATFORM_SCREENSHOTNATIVE_H
#include "snow_shot/platform/windows/scrollinput.h"
class QWidget;
namespace snow_shot::platform {
using ScrollInputResult = windows::ScrollInputResult;
#ifdef Q_OS_MACOS
// Keep window moves and resizes under Qt's control across native surface recreation.
void configureControlledWindowGeometry(QWidget* widget);
void configureScreenshotOverlayWindow(QWidget* widget);
// Keep the overlay below third-party input-method candidate panels while its
// canvas owns an inline text editor, so candidates stay visible above the
// full-screen capture surface. Leaving text editing restores the capture level.
void setScreenshotOverlayImeTextEditing(QWidget* widget, bool editing);
// Flush the GUI thread's implicit Core Animation transaction after the first
// complete overlay frame has been painted and raised.
void flushScreenshotPresentationTransactions(const QWidget& widget);
// Disable Qt updates before this terminal presentation retirement, then hide and
// destroy the surface without painting again. Call before the first native hide.
// Call on the GUI thread outside any caller-owned explicit CATransaction, so the
// empty presentation can be committed before returning to the terminal hide.
void retireScreenshotWindowPresentation(QWidget* widget);
void configureScreenshotColorPickerWindow(QWidget* widget);
void configureRadialMenuWindow(QWidget* widget);
void configureGlobalCanvasWindow(QWidget* widget);
void configureScreenRecordingAreaWindow(QWidget* widget);
void configureScreenRecordingToolbarWindow(QWidget* widget);
void configureScreenRecordingRenderWindow(QWidget* widget);
void configureScreenshotRecognitionWindow(QWidget* widget);
// Order an already-visible passive tool without activating the application or changing levels.
[[nodiscard]] bool stackScreenshotWindowBelow(QWidget* widget, QWidget* sibling);
// Cocoa masks clip drawing, but do not route input to windows underneath.
void setScreenshotInputTransparent(QWidget* widget, bool transparent);
void configureScreenshotToolbarWindow(QWidget* widget);
// Desktop tools receive content drags; an explicitly visible capture tool must
// temporarily stay above its capture overlay instead.
void configureFloatingToolbarWindow(QWidget* widget, bool captureActive = false);
quint32 screenshotDisplayAtPoint(QPointF point);
quint32 screenshotDisplayAtCursor(QPointF* cursor = nullptr);
quint32 screenshotFocusedWindow();
QRectF screenshotFocusedWindowBounds();
bool screenshotScrollPermission();
ScrollInputResult sendScreenshotScroll(const QRect& desktopSelection, const QPoint& delta);
#else
inline bool screenshotScrollPermission() {
    return true;
}
inline ScrollInputResult sendScreenshotScroll(const QRect& desktopSelection, const QPoint& delta) {
    return windows::sendScrollingWheelStep(desktopSelection, delta);
}
#endif
} // namespace snow_shot::platform
#endif
