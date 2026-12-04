#pragma once

#include <QFrame>
#include <QPointer>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>

namespace adqt::widgets {
class AdImageLoader;
}

namespace snow_shot::presentation::components {

class HistoryEntryDragFrame : public QFrame {
    Q_OBJECT

  public:
    explicit HistoryEntryDragFrame(QWidget* parent);
    ~HistoryEntryDragFrame() override;

    void setDragImage(adqt::widgets::AdImageLoader* loader, const QUrl& source);

  signals:
    // The gesture is destroyed when the originating press ends or its widget disappears.
    void imageDragRequested(QObject* gesture, const QImage& image);

  protected:
    [[nodiscard]] bool hasDragImage() const;
    void beginImageDrag(const QMouseEvent& event, std::function<void()> click = {});
    void endImageDrag();
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void loadDragImage();

    QPointer<adqt::widgets::AdImageLoader> m_dragLoader;
    QUrl m_dragSource;
    std::optional<QPoint> m_dragOrigin;
    std::unique_ptr<QObject> m_dragGesture;
    std::function<void()> m_click;
};

} // namespace snow_shot::presentation::components
