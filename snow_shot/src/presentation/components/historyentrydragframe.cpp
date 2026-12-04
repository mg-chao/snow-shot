#include "snow_shot/presentation/components/historyentrydragframe.h"

#include "widgets/image.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>

#include <utility>

namespace snow_shot::presentation::components {

HistoryEntryDragFrame::HistoryEntryDragFrame(QWidget* parent) : QFrame(parent) {}

HistoryEntryDragFrame::~HistoryEntryDragFrame() {
    endImageDrag();
}

void HistoryEntryDragFrame::setDragImage(adqt::widgets::AdImageLoader* loader, const QUrl& source) {
    if (m_dragLoader == loader && m_dragSource == source)
        return;
    endImageDrag();
    m_dragLoader = loader;
    m_dragSource = source;
}

bool HistoryEntryDragFrame::hasDragImage() const {
    return m_dragLoader && !m_dragSource.isEmpty();
}

void HistoryEntryDragFrame::beginImageDrag(const QMouseEvent& event, std::function<void()> click) {
    m_dragOrigin = event.globalPosition().toPoint();
    m_click = std::move(click);
    qApp->installEventFilter(this);
}

void HistoryEntryDragFrame::endImageDrag() {
    if (!m_dragOrigin)
        return;
    qApp->removeEventFilter(this);
    m_dragOrigin.reset();
    m_click = {};
    m_dragGesture.reset();
}

void HistoryEntryDragFrame::loadDragImage() {
    m_dragGesture = std::make_unique<QObject>();
    if (!hasDragImage())
        return;
    auto* reply = m_dragLoader->load(m_dragSource, {}, m_dragGesture.get());
    if (!reply)
        return;
    const auto ready = [this, reply] {
        const QImage image = reply->image();
        reply->deleteLater();
        if (!image.isNull())
            emit imageDragRequested(m_dragGesture.get(), image);
    };
    if (reply->isFinished())
        ready();
    else
        connect(reply, &adqt::widgets::AdImageReply::finished, m_dragGesture.get(), ready);
}

bool HistoryEntryDragFrame::eventFilter(QObject* watched, QEvent* event) {
    if (!m_dragOrigin)
        return QFrame::eventFilter(watched, event);

    const auto type = event->type();
    if (type == QEvent::MouseButtonRelease &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const bool clicked =
            !m_dragGesture && watched == this && QRectF(rect()).contains(mouse->position());
        auto click = clicked ? std::move(m_click) : std::function<void()>{};
        endImageDrag();
        if (click) {
            event->accept();
            click();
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
        if (!mouse->buttons().testFlag(Qt::LeftButton)) {
            endImageDrag();
        } else if (!m_dragGesture &&
                   (mouse->globalPosition().toPoint() - *m_dragOrigin).manhattanLength() >=
                       QApplication::startDragDistance()) {
            loadDragImage();
            return false;
        }
    }
    return QFrame::eventFilter(watched, event);
}

} // namespace snow_shot::presentation::components
