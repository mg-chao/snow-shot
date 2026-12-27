#ifndef SNOW_SHOT_RECORDINGEFFECTPREVIEW_H
#define SNOW_SHOT_RECORDINGEFFECTPREVIEW_H

#include "snow_draw_qt/snow_canvas_custom_renderer.h"
#include "recordingeffectssource.h"
#include "snow_shot/presentation/recordingkeyboardoptions.h"
#include <QColor>
#include <QImage>
#include <QObject>
#include <QRect>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

class CanvasStatusReadout;
class RecordingStatusPrompt;
class ScreenRecordingAreaWindow;

struct RecordingPreviewScene {
    QRect capture;
    QSize output;
    QColor trail{Qt::transparent};
    QColor click{Qt::transparent};
    snow_shot::presentation::RecordingKeyboardOptions keyboard{};
    int trailDurationMs = 500;
    QColor highlight{Qt::transparent};
    bool recordMouseClicks = false;
    bool recordMouseScrolling = false;
    int highlightRadius = 41;
    uint32_t playbackOverlay = 0;
    QColor progressBarColor{22, 119, 255};
    int progressBarSize = 12;
    SnowWebcam* webcam = nullptr;

    bool operator==(const RecordingPreviewScene&) const = default;

    [[nodiscard]] bool motionEnabled() const {
        return trail.alpha() != 0 || click.alpha() != 0 || keyboard.visible ||
               highlight.alpha() != 0 || recordMouseClicks || recordMouseScrolling ||
               webcam != nullptr;
    }
};

// Moving the webcam changes its layout without replacing the input stream.
struct RecordingPreviewWebcamLayout {
    int size = 150;
    uint32_t shape = 0;
    QPoint offset{48, 48};
    uint32_t orientation = 0;

    bool operator==(const RecordingPreviewWebcamLayout&) const = default;
};

class RecordingEffectPreview final : public QObject, public SnowCanvasCustomRenderer {
  public:
    RecordingEffectPreview(ScreenRecordingAreaWindow& area,
                           std::unique_ptr<RecordingEffectsSource> source = {});
    ~RecordingEffectPreview() override;
    void configure(const RecordingPreviewScene& scene,
                   const RecordingPreviewWebcamLayout& layout = {});
    void setEligible(bool eligible);
    void setStatusPrompts(bool enabled, const QString& format, bool microphone, bool systemAudio,
                          bool showWithoutPreview = false);
    void stopAndClear(bool present = false);
    void prepareForSessionEnd();
    [[nodiscard]] bool active() const;
    [[nodiscard]] quint64 generation() const;
    [[nodiscard]] bool hasFrame() const;
    std::function<void(const QString&)> reportError;
    void renderBeforeCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override;
    void renderAfterCanvas(QPainter& painter, const SnowCanvasRenderContext& context) override;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void synchronize();
    void receiveFrame();
    void clearFrame();
    void clearPlaybackFrame();
    void updateReadout();
    void updateWebcamControl();
    [[nodiscard]] QTransform outputToCanvas(const QSize& output) const;
    [[nodiscard]] QRegion frameRegion(const RecordingEffectsFrame& frame) const;
    ScreenRecordingAreaWindow& m_area;
    std::unique_ptr<RecordingEffectsSource> m_source;
    CanvasStatusReadout* m_readout;
    RecordingStatusPrompt* m_statusPrompt;
    bool m_showStatusPrompts = true;
    bool m_showStatusWithoutPreview = false;
    bool m_previewVisible = false;
    QTimer m_configurationTimer;
    RecordingPreviewScene m_scene;
    RecordingPreviewWebcamLayout m_webcamLayout;
    std::shared_ptr<RecordingEffectsFrame> m_playbackFrame;
    bool m_playbackDirty = true;
    bool m_eligible = false;
    bool m_running = false;
    bool m_sessionEnding = false;
    bool m_failed = false;
    bool m_configurationDirty = true;
    bool m_webcamLayoutDirty = false;
    bool m_windowBlocked = false;
    quint64 m_generation = 0;
    std::atomic<bool> m_notificationPending = false;
    std::shared_ptr<RecordingEffectsFrame> m_frame;
};

#endif // SNOW_SHOT_RECORDINGEFFECTPREVIEW_H
