#ifndef SNOW_SHOT_RECORDINGRENDERJOB_H
#define SNOW_SHOT_RECORDINGRENDERJOB_H

#include "snow_recording.h"
#include <QJsonObject>
#include <QObject>
#include <QRect>
#include <functional>
#include <memory>

class QScreen;
class QWidget;

// Owns one immutable source and its serial render attempts independently of the
// recording selection windows. All potentially blocking native disposal is off-thread.
class RecordingRenderJob final : public QObject {
  public:
    enum class Outcome { Succeeded, UsedOriginal, Kept, Discarded };
    enum class FailurePolicy { AwaitDecision, KeepSource };
    RecordingRenderJob(SnowRecordingSource* source, bool showDialog, QScreen* screen,
                       QObject* parent, const QRect& anchorGeometry = {},
                       QWidget* windowOwner = nullptr, bool originalAvailable = false);
    ~RecordingRenderJob() override;
    void start();
    // Detach before the recording area is hidden or destroyed, preserving the job's UI.
    void detachWindowOwner();
    void setFailurePolicy(FailurePolicy policy);
    // Retain native work until process exit; terminal shutdown must not cancel or join it.
    void prepareForSessionEnd();
    bool cancel();
    bool retry();
    bool useOriginalRecording();
    bool release(bool discard);
    [[nodiscard]] QJsonObject state() const;
    [[nodiscard]] QString sourcePath() const;
    [[nodiscard]] QString error() const;
    std::function<void()> changed;
    std::function<void(Outcome)> finished;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif
