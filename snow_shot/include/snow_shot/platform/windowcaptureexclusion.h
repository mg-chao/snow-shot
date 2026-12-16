#ifndef SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H
#define SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H

#include <QWidget>

#include <cstdint>
#include <optional>

namespace snow_shot::platform {

// Call just before hiding a one-shot window. The setting lasts for its native lifetime.
[[nodiscard]] bool disableWindowTransitionsForCapture(QWidget* window);
[[nodiscard]] bool setWindowExcludedFromCapture(QWidget* window, bool excluded);
[[nodiscard]] std::optional<std::uint32_t> captureWindowId(QWidget* window);

} // namespace snow_shot::platform

#endif // SNOW_SHOT_PLATFORM_WINDOWCAPTUREEXCLUSION_H
