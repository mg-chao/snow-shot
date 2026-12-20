#pragma once

class QWidget;

namespace snow_shot::platform {
// Native publishers can retain a frame even when the Qt backing store is empty.
enum class WindowFrameSource { QtBackingStore, Native };

// Call only after hiding a top-level widget. A false result requires retiring the
// native surface before reuse, including after a partially applied platform reset.
[[nodiscard]] bool tryReleaseHiddenWindowBuffers(QWidget& window, WindowFrameSource source);
} // namespace snow_shot::platform
