#include "snow_shot/platform/windowpresentation.h"

#include <QBackingStore>
#include <QGuiApplication>
#include <QWidget>
#include <QWindow>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace snow_shot::platform {
namespace {
#ifdef Q_OS_WIN
bool discardLayeredWindowFrame(QWidget& window) {
    const WId id = window.internalWinId();
    const HWND hwnd = reinterpret_cast<HWND>(id); // NOLINT(performance-no-int-to-ptr)
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!(style & WS_EX_LAYERED) || IsWindowVisible(hwnd))
        return false;

    // A scrolling capture can still own display affinity while its worker drains.
    // Never change layering underneath an active exclusion.
    DWORD affinity = WDA_NONE;
    if (!GetWindowDisplayAffinity(hwnd, &affinity) || affinity != WDA_NONE)
        return false;

    // Qt presents translucent raster windows with UpdateLayeredWindowIndirect.
    // Windows retains that frame independently of QBackingStore. Reset the layer
    // while hidden, leaving Qt's geometry, opacity and window flags unchanged.
    const auto replaceStyle = [&](LONG_PTR expected, LONG_PTR next) {
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR previous = SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next);
        if (!previous && GetLastError() != ERROR_SUCCESS)
            return false;
        // Style changes dispatch synchronous messages and can be overridden.
        return previous == expected && window.internalWinId() == id &&
               GetWindowLongPtrW(hwnd, GWL_EXSTYLE) == next;
    };
    const LONG_PTR unlayered = style & ~WS_EX_LAYERED;
    return replaceStyle(style, unlayered) && replaceStyle(unlayered, style);
}
#endif

bool discardPresentedFrame(QWidget& window, WindowFrameSource source, const QBackingStore& store) {
    // The offscreen raster backend has no frame outside the Qt backing store.
    if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
        return true;
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != QStringLiteral("windows"))
        return false;
    if (source == WindowFrameSource::QtBackingStore && store.size() == QSize(0, 0))
        return true;
    return discardLayeredWindowFrame(window);
#else
    Q_UNUSED(window);
    Q_UNUSED(source);
    Q_UNUSED(store);
    return false;
#endif
}
} // namespace

bool tryReleaseHiddenWindowBuffers(QWidget& window, WindowFrameSource source) {
    if (!window.isWindow() || !window.isHidden())
        return false;
    if (!window.internalWinId())
        return !window.testAttribute(Qt::WA_WState_Created);
    auto* handle = window.windowHandle();
    auto* store = window.backingStore();
    // Cocoa defers resizes until painting. Composited widgets can also own RHI
    // resources outside the raster store. Both need the native teardown path.
    if (!handle || handle->surfaceType() != QSurface::RasterSurface || !store ||
        !discardPresentedFrame(window, source, *store))
        return false;

    // Qt restores the raster size on the next full paint, even at unchanged geometry.
    store->resize(QSize(0, 0));
    return true;
}
} // namespace snow_shot::platform
