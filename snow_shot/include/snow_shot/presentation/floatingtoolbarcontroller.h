#ifndef SNOW_SHOT_PRESENTATION_FLOATINGTOOLBARCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_FLOATINGTOOLBARCONTROLLER_H

#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include <QObject>
#include <functional>
#include <memory>

class QScreen;
class QWidget;

namespace snow_shot::platform {
class FocusedWindowMonitor;
}

namespace snow_shot::presentation {
class ImageStitchingImportReservation;
enum class FloatingToolbarImageAction { Stitch, Split, Edit };

class FloatingToolbarController final : public QObject {
    Q_OBJECT
  public:
    using FullscreenDetector = std::function<bool(QScreen*)>;
    explicit FloatingToolbarController(platform::FocusedWindowMonitor& monitor,
                                       FullscreenDetector detector = {}, QObject* parent = nullptr);
    ~FloatingToolbarController() override;
    void refreshConfiguration();
    // Each producer owns a stable key. Restoring is deferred so capture-to-recording
    // transitions and overlapping acquisitions cannot briefly show the desktop surface.
    // The caller runs the returned compositor wait before acquiring desktop pixels.
    [[nodiscard]] std::function<void()> beginCaptureActivity(const QString& source);
    void setCaptureActive(const QString& source, bool active);
    void shutdown();
    [[nodiscard]] bool ownsIdleSurface(const QWidget* widget) const;
    [[nodiscard]] bool blocksMemoryTrimming() const;

  signals:
    void actionRequested(const QString& action);
    void customizeRequested();
    void contentDropped(ScreenshotClipboardContentSnapshot snapshot, QStringList paths);
    void imageContentDropped(FloatingToolbarImageAction action,
                             ScreenshotClipboardContentSnapshot snapshot, QStringList paths,
                             std::shared_ptr<ImageStitchingImportReservation> reservation);

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace snow_shot::presentation
#endif
