#ifndef SNOW_SHOT_RECORDINGTRIMTOOLBAR_H
#define SNOW_SHOT_RECORDINGTRIMTOOLBAR_H

#include "snow_shot/presentation/screenshottoolbarmainpanel.h"
#include <functional>
#include <optional>

class QSlider;
namespace adqt::widgets {
class AdSelect;
class AdPopover;
} // namespace adqt::widgets

class RecordingTrimToolbar final : public ScreenshotToolbarPanel,
                                   public adqt::widgets::AdControlScaleParticipant {
  public:
    explicit RecordingTrimToolbar(QWidget* parent = nullptr, QWidget* recordingArea = nullptr);
    void setExportFormat(const QString& format, bool canChoose);
    void setVolumePercent(quint32 percent);
    void setTimeline(int frames, quint64 duration, std::function<quint64(int)> boundary);
    void setPosition(quint64 position);
    void setPlaying(bool playing);
    void setPlaybackAvailable(bool available);
    void setSpeedPercent(quint32 percent);
    [[nodiscard]] quint32 speedPercent() const;
    [[nodiscard]] int firstFrame() const;
    [[nodiscard]] int endFrame() const;
    QSize sizeHint() const override;
    void prepareControlScale(const adqt::widgets::AdControlScaleContext&) override {}
    void commitControlScale(const adqt::widgets::AdControlScaleContext& context) override;
    std::function<void()> replayRequested;
    std::function<void()> playbackToggleRequested;
    std::function<void(int)> seekRequested;
    std::function<void(int, int, int)> rangeChanged;
    std::function<void(quint32)> speedChanged;
    std::function<bool(std::optional<quint32>)> volumePreviewChanged;
    std::function<void(quint32)> volumeChanged;
    std::function<void(const QString&)> formatChanged;

  protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void changeEvent(QEvent*) override;
    void hideEvent(QHideEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;

  private:
    void retranslate();
    void updatePlaybackControl();
    void updateVolumeText();
    [[nodiscard]] int formatControlsWidth() const;
    void layoutHandles();
    void moveHandle(QSlider* handle, const QPointF& position);
    [[nodiscard]] qreal xForFrame(int frame) const;
    [[nodiscard]] int frameAt(qreal x) const;
    [[nodiscard]] QRectF trackRect() const;
    adqt::widgets::AdButton* m_replay = nullptr;
    adqt::widgets::AdButton* m_playPause = nullptr;
    adqt::widgets::AdSelect* m_speed = nullptr;
    adqt::widgets::AdSelect* m_format = nullptr;
    adqt::widgets::AdButton* m_volume = nullptr;
    adqt::widgets::AdPopover* m_volumePopover = nullptr;
    QString m_exportFormat = QStringLiteral("mp4");
    quint32 m_volumePercent = 100;
    bool m_canChooseFormat = false;
    QSlider* m_first = nullptr;
    QSlider* m_end = nullptr;
    QSlider* m_dragging = nullptr;
    QSlider* m_hovered = nullptr;
    std::function<quint64(int)> m_boundary;
    int m_frames = 1;
    quint64 m_duration = 1;
    quint64 m_position = 0;
    bool m_playing = false;
    qreal m_scale = 1.0;
    qreal m_dragOffset = 0.0;
};

#endif
