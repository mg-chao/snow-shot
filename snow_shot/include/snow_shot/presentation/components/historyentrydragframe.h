#pragma once

#include <QFrame>
#include <QPointer>

#include <memory>
#include <optional>

class QAbstractButton;

namespace snow_shot::presentation::components {

class HistoryEntryDragFrame : public QFrame {
    Q_OBJECT

  public:
    explicit HistoryEntryDragFrame(QWidget* parent);
    ~HistoryEntryDragFrame() override;

  signals:
    // The gesture is destroyed when the originating press ends or its widget disappears.
    void imageDragRequested(QObject* gesture);

  protected:
    bool beginEntryPress(const QMouseEvent& event, QAbstractButton* selection,
                         QAbstractButton* middleAction);
    void endImageDrag();
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    std::optional<QPoint> m_dragOrigin;
    std::unique_ptr<QObject> m_dragGesture;
    Qt::MouseButton m_button = Qt::NoButton;
    QPointer<QAbstractButton> m_click;
};

} // namespace snow_shot::presentation::components
