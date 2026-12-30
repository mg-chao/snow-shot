#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "snow_shot/platform/focusedwindowobserver.h"

#include <cmath>
#include <QCoreApplication>

namespace snow_shot::platform {
namespace {
bool coordinateMatches(qreal first, qreal second) {
    return std::abs(first - second) <= 1.0;
}

} // namespace

bool focusedWindowCoversDisplay(const QRectF& window, const QRectF& display) {
    return window.isValid() && display.isValid() &&
           coordinateMatches(window.left(), display.left()) &&
           coordinateMatches(window.top(), display.top()) &&
           coordinateMatches(window.right(), display.right()) &&
           coordinateMatches(window.bottom(), display.bottom());
}

bool isExternalFocusedWindowProcess(qint64 processId) {
    return processId > 0 && processId != QCoreApplication::applicationPid();
}

#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
std::unique_ptr<FocusedWindowObserver> createFocusedWindowObserver() {
    return nullptr;
}

bool focusedFullscreenWindowOnScreen(QScreen*) {
    return false;
}
FocusedWindowMatcher createFocusedWindowMatcher() {
    return [](const FocusedWindowRules&) { return WindowMatch::Unmatched; };
}
#endif

} // namespace snow_shot::platform
