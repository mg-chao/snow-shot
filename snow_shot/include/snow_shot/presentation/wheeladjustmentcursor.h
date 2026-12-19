#pragma once

#include <QCursor>

class QWidget;

namespace snow_shot::presentation {

[[nodiscard]] QCursor wheelAdjustmentCursor(qreal devicePixelRatio);
// Install once on controls that accept wheel input whenever they are enabled.
void installWheelAdjustmentCursor(QWidget* widget);

} // namespace snow_shot::presentation
