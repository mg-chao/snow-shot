#ifndef SNOW_SHOT_RECORDINGTRIMSESSION_H
#define SNOW_SHOT_RECORDINGTRIMSESSION_H

#include "recordingclipexportjob.h"
#include "recordingexportprofile.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/storage/screenshotexportvariables.h"
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QSize>
#include <future>
#include <functional>
#include <memory>
#include <optional>

class ScreenRecordingAreaWindow;
class ScreenRecordingToolbarWindow;
class RecordingTrimToolbar;
class QFileDialog;

// The media lifetime is independent of the two recording windows. Native work never joins on UI.
class RecordingTrimSession final : public QObject {
  public:
    RecordingTrimSession(ScreenRecordingAreaWindow* area, ScreenRecordingToolbarWindow* toolbar,
                         QObject* parent, bool chooseAtExport = false);
    ~RecordingTrimSession() override;
    void open(const QString& sourcePath, const QString& outputPath,
              const snow_shot::presentation::recording::RecordingExportProfile& profile,
              const snow_shot::presentation::recording::RecordingPlaybackSettings& playback,
              std::shared_ptr<SnowRecordingCapture> published, bool saveWhenReady,
              snow_shot::storage::ScreenshotExportContext exportContext);
    void exportClip(bool save);
    void detach();
    void prepareForSessionEnd();
    [[nodiscard]] bool ready() const;
    [[nodiscard]] QString phase() const;
    std::function<void(const QString&)> reportError;
    // Submission can synchronously retire this editor (auto-exit).
    std::function<void(RecordingClipExportJob*, bool copy, const QString& format,
                       qint64 durationMs)>
        submitted;
    std::function<bool()> showRenderWindow;
    std::function<void()> presentationChanged;

  private:
    enum class Phase { Preparing, Trimming };
    Phase m_phase = Phase::Preparing;
    struct OpenResult {
        SnowRecordingClip* clip = nullptr;
        QString error;
    };
    using Selection = RecordingClipSelection;
    enum class ExportKind { Save, Copy };
    void poll();
    void seek(int frame, bool play);
    void togglePlayback();
    void setSpeed(quint32 percent);
    void setBusy(bool busy);
    [[nodiscard]] Selection selection() const;
    bool setPreviewPresentation(const QString& format, quint32 volumePercent);
    void updatePresentation();
    void chooseSavePath(const Selection& selection, bool conflict = false);
    void beginExport(ExportKind kind, const Selection& selection, QString destination = {});
    void releaseMedia();
    QJsonObject diagnosticFields(const Selection& selection) const;
    void report(const QString& event, const QString& message = {}, QtMsgType level = QtInfoMsg);
    QPointer<ScreenRecordingAreaWindow> m_area;
    QPointer<ScreenRecordingToolbarWindow> m_toolbar;
    QPointer<RecordingTrimToolbar> m_panel;
    const bool m_chooseAtExport;
    QTimer m_timer;
    std::future<OpenResult> m_openFuture;
    SnowRecordingClip* m_clip = nullptr;
    snow_shot::runtime::RuntimeActivityLease m_mediaActivity;
    SnowRecordingClipInfo m_info{};
    SnowRecordingClipOptions m_options{};
    SnowRecordingClipExportOptions m_exportOptions{};
    snow_shot::presentation::recording::RecordingPlaybackSettings m_playback;
    QString m_operation;
    int m_exportAttempt = 0;
    quint64 m_revision = 0;
    quint64 m_position = 0;
    quint64 m_first = 0;
    quint64 m_end = 0;
    quint32 m_speedPercent = 100;
    quint32 m_volumePercent = 100;
    QString m_format;
    QString m_sourcePath;
    RecordingClipExportJob::PathLease m_sourceLease;
    std::shared_ptr<RecordingClipExportCache> m_cache =
        std::make_shared<RecordingClipExportCache>();
    QString m_outputPath;
    snow_shot::storage::ScreenshotExportContext m_exportContext;
    bool m_busy = true;
    bool m_detached = false;
    bool m_saveWhenReady = false;
    bool m_previewFailed = false;
    bool m_playing = false;
    QPointer<QFileDialog> m_saveDialog;
};

#endif
