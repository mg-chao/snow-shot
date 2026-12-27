#include "snow_shot/platform/windowcaptureexclusion.h"

#include <QOperatingSystemVersion>
#ifdef Q_OS_WIN
#include "windows/captureexclusioncomposition.h"
#endif

namespace snow_shot::platform {

namespace {
bool detectWindowCaptureExclusion() {
#ifdef SNOW_SHOT_TEST_HOOKS
    const auto profile = qgetenv("SNOW_SHOT_TEST_WINDOW_EXCLUSION");
    if (profile == "0" || profile == "1")
        return profile == "1";
#endif
#ifdef Q_OS_WIN
    const auto version = QOperatingSystemVersion::current();
    return windows::detail::supportsDisplayAffinityExclusion(version.majorVersion(),
                                                             version.microVersion());
#elif defined(Q_OS_MACOS)
    return true;
#else
    return false;
#endif
}
} // namespace

bool supportsWindowCaptureExclusion() {
    // The settings registry and all capture sessions share a single process profile.
    static const bool supported = detectWindowCaptureExclusion();
    return supported;
}

void prepareWindowForCaptureExclusion(QWidget* window, WindowCaptureRegionProvider region) {
#ifdef Q_OS_WIN
    // Registration is lazy. Only a failed native affinity call may change presentation.
    if (window && !windows::detail::allowsCaptureExclusionComposition(window))
        window->setProperty(windows::detail::captureExclusionCompositionFallbackProperty,
                            QVariant::fromValue(std::move(region)));
#else
    Q_UNUSED(window)
    Q_UNUSED(region)
#endif
}

} // namespace snow_shot::platform
