#include "snow_shot/presentation/components/historyentrydragframe.h"

#include <QAbstractButton>
#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWindow>

namespace snow_shot::presentation::components {

HistoryEntryDragFrame::HistoryEntryDragFrame(QWidget* parent) : QFrame(parent) {}

HistoryEntryDragFrame::~HistoryEntryDragFrame() {
    endImageDrag();
}

bool HistoryEntryDragFrame::beginEntryPress(const QMouseEvent& event, QAbstractButton* selection,
                                            QAbstractButton* middleAction) {
    if (event.button() != Qt::LeftButton && !(event.button() == Qt::MiddleButton && middleAction))
        return false;
    m_button = event.button();
    m_dragOrigin = event.globalPosition().toPoint();
    m_click = m_button == Qt::LeftButton ? selection : middleAction;
    qApp->installEventFilter(this);
    return true;
}

void HistoryEntryDragFrame::endImageDrag() {
    if (!m_dragOrigin)
        return;
    qApp->removeEventFilter(this);
    m_dragOrigin.reset();
    m_button = Qt::NoButton;
    m_click.clear();
    m_dragGesture.reset();
}

bool HistoryEntryDragFrame::eventFilter(QObject* watched, QEvent* event) {
    if (!m_dragOrigin)
        return QFrame::eventFilter(watched, event);

    const auto type = event->type();
    if (type == QEvent::MouseButtonRelease &&
        static_cast<QMouseEvent*>(event)->button() == m_button) {
        // Qt delivers the window release before forwarding it to the pressed widget.
        if (m_click && !m_dragGesture && watched == window()->windowHandle())
            return false;

        const auto* mouse = static_cast<QMouseEvent*>(event);
        const bool clicked =
            !m_dragGesture && watched == this && QRectF(rect()).contains(mouse->position());
        const auto click = m_click;
        endImageDrag();
        if (clicked && click) {
            event->accept();
            click->click();
            return true;
        }
    } else if (type == QEvent::MouseButtonPress ||
               ((type == QEvent::ShortcutOverride || type == QEvent::KeyPress) &&
                static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) ||
               (type == QEvent::Hide && watched == this) ||
               (type == QEvent::WindowDeactivate && watched == window())) {
        endImageDrag();
    } else if (type == QEvent::MouseMove) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (!mouse->buttons().testFlag(m_button)) {
            endImageDrag();
        } else if (!m_dragGesture &&
                   (mouse->globalPosition().toPoint() - *m_dragOrigin).manhattanLength() >=
                       QApplication::startDragDistance()) {
            if (m_button == Qt::MiddleButton) {
                endImageDrag();
                return false;
            }
            m_dragGesture = std::make_unique<QObject>();
            emit imageDragRequested(m_dragGesture.get());
            return false;
        }
    }
    return QFrame::eventFilter(watched, event);
}

} // namespace snow_shot::presentation::components
