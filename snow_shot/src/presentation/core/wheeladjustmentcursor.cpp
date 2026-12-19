#include "snow_shot/presentation/wheeladjustmentcursor.h"

#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "icon_renderer.h"

#include <QApplicationStatic>
#include <QEvent>
#include <QMap>
#include <QWidget>

namespace snow_shot::presentation {
namespace {
void updateWheelCursor(QWidget* widget) {
    if (!widget->isEnabled())
        return;
    const auto cursor = wheelAdjustmentCursor(widget->devicePixelRatioF());
    if (widget->cursor() != cursor)
        widget->setCursor(cursor);
}

class WheelCursorCache final : public QObject {
  public:
    QMap<qreal, QCursor> cursors;

    bool eventFilter(QObject* watched, QEvent* event) override {
        auto* widget = static_cast<QWidget*>(watched);
        const auto type = event->type();
        if (type == QEvent::EnabledChange && !widget->isEnabled()) {
            // Return cursor ownership to the control for its disabled state.
            widget->unsetCursor();
        } else if (type == QEvent::DevicePixelRatioChange || type == QEvent::Show ||
                   type == QEvent::EnabledChange) {
            updateWheelCursor(widget);
        }
        return false;
    }
};

Q_APPLICATION_STATIC(WheelCursorCache, cache)
} // namespace

QCursor wheelAdjustmentCursor(qreal devicePixelRatio) {
    auto& cursors = cache->cursors;
    const auto found = cursors.constFind(devicePixelRatio);
    if (found != cursors.cend())
        return *found;
    const auto cursor = adqt::icons::makeCursor(icons::custom::cursor::WheelAdjustmentCursor(),
                                                QSize(32, 32), QPoint(3, 3), devicePixelRatio);
    return *cursors.insert(devicePixelRatio, cursor);
}

void installWheelAdjustmentCursor(QWidget* widget) {
    widget->installEventFilter(cache());
    updateWheelCursor(widget);
}
} // namespace snow_shot::presentation
