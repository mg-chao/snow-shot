#include "previewrenderer.h"
#include "snow_draw_qt/snow_canvas_image.h"

#include <QPainter>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <algorithm>

namespace snow_shot::presentation {

#ifdef Q_OS_WIN
struct PreviewFrame::Bitmap final {
    explicit Bitmap(const QSize& extent) : size(extent) {
        dc = CreateCompatibleDC(nullptr);
        if (!dc)
            return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.width();
        info.bmiHeader.biHeight = -size.height();
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (bitmap)
            previousBitmap = SelectObject(dc, bitmap);
    }
    ~Bitmap() {
        if (dc && previousBitmap && previousBitmap != HGDI_ERROR)
            SelectObject(dc, previousBitmap);
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
    }
    [[nodiscard]] bool isValid() const {
        return dc && bitmap && pixels && previousBitmap && previousBitmap != HGDI_ERROR;
    }
    [[nodiscard]] static QImage imageFor(const std::shared_ptr<Bitmap>& surface, qreal dpr = 1) {
        if (!surface || !surface->isValid())
            return {};
        QImage image(
            static_cast<uchar*>(surface->pixels), surface->size.width(), surface->size.height(),
            qsizetype(surface->size.width()) * 4, QImage::Format_ARGB32_Premultiplied,
            [](void* holder) { delete static_cast<std::shared_ptr<Bitmap>*>(holder); },
            new std::shared_ptr<Bitmap>(surface));
        image.setDevicePixelRatio(dpr);
        return image;
    }
    [[nodiscard]] bool publish(WId windowId, const QRect& target) const {
        if (!isValid() || target.size() != size)
            return false;
        const HWND hwnd = reinterpret_cast<HWND>(windowId);
        if (!hwnd)
            return false;
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (!(style & WS_EX_LAYERED))
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
        const POINT destination{target.x(), target.y()};
        const POINT source{};
        const SIZE extent{size.width(), size.height()};
        const BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        const UPDATELAYEREDWINDOWINFO update{sizeof(UPDATELAYEREDWINDOWINFO),
                                             nullptr,
                                             &destination,
                                             &extent,
                                             dc,
                                             &source,
                                             0,
                                             &blend,
                                             ULW_ALPHA,
                                             nullptr};
        return UpdateLayeredWindowIndirect(hwnd, &update) != FALSE;
    }

    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previousBitmap = nullptr;
    void* pixels = nullptr;
    QSize size;
};
#endif

bool PreviewFrame::allocate(const QSize& pixels) {
#ifdef Q_OS_WIN
    if (PinnedSurface::usesPhysicalDesktop()) {
        m_bitmap = std::make_shared<Bitmap>(pixels);
        m_image = Bitmap::imageFor(m_bitmap);
        m_overlay = {};
        m_pending = true;
        return !m_image.isNull();
    }
#endif
    m_image = snowCanvasAllocateImage(pixels, QImage::Format_ARGB32_Premultiplied);
    return !m_image.isNull();
}

void PreviewFrame::setOutputScale(qreal dpr) {
#ifdef Q_OS_WIN
    if (m_bitmap) {
        // Retag without detaching a bitmap shared with the committed frame.
        m_image = Bitmap::imageFor(m_bitmap, dpr);
        return;
    }
#endif
    m_image.setDevicePixelRatio(dpr);
}

void PreviewOverlay::compose(const QImage& base, const QRect& logicalBounds,
                             const std::function<void(QPainter&)>& paint) {
    m_patch = {};
    if (!paint || base.format() != QImage::Format_ARGB32_Premultiplied || logicalBounds.isEmpty())
        return;
    const qreal dpr = base.devicePixelRatio();
    const QRect bounds =
        QRectF(QPointF(logicalBounds.topLeft()) * dpr, QSizeF(logicalBounds.size()) * dpr)
            .toAlignedRect()
            .intersected(base.rect());
    if (bounds.isEmpty())
        return;
    m_patch = base.copy(bounds);
    if (m_patch.isNull())
        return;
    m_origin = bounds.topLeft();
    QPainter painter(&m_patch);
    painter.translate(-QPointF(m_origin) / dpr);
    paint(painter);
}

void PreviewOverlay::exchangePixels(uchar* pixels, qsizetype stride) {
    if (m_patch.isNull())
        return;
    const qsizetype bytes = m_patch.width() * qsizetype(sizeof(QRgb));
    const qsizetype offset = m_origin.x() * qsizetype(sizeof(QRgb));
    for (int y = 0; y < m_patch.height(); ++y) {
        auto* row = pixels + (m_origin.y() + y) * stride + offset;
        std::swap_ranges(row, row + bytes, m_patch.scanLine(y));
    }
}

void PreviewFrame::setOverlay(const QRect& bounds, const std::function<void(QPainter&)>& paint) {
#ifdef Q_OS_WIN
    if (!m_bitmap || (!paint && m_overlay.empty()))
        return;
    m_overlay.compose(m_image, bounds, paint);
    m_pending = true;
#else
    Q_UNUSED(bounds)
    Q_UNUSED(paint)
#endif
}

bool PreviewFrame::publish(QWidget& window, const QRect& target, bool force) {
#ifdef Q_OS_WIN
    // Qt can clip the last column of an odd translucent client at fractional DPI.
    if (m_bitmap && (force || m_pending || !m_overlay.empty())) {
        // Only the readout rectangle needs extra storage. The GUI thread owns
        // the DIB and restores the original pixels after the synchronous upload.
        auto* pixels = static_cast<uchar*>(m_bitmap->pixels);
        const auto stride = m_image.bytesPerLine();
        m_overlay.exchangePixels(pixels, stride);
        const auto restore = qScopeGuard([&] { m_overlay.exchangePixels(pixels, stride); });
        if (!m_bitmap->publish(window.internalWinId(), target))
            return false;
        m_pending = false;
    }
#else
    Q_UNUSED(window)
    Q_UNUSED(target)
    Q_UNUSED(force)
#endif
    return true;
}

} // namespace snow_shot::presentation
