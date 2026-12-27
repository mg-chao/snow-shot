#ifndef SNOW_SHOT_PLATFORM_WINDOWS_CAPTUREEXCLUSIONCOMPOSITION_H
#define SNOW_SHOT_PLATFORM_WINDOWS_CAPTUREEXCLUSIONCOMPOSITION_H

#include "snow_shot/platform/windowcaptureexclusion.h"
#include <QImage>
#include <QOperatingSystemVersion>
#include <QRegion>
#include <QVariant>
#include <QWidget>
#include <qt_windows.h>

namespace snow_shot::platform::windows::detail {

// Earlier Windows versions silently interpret WDA_EXCLUDEFROMCAPTURE as WDA_MONITOR.
constexpr bool supportsDisplayAffinityExclusion(int majorVersion, int buildNumber) {
    return majorVersion > 10 ||
           (majorVersion == 10 &&
            buildNumber >= QOperatingSystemVersion::Windows10_2004.microVersion());
}

constexpr bool supportsCaptureExclusionCompositionFallback(int majorVersion, int buildNumber) {
    return majorVersion == 10 && supportsDisplayAffinityExclusion(majorVersion, buildNumber) &&
           buildNumber < QOperatingSystemVersion::Windows11_24H2.microVersion();
}

struct CaptureExclusionResult {
    bool succeeded;
    DWORD error;
};

// Coverage belongs to one native surface at one device pixel ratio. Invalidate
// its storage as well as its identity when that surface is retired or changes.
class CaptureExclusionRegionCache {
  public:
    void invalidate() {
        m_hwnd = nullptr;
        m_region = {};
    }

    bool matches(HWND hwnd, const QRegion& region) const {
        return m_hwnd == hwnd && m_region == region;
    }

    void remember(HWND hwnd, const QRegion& region) {
        m_hwnd = hwnd;
        m_region = region;
    }

    bool isEmpty() const {
        return m_hwnd == nullptr && m_region.isEmpty();
    }

  private:
    HWND m_hwnd = nullptr;
    QRegion m_region;
};

template <typename Setter, typename Fallback>
bool setCaptureExclusionWithCompositionFallback(bool excluded, int majorVersion, int buildNumber,
                                                Setter setAffinity, Fallback applyFallback) {
    if (excluded && !supportsDisplayAffinityExclusion(majorVersion, buildNumber))
        return false;
    const auto result = setAffinity();
    if (result.succeeded) {
        return true;
    }
    if (!excluded || result.error != ERROR_NOT_ENOUGH_MEMORY ||
        !supportsCaptureExclusionCompositionFallback(majorVersion, buildNumber) ||
        !applyFallback()) {
        return false;
    }
    return setAffinity().succeeded;
}

inline constexpr char captureExclusionCompositionFallbackProperty[] =
    "snowCaptureExclusionCompositionFallback";

inline bool allowsCaptureExclusionComposition(const QWidget* window) {
    return window && window->property(captureExclusionCompositionFallbackProperty).isValid();
}

inline WindowCaptureRegionProvider captureExclusionRegionProvider(const QWidget* window) {
    return window->property(captureExclusionCompositionFallbackProperty)
        .value<WindowCaptureRegionProvider>();
}

// Native pixel coverage, including every nonzero antialiased/shadow alpha value.
QRegion captureExclusionAlphaRegion(const QImage& image);
bool usesCaptureExclusionComposition(const QWidget* window);
bool applyCaptureExclusionCompositionFallback(QWidget* window);

} // namespace snow_shot::platform::windows::detail

#endif // SNOW_SHOT_PLATFORM_WINDOWS_CAPTUREEXCLUSIONCOMPOSITION_H
