#include "snow_shot/platform/windowpresentation.h"

#include <QBackingStore>
#include <QEvent>
#include <QGuiApplication>
#include <QWidget>
#include <QWindow>
#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#endif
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

#ifdef Q_OS_MACOS
bool discardUnpublishedRaster(QWidget& widget, QWindow& handle, QBackingStore& store) {
    // Cocoa applies a resize on beginPaint, discarding only the back buffer.
    // Once shown, Qt can retain front and spare IOSurfaces even at size zero.
    if (handle.isVisible() || handle.isExposed() || store.window() != &handle ||
        store.hasStaticContents() || widget.testAttribute(Qt::WA_WState_InPaintEvent))
        return false;
    if (!store.size().isValid())
        return true; // Qt has never received a size for this store.

    store.resize(QSize(0, 0));
    store.beginPaint({});
    const auto* device = store.paintDevice();
    const bool discarded = device && device->width() == 0 && device->height() == 0;
    store.endPaint();
    return discarded;
}
#endif

bool releaseHiddenBuffers(QWidget& window, [[maybe_unused]] WindowFrameSource source,
                          [[maybe_unused]] const QWindow* unpublished) {
    if (!window.isWindow() || !window.isHidden())
        return false;
    if (!window.internalWinId())
        return !window.testAttribute(Qt::WA_WState_Created);
    auto* handle = window.windowHandle();
    auto* store = window.backingStore();
    // Composited widgets can also own RHI resources outside the raster store.
    if (!handle || handle->surfaceType() != QSurface::RasterSurface || !store)
        return false;

    const auto backend = QGuiApplication::platformName();
#ifdef Q_OS_MACOS
    if (backend == QStringLiteral("cocoa"))
        return handle == unpublished && discardUnpublishedRaster(window, *handle, *store);
#endif
    // The offscreen backend has no frame outside the Qt backing store.
    if (backend != QStringLiteral("offscreen")) {
#ifdef Q_OS_WIN
        if (backend != QStringLiteral("windows"))
            return false;
        if ((source == WindowFrameSource::Native || store->size() != QSize(0, 0)) &&
            !discardLayeredWindowFrame(window))
            return false;
#else
        return false;
#endif
    }

    // Qt restores the raster size on the next full paint, even at unchanged geometry.
    store->resize(QSize(0, 0));
    return true;
}
} // namespace

void hideWindowForSurfaceRelease(QWidget& window) {
#ifdef Q_OS_MACOS
    if (window.isVisible() && QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        // A repaint between the empty Core Animation commit and orderOut would
        // publish the old frame again. Keep the caller's update policy on reuse.
        const QPointer<QWidget> guard(&window);
        const bool enabled = window.updatesEnabled();
        if (enabled)
            window.setUpdatesEnabled(false);
        retireScreenshotWindowPresentation(&window);
        window.hide();
        if (guard && enabled)
            guard->setUpdatesEnabled(true);
        return;
    }
#endif
    window.hide();
}

bool tryReleaseHiddenWindowBuffers(QWidget& window, WindowFrameSource source) {
    return releaseHiddenBuffers(window, source, nullptr);
}

RasterWindowPresentation::RasterWindowPresentation(QWidget& widget)
    : m_widget(widget), m_window(widget.windowHandle()) {
    // An existing handle has unknown history, even if the store looks empty.
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa"))
        m_widget.installEventFilter(this);
#endif
}

bool RasterWindowPresentation::eventFilter(QObject*, QEvent* event) {
    if (event->type() == QEvent::WinIdChange)
        observeWindow();
    else if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
        m_unpublished = false;
    return false;
}

void RasterWindowPresentation::observeWindow() {
    // Qt can recreate a native child alongside its owner. A later ID change
    // on the same QWindow must never reset its presentation history.
    auto* handle = m_widget.windowHandle();
    if (!m_widget.internalWinId() || !handle || m_window == handle)
        return;
    m_window = handle;
    auto* store = m_widget.backingStore();
    m_unpublished = m_widget.isHidden() && !handle->isVisible() && !handle->isExposed() && store &&
                    store->window() == handle && !store->size().isValid();
    if (m_unpublished) {
        // Qt can show the QWindow directly, including after a reentrant QWidget hide.
        connect(handle, &QWindow::visibleChanged, this, [this, handle] {
            if (m_window == handle)
                m_unpublished = false;
        });
    }
}

void RasterWindowPresentation::hideForRelease() {
    // A Show filter can request release before the widget receives the event.
    if (m_widget.isVisible())
        m_unpublished = false;
    hideWindowForSurfaceRelease(m_widget);
}

bool RasterWindowPresentation::tryReleaseBuffers() const {
    return releaseHiddenBuffers(m_widget, WindowFrameSource::QtBackingStore,
                                m_unpublished ? m_window.data() : nullptr);
}
} // namespace snow_shot::platform
