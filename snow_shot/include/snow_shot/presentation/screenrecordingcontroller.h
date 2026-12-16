#ifndef SNOW_SHOT_PRESENTATION_SCREENRECORDINGCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENRECORDINGCONTROLLER_H

#include "snow_shot/presentation/screenshottoolpalette.h"

#include <QObject>
#include <QRect>
#include <QJsonObject>

#include <chrono>
#include <memory>
#include <functional>

class RecordingEffectsSource;
namespace snow_shot::platform {
struct FileManagerLauncher;
}
namespace snow_shot::presentation {
struct AppPermissionSnapshot;
}

class ScreenRecordingController final : public QObject {
    Q_OBJECT

  public:
    explicit ScreenRecordingController(QObject* parent = nullptr);
    using EffectsSourceFactory = std::function<std::unique_ptr<RecordingEffectsSource>()>;
    ScreenRecordingController(EffectsSourceFactory effectsSourceFactory, QObject* parent = nullptr);
    ~ScreenRecordingController() override;

    // The region is in desktop points on macOS and physical pixels on Windows.
    void open(const QRect& recordingRegion);
    void openAudioRecorder();
    using PermissionCheck =
        std::function<bool(bool screen, bool microphone, bool input, bool notify)>;
    void setPermissionCheck(PermissionCheck check);
#ifdef Q_OS_MACOS
    void
    setPreviewPermissionSnapshot(const snow_shot::presentation::AppPermissionSnapshot& snapshot);
#endif
    bool isOpen() const;
    bool isRecording() const;
    [[nodiscard]] bool blocksMemoryTrimming() const;
    [[nodiscard]] bool hasPendingExports() const;
    void startRecording();
    void stopRecordingAndCopy();
    void openRecordingFolder();
    // Terminal session shutdown: preserve media without dialogs or an event loop.
    void prepareForSessionEnd(int timeoutMs);
    void offerRecordingRecovery(const QStringList& markers);
    // The same recording lifecycle as the UI, with per-session options that do not
    // overwrite user preferences. Errors are reported in state instead of modal dialogs.
    [[nodiscard]] QJsonObject automationState() const;
    [[nodiscard]] bool startAutomation(const QRect& region, const QJsonObject& options,
                                       QString* error);
    [[nodiscard]] bool controlAutomation(const QString& action, const QJsonObject& payload,
                                         QString* error);
    bool controlExportTask(const QString& taskId, const QString& action);
    void detachAutomation(const QString& recordingId = {});
#if defined(SNOW_SHOT_TEST_HOOKS) || defined(SNOW_SHOT_CONTROLLER_LIFETIME_TESTS)
    void setFileManagerForTests(snow_shot::platform::FileManagerLauncher launcher);
#endif
#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
    void completeRecordingForTests(const QString& path);
#endif
#ifdef SNOW_SHOT_TEST_HOOKS
    void setCaptureExclusionSetterForTests(std::function<bool(QWidget*, bool)> setter);
    void setFollowClockForTests(std::function<std::chrono::steady_clock::time_point()> clock);
    void pollCaptureViewportForTests();
    void setRecoveryDirectoryForTests(const QString& directory);
#endif

  signals:
    void captureActivityChanged(bool active);
    void finalized();
    void exportTaskChanged(const QJsonObject& state, bool terminal);
    void newRecordingRequested();
    void exportNotificationRequested(const QString& path);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENRECORDINGCONTROLLER_H
