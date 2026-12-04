#pragma once

#include <QFrame>

#include <functional>
#include <memory>
#include <optional>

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
    void beginImageDrag(const QMouseEvent& event, std::function<void()> click = {});
    void endImageDrag();
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    std::optional<QPoint> m_dragOrigin;
    std::unique_ptr<QObject> m_dragGesture;
    std::function<void()> m_click;
};

} // namespace snow_shot::presentation::components
