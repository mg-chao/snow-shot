#include "snow_shot/presentation/capture/screenshotcapturepolicy.h"

#include <QString>

#include "snow_capture.h"

namespace snow_shot::presentation::capture {

ScreenshotApiMode screenshotApiModeFromValue(const char* value) noexcept {
    if (value != nullptr) {
        const QString mode = QString::fromLatin1(value);
        if (mode == QStringLiteral("dxgi"))
            return ScreenshotApiMode::Dxgi;
        if (mode == QStringLiteral("wgc"))
            return ScreenshotApiMode::Wgc;
        if (mode == QStringLiteral("gdi"))
            return ScreenshotApiMode::Gdi;
    }
    return ScreenshotApiMode::Auto;
}

std::uint8_t nativeBackendForNormalScreenshot(ScreenshotApiMode mode) noexcept {
#ifdef Q_OS_MACOS
    Q_UNUSED(mode);
    return SNOW_CAPTURE_BACKEND_SCREEN_CAPTURE_KIT;
#else
    switch (mode) {
    case ScreenshotApiMode::Dxgi:
        return SNOW_CAPTURE_BACKEND_DXGI;
    case ScreenshotApiMode::Wgc:
        return SNOW_CAPTURE_BACKEND_WGC;
    case ScreenshotApiMode::Gdi:
        return SNOW_CAPTURE_BACKEND_GDI;
    case ScreenshotApiMode::Auto:
#if defined(Q_OS_WIN) || defined(_WIN32)
        return SNOW_CAPTURE_SCREENSHOT_BACKEND_DISPLAY_AUTO;
#else
        return SNOW_CAPTURE_BACKEND_GDI;
#endif
    }
    return SNOW_CAPTURE_BACKEND_AUTO;
#endif
}

} // namespace snow_shot::presentation::capture
