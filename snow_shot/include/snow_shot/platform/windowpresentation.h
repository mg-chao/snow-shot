#pragma once

#include <QObject>
#include <QPointer>

class QWidget;
class QWindow;

namespace snow_shot::platform {
// Detach a retiring frame while it is still visible to the compositor.
// Ordinary temporary hides should keep using QWidget::hide().
void hideWindowForSurfaceRelease(QWidget& window);

// Native publishers can retain a frame even when the Qt backing store is empty.
enum class WindowFrameSource { QtBackingStore, Native };

// A false result requires retiring the native surface before reuse, including
// after a partially applied platform reset.
[[nodiscard]] bool tryReleaseHiddenWindowBuffers(QWidget& window, WindowFrameSource source);

// For raster widgets that prepare pixels while hidden and never flush before
// show. Only an observed, newly created window can qualify for in-place reuse.
class RasterWindowPresentation final : public QObject {
  public:
    explicit RasterWindowPresentation(QWidget& widget);

    void hideForRelease();
    [[nodiscard]] bool tryReleaseBuffers() const;

  private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void observeWindow();

    QWidget& m_widget;
    QPointer<QWindow> m_window;
    bool m_unpublished = false;
};
} // namespace snow_shot::platform
