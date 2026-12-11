#ifndef SNOW_SHOT_RECORDINGRENDERJOB_H
#define SNOW_SHOT_RECORDINGRENDERJOB_H

#include "snow_recording.h"
#include "recordingexporttask.h"
#include <QJsonObject>
#include <QObject>
#include <QRect>
#include <functional>
#include <memory>

class QScreen;
class QWidget;

// Owns one immutable source and its serial render attempts independently of the
// recording selection windows. All potentially blocking native disposal is off-thread.
class RecordingRenderJob final : public RecordingExportTask {
  public:
    RecordingRenderJob(SnowRecordingSource* source, bool showDialog, QScreen* screen,
                       QObject* parent, const QRect& anchorGeometry = {},
                       bool originalAvailable = false);
    struct Mp4Upgrade {
        QString path;
        SnowRecordingClipOptions capture;
        uint32_t preset;
    };
    RecordingRenderJob(Mp4Upgrade upgrade, bool showDialog, QScreen* screen, QObject* parent,
                       const QRect& anchorGeometry);
    ~RecordingRenderJob() override;
    void start() override;
    void setFailurePolicy(FailurePolicy policy) override;
    // Retain native work until process exit; terminal shutdown must not cancel or join it.
    void prepareForSessionEnd() override;
    bool cancel() override;
    bool retry() override;
    bool useOriginalRecording() override;
    bool release(bool discard) override;
    [[nodiscard]] QJsonObject state() const override;
    [[nodiscard]] QString sourcePath() const override;
    [[nodiscard]] QString error() const override;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif
