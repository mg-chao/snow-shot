#pragma once

#include <QCursor>

namespace snow_shot::platform::macos {
// Qt's native crosshair has no pixmap. Rasterize it only for custom drawing feedback.
[[nodiscard]] QCursor crosshairBitmap(qreal devicePixelRatio);
} // namespace snow_shot::platform::macos
