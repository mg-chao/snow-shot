#ifndef SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H
#define SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H

#include <QRegion>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>

namespace snow_shot::platform {

[[nodiscard]] bool supportsWindowCaptureExclusion();

// Opt in a translucent surface that tolerates native window replacement. An optional
// provider can supply exact coverage in physical client pixels after painting.
// Return nullopt whenever coverage must be derived from the backing image.
using WindowCaptureRegionProvider = std::function<std::optional<QRegion>()>;
void prepareWindowForCaptureExclusion(QWidget* window, WindowCaptureRegionProvider region = {});

// Call just before hiding a one-shot window. The setting lasts for its native lifetime.
[[nodiscard]] bool disableWindowTransitionsForCapture(QWidget* window);
[[nodiscard]] bool setWindowExcludedFromCapture(QWidget* window, bool excluded);
[[nodiscard]] std::optional<std::uint32_t> captureWindowId(QWidget* window);

} // namespace snow_shot::platform

#endif // SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H
