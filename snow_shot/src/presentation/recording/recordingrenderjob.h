#ifndef SNOW_SHOT_RECORDINGRENDERJOB_H
#define SNOW_SHOT_RECORDINGRENDERJOB_H

#include "snow_recording.h"
#include "recordingexporttask.h"
#include <QRect>
#include <functional>
#include <memory>

class QScreen;
class QWidget;

// Owns one immutable source and its serial render attempts independently of the
// recording selection windows. All potentially blocking native disposal is off-thread.
class RecordingRenderJob final : public RecordingExportTask {
  public:
    // Acquire the file reservation as soon as native finalization returns, before GUI handoff.
    struct PlaybackSource {
        using Prepare = std::function<SnowRecordingResult(SnowRecordingSource**)>;
        explicit PlaybackSource(
            SnowRecordingSource* source,
            snow_shot::presentation::recording::RecordingPathLease reservation = {});
        PlaybackSource(snow_shot::presentation::recording::RecordingPathLease reservation,
                       Prepare retry);
        snow_shot::presentation::recording::RecordingPathLease lease;
        std::unique_ptr<SnowRecordingSource, decltype(&snow_recording_source_destroy)> handle;
        QString path;
        Prepare retryPreparation;
    };
    RecordingRenderJob(PlaybackSource source, bool showDialog, QScreen* screen, QObject* parent,
                       const QRect& anchorGeometry = {});
    struct Mp4Upgrade {
        QString path;
        std::shared_ptr<SnowRecordingCapture> published;
        SnowRecordingClipOptions capture;
        uint32_t preset;
    };
    RecordingRenderJob(Mp4Upgrade upgrade, bool showDialog, QScreen* screen, QObject* parent,
                       const QRect& anchorGeometry);
    ~RecordingRenderJob() override;
    void setFailurePolicy(FailurePolicy policy) override;
    // Retain native work until process exit; terminal shutdown must not cancel or join it.
    void prepareForSessionEnd() override;
    bool cancel() override;
    bool retry() override;
    bool useOriginalRecording() override;
    bool release(bool discard) override;
    [[nodiscard]] RecordingExportState state() const override;

  private:
    void showQueued() override;
    void begin(bool wasQueued) override;
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif
