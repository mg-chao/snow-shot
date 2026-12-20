#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTRECORDINGWORKFLOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTRECORDINGWORKFLOW_H

#include <QObject>
#include <QPointer>
#include <QRect>
#include <QTimer>

#include <functional>

namespace snow_shot::presentation::recording {

struct ScreenshotRecordingWorkflowContext {
    QObject& owner;
    std::function<bool()> ensureRecording;
    std::function<void()> cancelCapture;
    std::function<void(const QRect&)> openRecording;
};

inline void startScreenshotRecording(const QRect& selection, const QPoint& canvasOrigin,
                                     const ScreenshotRecordingWorkflowContext& context) {
    if (selection.isEmpty() || !context.ensureRecording()) {
        return;
    }
    const QRect recordingRegion = selection.translated(canvasOrigin);
    const QPointer<QObject> owner(&context.owner);
    context.cancelCapture();
    if (!owner)
        return;
    QTimer::singleShot(
        0, owner, [open = context.openRecording, recordingRegion]() { open(recordingRegion); });
}

} // namespace snow_shot::presentation::recording

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTRECORDINGWORKFLOW_H
