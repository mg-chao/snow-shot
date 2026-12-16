#include "snow_shot/capturefailure.h"
#include "snow_shot/presentation/screenshotcanvastools.h"
#include "snow_shot/platform/screenshotwindownames.h"
#include "widgets/detail/window_modality.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "recordingtrimsession.h"
#include "recordingexportprofile.h"
#include "snow_shot/platform/applicationqos.h"
#include "recordingeffectpreview.h"
#include "recordingaudiogainpopover.h"
#include "recordingcountdownoverlay.h"
#include "../tools/screenshotfloatingtoolpalettenative.h"
#include "recordingpopupexclusions.h"
#include "widgets/popover.h"
#include "widgets/popup_surface_guard.h"
#include "snow_shot/storage/applicationstorage.h"
#include "recordingcolorsampler.h"
#include "recordingrenderjob.h"
#include "recordingrenderdialog.h"
#include "recordingexportcoordinator.h"
#include "recordingrecovery.h"
#include "snow_shot/app/distribution.h"
#include "snow_shot/app/mcp/recordingoptioncontracts.h"
#include "snow_shot/platform/filemanager.h"
#include "widgets/message.h"
#include "recordingeffectstyle.h"
#include "screenrecordingperfinstrumentation.h"
#include "snow_shot/presentation/screenrecordingcontroller.h"
#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include <QUuid>
#include <QElapsedTimer>

#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/components/screenrecordingmodal.h"
#include "snow_shot/presentation/components/screenrecordingsettingsdialog.h"
#include "widgets/modal.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenshotexportnaming.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/screenrecordingtoolbarwindow.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotstylebinding.h"
#include "snow_shot/presentation/screenrecordingshortcutcontroller.h"
#include "screenrecordinggeometry.h"
#include "screenrecordingselection.h"
#include "../capture/windowcaptureexclusion.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/presentation/screenrecordingfolder.h"

#if defined(Q_OS_WIN) || defined(_WIN32) || defined(Q_OS_MACOS)
#include "snow_shot/platform/windowcaptureexclusion.h"
#if defined(Q_OS_WIN) || defined(_WIN32)
#include "snow_shot/platform/windows/windowchrome.h"
#endif
#endif

#include "snow_capture.h"
#include "snow_recording.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QFile>
#include <QScopedValueRollback>
#include "snow_shot/presentation/automationrevision.h"
#include <cmath>

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QMimeData>
#include <QTimer>
#include <QWindow>
#include <QScreen>
#include <QCursor>

#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#include "snow_shot/presentation/apppermissionservice.h"
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <thread>
#include <memory>
#include <optional>
#include <utility>

using snow_shot::presentation::RecordingInputs;
using snow_shot::presentation::RecordingMedia;

namespace {
constexpr int kDurationTickMilliseconds = 100;
constexpr int kCountdownTickMilliseconds = 16;
constexpr auto kFollowReturnDuration = std::chrono::milliseconds(144);

QRect audioRecorderPlacement() {
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return {};
#ifdef Q_OS_MACOS
    const QRect bounds = screen->availableGeometry();
#else
    const QRect bounds = ScreenshotGeometryMapper::physicalRectForScreen(*screen);
#endif
    QRect anchor(QPoint{}, QSize(640, 360).boundedTo(bounds.size()));
    anchor.moveCenter(bounds.center());
    return anchor;
}

QRectF desktopRect(const SnowRecordingDesktopRect& rect) {
    return {rect.x, rect.y, rect.width, rect.height};
}

uint32_t recordingCaptureBackendPreference(const snow_shot::storage::RecordingSettings& settings) {
#ifdef Q_OS_MACOS
    Q_UNUSED(settings)
    return SNOW_CAPTURE_BACKEND_AUTO;
#else
    const QString mode = settings.apiMode();
    if (mode == QStringLiteral("wgc")) {
        return SNOW_CAPTURE_BACKEND_WGC;
    }
    if (mode == QStringLiteral("gdi")) {
        return SNOW_CAPTURE_BACKEND_GDI;
    }
    return SNOW_CAPTURE_BACKEND_DXGI;
#endif
}

QColor progressBarColorFromString(const QString& value) {
    const QString normalized = value.trimmed();
    return normalized.size() == 9 && normalized.startsWith(u'#')
               ? snow_shot::storage::colorFromRgbaString(normalized)
               : QColor(normalized);
}

struct RecordingOutputSettings {
    snow_shot::presentation::recording::RecordingExportProfile profile;
    RecordingInputs inputs{RecordingMedia::VideoWithAudio, false, false};
    bool chooseAtExport = false;
};

RecordingOutputSettings directRecordingSettings(const QString& preference, RecordingInputs inputs,
                                                const QSize& captureSize,
                                                const QJsonObject& overrides) {
    const bool choose = preference == snow_shot::presentation::chooseRecordingFormatAtExport;
    return {snow_shot::presentation::recording::RecordingExportProfile::resolve(
                choose ? QStringLiteral("mp4") : preference, captureSize, overrides),
            inputs, choose};
}

// Owns the native recording session (capture pipeline, input hooks while
// running, and worker threads) through its destroy entry point on every path.
struct RecordingSessionDeleter {
    mutable snow_shot::runtime::RuntimeActivityLease activity;
    void operator()(SnowRecordingSession* session) const {
        snow_recording_session_destroy(session);
        activity = {};
    }
};
using RecordingSessionHandle = std::unique_ptr<SnowRecordingSession, RecordingSessionDeleter>;

struct StartAttemptResult {
    RecordingSessionHandle session;
    QString outputPath;
    snow_shot::presentation::recording::RecordingPathLease outputLease;
    snow_shot::CaptureFailure failure;
};

// The start worker only publishes success and queues a GUI-thread commit. Keeping
// this independent of the controller also covers a window retired during startup.
struct RecordingAreaHistoryCommit {
    QRect rectangle;
    QPointer<snow_shot::storage::ConfigurationStore> configuration;
    std::atomic_bool started{false};
    bool committed = false; // GUI thread only.
    bool saved = false;     // GUI thread only.

    void commit() {
        if (committed || !started.load() || !configuration)
            return;
        committed = true;
        saved = snow_shot::storage::RecordingAreaHistorySettings::append(*configuration, rectangle);
    }
};

QString captureError() {
    const char* error = snow_recording_last_error_message();
    const QString message = QString::fromUtf8(error != nullptr ? error : "");
    SnowRecordingAudioInputError audio{};
    if (snow_recording_last_audio_input_error(&audio)) {
        snow_shot::diagnostics::DiagnosticsService::instance().record(
            QtWarningMsg, QStringLiteral("snow_shot.recording"),
            QStringLiteral("recording.audio_input_failed"), message);
        QStringList details;
        const auto append = [&details](uint32_t issue, const QString& source) {
            switch (issue) {
            case SNOW_RECORDING_AUDIO_INPUT_PERMISSION_DENIED:
                details.append(QCoreApplication::translate("ScreenRecordingController",
                                                           "%1 access was denied.")
                                   .arg(source));
                break;
            case SNOW_RECORDING_AUDIO_INPUT_UNAVAILABLE:
                details.append(
                    QCoreApplication::translate("ScreenRecordingController", "%1 is unavailable.")
                        .arg(source));
                break;
            case SNOW_RECORDING_AUDIO_INPUT_TIMED_OUT:
                details.append(QCoreApplication::translate("ScreenRecordingController",
                                                           "%1 could not start in time.")
                                   .arg(source));
                break;
            }
        };
        append(audio.system,
               QCoreApplication::translate("ScreenRecordingController", "System audio"));
        append(audio.microphone,
               QCoreApplication::translate("ScreenRecordingController", "Microphone"));
        if (audio.saved_file_utf8 && *audio.saved_file_utf8)
            details.append(QCoreApplication::translate("ScreenRecordingController",
                                                       "Recorded audio was saved to %1.")
                               .arg(QString::fromUtf8(audio.saved_file_utf8)));
        if (!details.isEmpty())
            return details.join(u'\n');
    }
    const QString recoveryMarker = QStringLiteral("recoverable media is retained in ");
    if (message.contains(recoveryMarker)) {
        const QString path = message.section(recoveryMarker, 1).trimmed();
        if (QFileInfo(path).isFile())
            return QCoreApplication::translate(
                       "ScreenRecordingController",
                       "The recording could not be finalized. Recoverable media was saved to %1.")
                .arg(path);
        return QCoreApplication::translate(
                   "ScreenRecordingController",
                   "The recording could not be finalized. Recoverable media and its timeline "
                   "were saved in:\n%1\n\nKeep this folder to recover the recording")
            .arg(path);
    }
    if (message.contains(QStringLiteral("keyboard recording:"))) {
        return QCoreApplication::translate("ScreenRecordingController",
                                           "Keyboard recording failed: %1")
            .arg(message.section(QStringLiteral("keyboard recording:"), 1).trimmed());
    }
    return message.isEmpty()
               ? QCoreApplication::translate("ScreenRecordingController", "Unknown recording error")
               : message;
}

snow_shot::CaptureFailure recordingFailure() {
    using Kind = snow_shot::CaptureFailure::Kind;
    const QString detail = captureError();
    switch (snow_recording_last_error_status()) {
    case SNOW_RECORDING_ERROR_FIRST_FRAME_TIMEOUT:
        return {detail, Kind::FirstFrameTimeout};
    case SNOW_RECORDING_ERROR_BLOCKING_FIRST_FRAME_TIMEOUT:
        return {detail, Kind::BlockingFirstFrameTimeout};
    default:
        return {detail};
    }
}

struct FinalizationResult {
    bool ok = false;
    snow_shot::CaptureFailure failure;
    std::optional<RecordingRenderJob::DeferredSource> source;

    static FinalizationResult finish(SnowRecordingSession* session, bool deferred,
                                     bool trim = false) {
        FinalizationResult result;
        SnowRecordingSource* source = nullptr;
        result.ok = (deferred ? snow_recording_session_finalize_deferred(session, &source)
                              : snow_recording_session_stop(session)) == SNOW_RECORDING_RESULT_OK;
        if (!result.ok)
            result.failure = recordingFailure();
        if (source)
            result.source.emplace(source, trim);
        return result;
    }
};

uint32_t packedRgba(const QColor& color) {
    return (static_cast<uint32_t>(color.red()) << 24U) |
           (static_cast<uint32_t>(color.green()) << 16U) |
           (static_cast<uint32_t>(color.blue()) << 8U) | static_cast<uint32_t>(color.alpha());
}

void copyFileToClipboard(const QString& filePath) {
    auto* mimeData = new QMimeData();
    mimeData->setUrls({QUrl::fromLocalFile(filePath)});
    QApplication::clipboard()->setMimeData(mimeData);
}
} // namespace

namespace {
struct RecordingSessionExports {
    QString recordingId;
    snow_shot::storage::ScreenshotExportContext context;
    QString latestSuccessfulPath;

    // The folder follows completion order, even when a newer submission is still pending.
    void recordSuccess(const QString& id, const QString& path) {
        if (recordingId == id)
            latestSuccessfulPath = path;
    }
};

// UI resources and connection contexts exist only for an open selection. Backend
// finalization belongs to the controller and can finish after this object is retired.
struct RecordingUiSession final : QObject {
    explicit RecordingUiSession(QObject* parent) : QObject(parent) {}
    ~RecordingUiSession() override {
        if (settingsModal)
            settingsModal->close();
    }
    RecordingSessionExports exportState;
    QPointer<adqt::widgets::AdModal> settingsModal;
    std::unique_ptr<ScreenRecordingAreaWindow> area = std::make_unique<ScreenRecordingAreaWindow>();
    std::unique_ptr<ScreenRecordingToolbarWindow> toolbar =
        std::make_unique<ScreenRecordingToolbarWindow>();
    std::unique_ptr<QObject> connections = std::make_unique<QObject>();
    std::unique_ptr<ScreenRecordingShortcutController> shortcuts;
    std::unique_ptr<RecordingEffectPreview> preview;
#ifdef Q_OS_MACOS
    bool previewSyncDeferred = false;
#endif
    std::unique_ptr<snow_shot::presentation::recording::RecordingCountdownOverlay> followCountdown;
    bool followMouseSelected = false;
    std::unique_ptr<snow_shot::presentation::recording::RecordingColorSampler> colorSampler =
        std::make_unique<snow_shot::presentation::recording::RecordingColorSampler>(*area,
                                                                                    *toolbar);
};
} // namespace

struct ScreenRecordingController::Impl {
    explicit Impl(ScreenRecordingController& owner,
                  ScreenRecordingController::EffectsSourceFactory factory = {})
        : owner(owner), effectsSourceFactory(std::move(factory)) {
        exports.setParent(&owner);
        exports.startRecording = [this] {
            if (sessionEnding || sessionStatus.busy() ||
                sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle)
                return false;
            if (isOpen())
                return invokeRecordingCommand(Command::Start);
            emit this->owner.newRecordingRequested();
            return true;
        };
        exports.changed = [this](const auto& request, const auto& state) {
            observeExport(request, state);
        };
        exports.completed = [this](const auto& request, const auto& state) {
            deliverExport(request, state);
        };
        const snow_shot::storage::RecordingSettings settings;
        microphoneEnabled = settings.microphoneEnabled();
        systemAudioEnabled = settings.systemAudioEnabled();
        microphoneGainDb = settings.microphoneGainDb();
        systemAudioGainDb = settings.systemAudioGainDb();
        outputFormat = settings.outputFormat();
        mouseTrailColor = settings.mouseTrailColor();
        mouseTrailDurationMs = settings.mouseTrailDurationMs();
        keyboardSize = settings.keyboardSize();
        webcamEnabled = settings.webcamEnabled();
        followMouse = settings.followMouse();
        followMouseSmoothMovement = settings.followMouseSmoothMovement();
        followMouseReduceJitter = settings.followMouseReduceJitter();
        followMouseOptimizeFullScreen = settings.followMouseOptimizeFullScreen();
        webcamSize = settings.webcamSize();
        webcamOffset = QPoint(settings.webcamOffsetLeft(), settings.webcamOffsetBottom());
        webcamShape = settings.webcamShape();
        webcamOrientation = settings.webcamOrientation();
        keyboardBackgroundColor = settings.keyboardBackgroundColor();
        keyboardForegroundColor = settings.keyboardForegroundColor();
        mouseClickColor = settings.mouseClickColor();
        mouseHighlightEnabled = settings.mouseHighlightEnabled();
        recordMouseClicks = settings.recordMouseClicks();
        recordMouseScrolling = settings.recordMouseScrolling();
        mouseHighlightColor = settings.mouseHighlightColor();
        mouseHighlightRadius = settings.mouseHighlightRadius();
        showCursor = settings.showCursor();
        showKeyboard = settings.showKeyboard();
        recordNumberKeys = settings.recordNumberKeys();
        recordLettersAndSymbols = settings.recordLettersAndSymbols();
        recordControlKeys = settings.recordControlKeys();
        preserveKeyboardShortcuts = settings.preserveKeyboardShortcuts();
        startDelaySeconds = settings.startDelaySeconds();
        postProcessingEnabled = settings.postProcessingEnabled();
        postProcessingEffect = settings.postProcessingEffect();
        progressBarSize = settings.progressBarSize();
        progressBarColor = settings.progressBarColor();
        QObject::connect(
            &snow_shot::storage::ApplicationStorage::instance().configuration(),
            &snow_shot::storage::ConfigurationStore::valueChanged, &owner,
            [this](const QString& key, const QJsonValue&) {
                if (key == QStringLiteral("screen_recording/area_history")) {
                    areaHistoryIndex = -1;
                    return;
                }
                if (key == QStringLiteral("screen_recording/follow_mouse") ||
                    key == QStringLiteral("screen_recording/follow_mouse_smooth_movement") ||
                    key == QStringLiteral("screen_recording/follow_mouse_reduce_jitter") ||
                    key == QStringLiteral("screen_recording/follow_mouse_optimize_full_screen")) {
                    followSettingsRefreshPending = true;
                    if (!automationOwned && recordingOptionsEditable())
                        syncUi();
                    return;
                }
                if (key == QStringLiteral("screen_recording/show_status_prompts")) {
                    syncPreview();
                    return;
                }
                if (key == QStringLiteral("screen_recording/enable_webcam") ||
                    key == QStringLiteral("screen_recording/webcam_size") ||
                    key == QStringLiteral("screen_recording/webcam_shape") ||
                    key == QStringLiteral("screen_recording/webcam_offset_left") ||
                    key == QStringLiteral("screen_recording/webcam_offset_bottom") ||
                    key == QStringLiteral("screen_recording/webcam_orientation")) {
                    // Saved preferences belong to the next editable session. Keep
                    // the refresh pending while recording or automation owns options.
                    webcamSettingsRefreshPending = true;
                    if (!automationOwned && recordingOptionsEditable())
                        syncUi();
                    return;
                }
                // Automation owns isolated options; saved preferences still apply
                // when a later manual recording starts. Active jobs keep snapshots.
                if (automationOwned)
                    return;
                const snow_shot::storage::RecordingSettings saved;
                if (key == QStringLiteral("screen_recording/post_processing_enabled"))
                    setOption(postProcessingEnabled, saved.postProcessingEnabled());
                else if (key == QStringLiteral("screen_recording/post_processing_effect"))
                    setOption(postProcessingEffect, saved.postProcessingEffect());
                else if (key == QStringLiteral("screen_recording/progress_bar_size"))
                    setOption(progressBarSize, saved.progressBarSize());
                else if (key == QStringLiteral("screen_recording/progress_bar_color"))
                    setOption(progressBarColor, saved.progressBarColor());
                else
                    return;
                syncUi();
            });
#ifdef Q_OS_MACOS
        dimensionsPollTimer.setInterval(50);
        QObject::connect(&dimensionsPollTimer, &QTimer::timeout, &owner, [this] {
            if (!dimensionsFuture.valid() || dimensionsFuture.wait_for(std::chrono::milliseconds(
                                                 0)) != std::future_status::ready)
                return;
            const auto [generation, size] = dimensionsFuture.get();
            dimensionsPollTimer.stop();
            if (generation == dimensionsGeneration) {
                previewOutput = size;
                dimensionsResolved = true;
            }
            syncPreview();
        });
#endif
        webcamTimer.setInterval(100);
        QObject::connect(&webcamTimer, &QTimer::timeout, &owner, [this] { syncWebcam(); });
        audioMeterTimer.setInterval(33);
        audioMeterTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&audioMeterTimer, &QTimer::timeout, &owner, [this] { pollAudioMeter(); });
        audioMeterClock.start();
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            QObject::connect(
                &storage.configuration(), &snow_shot::storage::ConfigurationStore::valueChanged,
                &owner, [this](const QString& key, const QJsonValue&) {
                    if (key != QStringLiteral("screen_recording/system_audio_gain_db") &&
                        key != QStringLiteral("screen_recording/microphone_gain_db"))
                        return;
                    audioSettingsRefreshPending = true;
                    if (audioSettingsRefreshQueued)
                        return;
                    audioSettingsRefreshQueued = true;
                    QTimer::singleShot(0, &this->owner, [this] {
                        audioSettingsRefreshQueued = false;
                        refreshAudioGains();
                    });
                });
        }
        exclusionPollTimer.setInterval(33);
        QObject::connect(&exclusionPollTimer, &QTimer::timeout, &owner,
                         [this] { pollToolbarExclusions(); });
        captureViewportTimer.setObjectName(QStringLiteral("recordingCaptureViewportTimer"));
        captureViewportTimer.setInterval(16);
        captureViewportTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&captureViewportTimer, &QTimer::timeout, &owner,
                         [this] { pollCaptureViewport(); });
        durationTimer.setInterval(kDurationTickMilliseconds);
        durationTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&durationTimer, &QTimer::timeout, &owner, [this]() {
            if (pollSessionLiveness()) {
                return;
            }
            if (sessionStatus.state() != ScreenshotToolPalette::RecordingState::Recording) {
                return;
            }
            durationMilliseconds += kDurationTickMilliseconds;
            syncUi();
        });
        finalizationPollTimer.setInterval(50);
        QObject::connect(&finalizationPollTimer, &QTimer::timeout, &owner, [this]() {
            pollDiscard();
            pollFinalization();
        });
        startPollTimer.setInterval(50);
        QObject::connect(&startPollTimer, &QTimer::timeout, &owner, [this]() { pollStart(); });
        // The countdown shares one clock with the overlay digits: every tick
        // pushes the same elapsed reading that decides when recording starts.
        countdownTimer.setInterval(kCountdownTickMilliseconds);
        countdownTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&countdownTimer, &QTimer::timeout, &owner, [this]() { tickCountdown(); });
    }

    void shutdown() {
        stopFollowTracking();
        stopAudioMeter();
        exclusionPollTimer.stop();
        durationTimer.stop();
        finalizationPollTimer.stop();
        startPollTimer.stop();
        countdownTimer.stop();
        std::future<std::pair<quint64, QSize>> pendingDimensions;
#ifdef Q_OS_MACOS
        dimensionsPollTimer.stop();
        pendingDimensions = std::move(dimensionsFuture);
#endif
        // Native acquisition/teardown and compressed-source finalization can
        // block. Transfer every pending operation and its session into one
        // independent owner so controller destruction never joins on the GUI.
        if (startFuture.valid() || finalizationFuture.valid() || discardFuture.valid() ||
            recordingSession != nullptr || pendingDimensions.valid()) {
            std::thread(
                snow_shot::runtime::trackRuntimeWork(
                    [start = std::move(startFuture), finish = std::move(finalizationFuture),
                     discard = std::move(discardFuture), session = std::move(recordingSession),
                     dimensions = std::move(pendingDimensions),
                     lease = std::move(pendingOutputLease)]() mutable {
                        snow_shot::platform::applyApplicationQoSToCurrentThread();
                        if (start.valid()) {
                            StartAttemptResult result = start.get();
                            lease = std::move(result.outputLease);
                            if (result.session != nullptr && session == nullptr)
                                session = std::move(result.session);
                        }
                        if (finish.valid())
                            static_cast<void>(finish.get());
                        if (discard.valid())
                            discard.wait();
                        session.reset();
                        if (dimensions.valid())
                            dimensions.wait();
                    }))
                .detach();
        }
        if (recoveryNotice) {
            QObject::disconnect(recoveryNotice, nullptr, &owner, nullptr);
            recoveryNotice->close();
        }
        exports.shutdown();
        destroyUi();
    }

    void setCaptureActivity(bool active) {
        if (desktopCaptureActive == active)
            return;
        desktopCaptureActive = active;
        emit owner.captureActivityChanged(active);
    }
    void open(const QRect& requestedRegion) {
        if (sessionEnding)
            return;
        const QRect region =
            snow_shot::presentation::recording::screenRecordingNormalizedRegion(requestedRegion);
        if (!region.isValid() || region.isEmpty() ||
            (trimRequested && uiSession && !canReplaceRecording()) || sessionStatus.busy() ||
            sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle) {
            return;
        }
        if (trimRequested && trimSession)
            resetTrim();
        setCaptureActivity(true);
        cancelPendingStart();
        finishFollowReturn();
        areaHistoryIndex = -1;
        if (!automationOwned && !automationNextStart) {
            const snow_shot::storage::RecordingSettings settings;
            outputFormat = settings.outputFormat();
            microphoneEnabled = settings.microphoneEnabled();
            systemAudioEnabled = settings.systemAudioEnabled();
            microphoneGainDb = settings.microphoneGainDb();
            systemAudioGainDb = settings.systemAudioGainDb();
        }
        refreshWebcamSettings();
        if (uiSession != nullptr) {
            setOption(recordingRegion, region);
            updateCaptureRegion();
            // Match the screenshot capture flow, which refreshes persisted
            // creation styles on every capture, so style edits made elsewhere
            // since the last session are picked up on reopen.
            const SnowCanvasStyleDefaults defaults =
                snow_shot::presentation::screenshotCanvasToolStyleDefaults();
            if (areaWindow->canvas() != nullptr) {
                snow_shot::presentation::applyScreenshotCanvasToolStyles(*areaWindow->canvas(),
                                                                         defaults);
            }
            if (ScreenshotToolPalette* palette = toolbarWindow->palette()) {
                palette->setCreationStyleDefaults(defaults);
            }
            areaWindow->setRecordingRegion(region);
            syncUi();
            toolbarWindow->placeForRecordingRegion(region);
            syncAreaPresentation();
            showRecordingControls();
            return;
        }

        trimRequested = false;
        recordingRegion = region;
        updateCaptureRegion();
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.before_ui_session");
        uiSession = new RecordingUiSession(&owner);
        webcamFailed = false;
        snow_webcam_retry(webcam.get());
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.ui_session_constructed");
        areaWindow = uiSession->area.get();
        QObject::connect(
            areaWindow, &ScreenRecordingAreaWindow::captureSurfaceChanged,
            uiSession->connections.get(), [this] { refreshAreaCaptureExclusion(); },
            Qt::QueuedConnection);
        QObject::connect(areaWindow->canvas(), &SnowCanvasWidget::historyStateChanged,
                         uiSession->connections.get(), [this] {
                             automationRevision = snow_shot::presentation::nextAutomationRevision();
                         });
        QObject::connect(areaWindow->canvas(), &SnowCanvasWidget::styleToolbarStateChanged,
                         uiSession->connections.get(), [this] {
                             automationRevision = snow_shot::presentation::nextAutomationRevision();
                         });
        uiSession->preview = std::make_unique<RecordingEffectPreview>(
            *areaWindow, effectsSourceFactory ? effectsSourceFactory() : nullptr);
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.preview_created");
        uiSession->preview->reportError = [this](const QString& error) {
            showRecordingWarning(QStringLiteral("screen-recording-preview-error"),
                                 tr("Motion preview unavailable: %1").arg(error));
        };
        toolbarWindow = uiSession->toolbar.get();
        // Keep the toolbar above the area even when drawing or resizing activates the area.
        toolbarWindow->setTransientOwnerWindow(areaWindow);
        toolbarWindow->setAutoHideControlOwner(areaWindow);
        toolbarWindow->setAutoHideControlShowGuard(
            [this](QWidget* surface) { return guardToolbarSurface(surface); });
        QObject::connect(toolbarWindow, &ScreenRecordingToolbarWindow::autoHideControlRequested,
                         uiSession->connections.get(),
                         [this](QWidget*) { toolbarExclusions.retry(); });
        areaWindow->setAttribute(Qt::WA_DeleteOnClose, false);
        toolbarWindow->setAttribute(Qt::WA_DeleteOnClose, false);
        areaWindow->setRecordingRegion(region);
        toolbarWindow->placeForRecordingRegion(region);
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.region_applied");
        connectToolbar();
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.toolbar_connected");
        uiSession->shortcuts =
            std::make_unique<ScreenRecordingShortcutController>(*areaWindow, *toolbarWindow);
        uiSession->shortcuts->setAreaActions(
            [this] { return canChangeRecordingArea(); },
            [this](bool previous) { navigateAreaHistory(previous); },
            [this] { return selectCurrentScreen(); });
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.shortcuts_created");

        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();

        automationRevision = snow_shot::presentation::nextAutomationRevision();
        durationMilliseconds = 0;
        syncUi();
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.ui_synced");

        syncAreaPresentation();
        showRecordingControls();
        SNOW_SHOT_RECORDING_PERF_MILESTONE("open.show_returned");
    }

    void showRecordingControls() {
        toolbarWindow->showWithoutActivating();
        if (!areaWindow->activateInput()) {
            toolbarWindow->showAndActivate();
        }
    }

    RecordingInputs inputs() const {
        return RecordingInputs::resolve(outputFormat, microphoneEnabled, systemAudioEnabled);
    }
    RecordingOutputSettings outputSettings() const {
        return directRecordingSettings(outputFormat, inputs(), captureRegion.size(),
                                       automationOptions);
    }
    bool audioOnly() const {
        return inputs().media == RecordingMedia::AudioOnly;
    }
    bool supportsAudio() const {
        return inputs().media != RecordingMedia::Animation;
    }
    bool followsMouse() const {
        return followMouse && !audioOnly();
    }

    bool followCaptureActive() const {
        // Keep the last guide visible while the native session is being finalized.
        return followsMouse() &&
               (recordingSession || discardFuture.valid() || finalizationFuture.valid() ||
                sessionStatus.busyOperation() ==
                    ScreenshotToolPalette::RecordingBusyOperation::Starting);
    }

    bool tracksFollowCrop() const {
        return areaWindow && recordingSession && followsMouse() && !trimRequested &&
               !sessionEnding && !sessionStatus.busy() &&
               sessionStatus.state() == ScreenshotToolPalette::RecordingState::Recording;
    }

    void stopFollowTracking() {
        captureViewportTimer.stop();
        followGuideTick.reset();
    }

    void syncAreaPresentation() {
        if (!uiSession || !areaWindow || !toolbarWindow)
            return;
        const bool followCapture = followCaptureActive();
        const bool following = followsMouse() && (!trimRequested || followCapture);
        if (following != uiSession->followMouseSelected) {
            updateCaptureRegion();
            if (following) {
                uiSession->colorSampler->cancel();
                static_cast<void>(areaWindow->canvas()->resetEditingStatePreservingTool());
            }
            uiSession->followMouseSelected = following;
        }
        if (followCapture || !followsMouse())
            finishFollowReturn();
        if (!followGuideReturn)
            areaWindow->setFollowCaptureActive(followCapture);
        if (!areaWindow->isVisible()) {
            areaWindow->show();
            areaWindow->raise();
        }
        if (followGuideReturn)
            return;
        if (!tracksFollowCrop()) {
            stopFollowTracking();
        } else if (!captureViewportTimer.isActive()) {
            pollCaptureViewport();
            captureViewportTimer.start();
        }
    }

    std::chrono::steady_clock::time_point followNow() const {
#ifdef SNOW_SHOT_TEST_HOOKS
        if (followClock)
            return followClock();
#endif
        return std::chrono::steady_clock::now();
    }

    static QRect recordingDisplayBounds(const QScreen& screen) {
#ifdef Q_OS_MACOS
        return screen.geometry();
#else
        return ScreenshotGeometryMapper::physicalRectForScreen(screen);
#endif
    }

    QScreen* recordingRegionScreen() const {
#ifdef Q_OS_MACOS
        return QGuiApplication::screenAt(recordingRegion.center());
#else
        return ScreenshotGeometryMapper::screenForPhysicalRect(recordingRegion);
#endif
    }

    void finishFollowReturn() {
        if (!followGuideReturn)
            return;
        followGuideReturn.reset();
        captureViewportTimer.stop();
        if (areaWindow)
            areaWindow->setFollowCaptureActive(
                false, ScreenRecordingAreaWindow::InputActivation::PreserveFocus);
    }

    void advanceFollowReturn() {
        const auto& transition = *followGuideReturn;
        if (!areaWindow || !transition.screen || transition.screen != recordingRegionScreen()) {
            finishFollowReturn();
            return;
        }
        const QRectF selection(recordingRegion);
        const auto elapsed = followNow() - transition.started;
        const qreal progress = std::chrono::duration<qreal>(elapsed) / kFollowReturnDuration;
        if (progress >= 1.0) {
            areaWindow->setCaptureViewport(selection, transition.screen.data());
            finishFollowReturn();
            return;
        }
        const qreal remaining = 1.0 - progress;
        const qreal fraction = 1.0 - remaining * remaining * remaining;
        const QPointF origin = transition.from.topLeft();
        const QPointF offset = (selection.topLeft() - origin) * fraction;
        areaWindow->setCaptureViewport(transition.from.translated(offset),
                                       transition.screen.data());
    }

    void pollCaptureViewport() {
        if (followGuideReturn) {
            advanceFollowReturn();
            return;
        }
        if (!tracksFollowCrop())
            return;

        SnowRecordingFollowSnapshot sample{};
        if (snow_recording_session_follow_snapshot(recordingSession.get(), &sample) &&
            sample.sequence > followSnapshot.sequence) {
            const QRectF crop = desktopRect(sample.crop);
            const QRectF bounds = desktopRect(sample.display_bounds);
            if (crop.isValid() && bounds.contains(crop.center())) {
                if (followSnapshot.display_id != sample.display_id ||
                    desktopRect(followSnapshot.display_bounds) != bounds)
                    followScreen.clear();
                followSnapshot = sample;
            }
        }
        if (!followSnapshot.sequence)
            return;

        if (!followScreen) {
            for (QScreen* screen : QGuiApplication::screens()) {
                const bool matches = followSnapshot.display_id
                                         ? ScreenshotGeometryMapper::nativeDisplayIdForScreen(
                                               *screen) == followSnapshot.display_id
                                         : QRectF(recordingDisplayBounds(*screen)) ==
                                               desktopRect(followSnapshot.display_bounds);
                if (matches) {
                    followScreen = screen;
                    break;
                }
            }
            followGuideTick.reset();
            if (!followScreen)
                return;
        }

        const QRect bounds = recordingDisplayBounds(*followScreen);
        if (!bounds.isValid())
            return;
#ifdef Q_OS_MACOS
        const qreal scale = 1.0;
#else
        const qreal scale = followScreen->devicePixelRatio();
#endif
        if (!followGuide)
            followGuide.emplace(areaWindow->captureViewport().topLeft(), followMouseSmoothMovement);
        followGuide->setCrop(desktopRect(followSnapshot.crop), bounds, scale);
        const auto now = followNow();
        if (followGuideTick)
            followGuide->advance(now - *followGuideTick);
        if (followGuide->isMoving())
            followGuideTick = now;
        else
            followGuideTick.reset();
        areaWindow->setCaptureViewport(followGuide->viewport(), followScreen.data());
    }

    void clearCountdown() {
        if (areaWindow)
            areaWindow->clearCountdown();
        if (uiSession && uiSession->followCountdown)
            uiSession->followCountdown->clear();
    }

    bool isOpen() const {
        return areaWindow != nullptr && toolbarWindow != nullptr &&
               (areaWindow->isVisible() || toolbarWindow->recordingUiPresented());
    }

    template <typename T> void setOption(T& option, const T& value) {
        // Track mutations where they happen, including change-then-restore, without
        // serializing automation state on the duration/preview timer.
        if (option == value)
            return;
        option = value;
        automationRevision = snow_shot::presentation::nextAutomationRevision();
    }

    void connectToolbar() {
        ScreenshotToolPalette* palette =
            toolbarWindow != nullptr ? toolbarWindow->palette() : nullptr;
        if (palette == nullptr) {
            return;
        }
        palette->setRecordingSettingsOwnerWindow(areaWindow);
        QObject::connect(
            palette, &ScreenshotToolPalette::recordingSettingsRequested,
            uiSession->connections.get(), [this] {
                if (sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle ||
                    sessionStatus.busy())
                    return;
                if (!uiSession->settingsModal) {
                    auto* modal = snow_shot::presentation::createScreenRecordingSettingsDialog(
                        areaWindow, uiSession);
                    uiSession->settingsModal = modal;
                    toolbarWindow->setAutoHideBlocked(modal, true);
                    QObject::connect(modal, &adqt::widgets::AdModal::finished,
                                     uiSession->connections.get(), [this, modal] {
                                         toolbarWindow->setAutoHideBlocked(modal, false);
                                         uiSession->settingsModal = nullptr;
                                         syncPreview();
                                     });
                }
                uiSession->settingsModal->open();
            });
        QObject::connect(palette, &ScreenshotToolPalette::recordingExportSettingsVisibleChanged,
                         uiSession->connections.get(), [this](bool visible) {
                             if (!visible && uiSession->settingsModal)
                                 uiSession->settingsModal->close();
                         });
        connectDrawingToolbar(*palette);
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::webcamLayoutPreviewed,
                         uiSession->connections.get(), [this](int size, const QPoint& offset) {
                             setOption(webcamSize, size);
                             setOption(webcamOffset, offset);
                             toolbarWindow->palette()->setRecordingWebcamSize(size);
                             syncPreview();
                         });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::webcamLayoutCommitted,
                         uiSession->connections.get(), [this](int size, const QPoint& offset) {
                             if (recordingOptionsEditable())
                                 snow_shot::storage::RecordingSettings().setWebcamLayout(size,
                                                                                         offset);
                         });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::webcamOrientationRequested,
                         uiSession->connections.get(), [this](int action) {
                             if (!recordingOptionsEditable())
                                 return;
                             const int quarterTurns = webcamOrientation & 3;
                             const int mirror = webcamOrientation & 4;
                             int next = webcamOrientation;
                             switch (action) {
                             case 0:
                                 next = ((quarterTurns + 1) & 3) | mirror;
                                 break;
                             case 1:
                                 next = ((quarterTurns + 3) & 3) | mirror;
                                 break;
                             case 2:
                                 next = ((4 - quarterTurns) & 3) | (mirror ^ 4);
                                 break;
                             case 3:
                                 next = ((6 - quarterTurns) & 3) | (mirror ^ 4);
                                 break;
                             default:
                                 return;
                             }
                             setOption(webcamOrientation, next);
                             snow_shot::storage::RecordingSettings().setWebcamOrientation(next);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingKeyboardSizeChanged,
                         uiSession->connections.get(), [this](int value) {
                             setOption(keyboardSize, value);
                             snow_shot::storage::RecordingSettings().setKeyboardSize(value);
                             syncPreview();
                         });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::recordingRegionChanged,
                         uiSession->connections.get(), [this](const QRect& region) {
                             if (trimRequested) {
                                 toolbarWindow->placeForRecordingRegion(region);
                                 return;
                             }
                             if (sessionStatus.state() !=
                                     ScreenshotToolPalette::RecordingState::Idle ||
                                 sessionStatus.busy()) {
                                 return;
                             }
                             setOption(recordingRegion, region);
                             if (!restoringAreaHistory)
                                 areaHistoryIndex = -1;
                             updateCaptureRegion();
                             syncPreview();
                             toolbarWindow->placeForRecordingRegion(region);
                         });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::regionInteractionStarted,
                         uiSession->connections.get(),
                         [this]() { toolbarWindow->beginRegionInteraction(); });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::regionInteractionFinished,
                         uiSession->connections.get(), [this]() {
                             if (areaWindow->isVisible()) {
                                 toolbarWindow->endRegionInteraction(areaWindow->recordingRegion());
                                 areaWindow->activateInput();
                             }
#ifdef Q_OS_MACOS
                             if (uiSession->previewSyncDeferred) {
                                 // Restore the controls before querying preview permissions.
                                 QMetaObject::invokeMethod(
                                     uiSession->connections.get(),
                                     [this] {
                                         if (uiSession && uiSession->previewSyncDeferred)
                                             syncPreview();
                                     },
                                     Qt::QueuedConnection);
                             }
#endif
                         });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::closeRequested,
                         uiSession->connections.get(), [this]() { close(); });
        QObject::connect(toolbarWindow, &ScreenRecordingToolbarWindow::closeRequested,
                         uiSession->connections.get(), [this]() { close(); });
        if (palette->recordingExportSettingsVisible()) {
            areaWindow->setInputMode(ScreenRecordingAreaWindow::InputMode::RegionEditing);
        }
        QObject::connect(palette, &ScreenshotToolPalette::recordingStartRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Start); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingStopRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Stop); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingPauseRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Pause); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingResumeRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Resume); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMicrophoneToggled,
                         uiSession->connections.get(), [this](bool enabled) {
                             setOption(microphoneEnabled, enabled);
                             snow_shot::storage::RecordingSettings().setMicrophoneEnabled(enabled);
                             syncPreview();
                             syncAudioMeter();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingSystemAudioToggled,
                         uiSession->connections.get(), [this](bool enabled) {
                             setOption(systemAudioEnabled, enabled);
                             snow_shot::storage::RecordingSettings().setSystemAudioEnabled(enabled);
                             syncPreview();
                             syncAudioMeter();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMicrophoneGainChanged,
                         uiSession->connections.get(),
                         [this](int gainDb) { changeAudioGain(true, gainDb); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingSystemAudioGainChanged,
                         uiSession->connections.get(),
                         [this](int gainDb) { changeAudioGain(false, gainDb); });
        for (bool microphone : {false, true}) {
            auto* popover = palette->recordingAudioGainPopover(microphone);
            QObject::connect(popover, &RecordingAudioGainPopover::visibleChanged,
                             uiSession->connections.get(), [this, microphone](bool visible) {
                                 if (visible) {
                                     audioMeterSource = microphone ? 1 : 0;
                                     displayedAudioPeak = 0;
                                     audioClipDeadline = 0;
                                     lastAudioMeterTick = audioMeterClock.elapsed();
                                 }
                                 syncAudioMeter();
                             });
            QObject::connect(popover, &RecordingAudioGainPopover::surfaceVisibilityChanged,
                             uiSession->connections.get(), [this](bool) { syncAudioMeter(); });
        }
        QObject::connect(palette, &ScreenshotToolPalette::recordingOpenFolderRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::OpenFolder); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingCloseRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Close); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingCopyRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Copy); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingTrimRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Trim); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingSaveRequested,
                         uiSession->connections.get(),
                         [this] { invokeRecordingCommand(Command::Save); });
        QObject::connect(palette, &ScreenshotToolPalette::recordingOutputFormatChanged,
                         uiSession->connections.get(), [this](const QString& format) {
                             setOption(outputFormat, format);
                             snow_shot::storage::RecordingSettings().setOutputFormat(format);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingPostProcessingEnabledChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(postProcessingEnabled, value);
                             snow_shot::storage::RecordingSettings().setPostProcessingEnabled(
                                 value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingPostProcessingEffectChanged,
                         uiSession->connections.get(), [this](const QString& value) {
                             setOption(postProcessingEffect, value);
                             snow_shot::storage::RecordingSettings().setPostProcessingEffect(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingProgressBarSizeChanged,
                         uiSession->connections.get(), [this](int value) {
                             setOption(progressBarSize, value);
                             snow_shot::storage::RecordingSettings().setProgressBarSize(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingProgressBarColorChanged,
                         uiSession->connections.get(), [this](const QColor& value) {
                             setOption(progressBarColor, value);
                             snow_shot::storage::RecordingSettings().setProgressBarColor(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingStartDelaySecondsChanged,
                         uiSession->connections.get(), [this](int seconds) {
                             setOption(startDelaySeconds, seconds);
                             snow_shot::storage::RecordingSettings().setStartDelaySeconds(seconds);
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseTrailDurationMsChanged,
                         uiSession->connections.get(), [this](int value) {
                             setOption(mouseTrailDurationMs, value);
                             snow_shot::storage::RecordingSettings().setMouseTrailDurationMs(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingKeyboardBackgroundColorChanged,
                         uiSession->connections.get(), [this](const QColor& value) {
                             setOption(keyboardBackgroundColor, value);
                             snow_shot::storage::RecordingSettings().setKeyboardBackgroundColor(
                                 value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingKeyboardForegroundColorChanged,
                         uiSession->connections.get(), [this](const QColor& value) {
                             setOption(keyboardForegroundColor, value);
                             snow_shot::storage::RecordingSettings().setKeyboardForegroundColor(
                                 value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseTrailColorChanged,
                         uiSession->connections.get(), [this](const QColor& color) {
                             setOption(mouseTrailColor, color);
                             snow_shot::storage::RecordingSettings().setMouseTrailColor(color);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseClickColorChanged,
                         uiSession->connections.get(), [this](const QColor& color) {
                             setOption(mouseClickColor, color);
                             snow_shot::storage::RecordingSettings().setMouseClickColor(color);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingKeyboardVisibleChanged,
                         uiSession->connections.get(), [this](bool visible) {
                             setOption(showKeyboard, visible);
                             snow_shot::storage::RecordingSettings().setShowKeyboard(visible);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingRecordNumberKeysChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(recordNumberKeys, value);
                             snow_shot::storage::RecordingSettings().setRecordNumberKeys(value);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingRecordLettersAndSymbolsChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(recordLettersAndSymbols, value);
                             snow_shot::storage::RecordingSettings().setRecordLettersAndSymbols(
                                 value);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingRecordControlKeysChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(recordControlKeys, value);
                             snow_shot::storage::RecordingSettings().setRecordControlKeys(value);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingPreserveKeyboardShortcutsChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(preserveKeyboardShortcuts, value);
                             snow_shot::storage::RecordingSettings().setPreserveKeyboardShortcuts(
                                 value);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingFollowMouseEnabledChanged,
                         uiSession->connections.get(), [this](bool enabled) {
                             if (!recordingOptionsEditable()) {
                                 syncUi();
                                 return;
                             }
                             setOption(followMouse, enabled);
                             snow_shot::storage::RecordingSettings().setFollowMouse(enabled);
                             syncUi();
                         });
        QObject::connect(
            palette, &ScreenshotToolPalette::recordingFollowMouseSmoothMovementChanged,
            uiSession->connections.get(), [this](bool enabled) {
                if (recordingOptionsEditable()) {
                    setOption(followMouseSmoothMovement, enabled);
                    snow_shot::storage::RecordingSettings().setFollowMouseSmoothMovement(enabled);
                }
                syncUi();
            });
        QObject::connect(palette, &ScreenshotToolPalette::recordingFollowMouseReduceJitterChanged,
                         uiSession->connections.get(), [this](bool enabled) {
                             if (recordingOptionsEditable()) {
                                 setOption(followMouseReduceJitter, enabled);
                                 snow_shot::storage::RecordingSettings().setFollowMouseReduceJitter(
                                     enabled);
                             }
                             syncUi();
                         });
        QObject::connect(
            palette, &ScreenshotToolPalette::recordingFollowMouseOptimizeFullScreenChanged,
            uiSession->connections.get(), [this](bool enabled) {
                if (recordingOptionsEditable()) {
                    setOption(followMouseOptimizeFullScreen, enabled);
                    snow_shot::storage::RecordingSettings().setFollowMouseOptimizeFullScreen(
                        enabled);
                }
                syncUi();
            });
        QObject::connect(palette, &ScreenshotToolPalette::recordingWebcamEnabledChanged,
                         uiSession->connections.get(), [this](bool enabled) {
                             setOption(webcamEnabled, enabled);
                             webcamFailed = false;
                             if (enabled)
                                 snow_webcam_retry(webcam.get());
                             snow_shot::storage::RecordingSettings().setWebcamEnabled(enabled);
                             syncUi();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingWebcamSizeChanged,
                         uiSession->connections.get(), [this](int value) {
                             setOption(webcamSize, value);
                             snow_shot::storage::RecordingSettings().setWebcamSize(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingWebcamShapeChanged,
                         uiSession->connections.get(), [this](const QString& value) {
                             setOption(webcamShape, value);
                             snow_shot::storage::RecordingSettings().setWebcamShape(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseHighlightEnabledChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(mouseHighlightEnabled, value);
                             snow_shot::storage::RecordingSettings().setMouseHighlightEnabled(
                                 value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingRecordMouseClicksChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(recordMouseClicks, value);
                             snow_shot::storage::RecordingSettings().setRecordMouseClicks(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingRecordMouseScrollingChanged,
                         uiSession->connections.get(), [this](bool value) {
                             setOption(recordMouseScrolling, value);
                             snow_shot::storage::RecordingSettings().setRecordMouseScrolling(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseHighlightColorChanged,
                         uiSession->connections.get(), [this](const QColor& value) {
                             setOption(mouseHighlightColor, value);
                             snow_shot::storage::RecordingSettings().setMouseHighlightColor(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingMouseHighlightRadiusChanged,
                         uiSession->connections.get(), [this](int value) {
                             setOption(mouseHighlightRadius, value);
                             snow_shot::storage::RecordingSettings().setMouseHighlightRadius(value);
                             syncPreview();
                         });
        QObject::connect(palette, &ScreenshotToolPalette::recordingCursorVisibleChanged,
                         uiSession->connections.get(), [this](bool visible) {
                             setOption(showCursor, visible);
                             snow_shot::storage::RecordingSettings().setShowCursor(visible);
                             syncPreview();
                         });
    }

    void connectDrawingToolbar(ScreenshotToolPalette& palette) {
        SnowCanvasWidget* canvas = areaWindow != nullptr ? areaWindow->canvas() : nullptr;
        if (canvas == nullptr) {
            return;
        }
        const auto activate = [this, canvas](SnowCanvasTool tool) {
            if (followsMouse() || audioOnly())
                return;
            canvas->setCanvasTool(tool);
            areaWindow->setInputMode(ScreenRecordingAreaWindow::InputMode::Drawing);
        };
        snow_shot::presentation::recording::connectScreenRecordingSelection(
            palette, *areaWindow, *uiSession->connections);
        snow_shot::presentation::bindScreenshotCanvasToolRequests(
            palette, *uiSession->connections, activate, [](SnowCanvasTool tool) {
                // Selection owns its input mode. The recording surface has no magnifier.
                return tool != SnowCanvasTool::Select && tool != SnowCanvasTool::Magnifier;
            });
        QObject::connect(&palette, &ScreenshotToolPalette::undoRequested,
                         uiSession->connections.get(),
                         [canvas]() { static_cast<void>(canvas->undo()); });
        QObject::connect(&palette, &ScreenshotToolPalette::redoRequested,
                         uiSession->connections.get(),
                         [canvas]() { static_cast<void>(canvas->redo()); });

        QObject::connect(&palette, &ScreenshotToolPalette::watermarkPreviewChanged,
                         uiSession->connections.get(),
                         [canvas](const SnowCanvasWatermarkConfig& config) {
                             canvas->previewCanvasWatermarkConfig(config);
                         });

        QObject::connect(&palette, &ScreenshotToolPalette::spotlightPreviewChanged,
                         uiSession->connections.get(),
                         [canvas](const SnowCanvasSpotlightConfig& config) {
                             canvas->previewCanvasSpotlightConfig(config);
                         });
        QObject::connect(&palette, &ScreenshotToolPalette::textStylePopupInteractionBegan,
                         uiSession->connections.get(),
                         [canvas]() { canvas->beginTextStylePopupInteraction(); });
        QObject::connect(&palette, &ScreenshotToolPalette::textStylePopupInteractionEnded,
                         uiSession->connections.get(),
                         [canvas, this]() { canvas->endTextStylePopupInteraction(toolbarWindow); });
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::drawingDeactivationRequested,
                         uiSession->connections.get(), [this, &palette]() {
                             palette.clearActiveTool();
                             areaWindow->setInputMode(
                                 ScreenRecordingAreaWindow::InputMode::PassThrough);
                         });
        new snow_shot::presentation::ScreenshotStyleBinding(palette, *canvas,
                                                            uiSession->connections.get());
        QObject::connect(areaWindow, &ScreenRecordingAreaWindow::drawingWheelRequested,
                         uiSession->connections.get(), [canvas, &palette](int direction) {
                             static_cast<void>(snow_shot::presentation::stepScreenshotStyle(
                                 palette, *canvas, direction));
                         });
        snow_shot::presentation::applyScreenshotCanvasToolStyles(
            *canvas, snow_shot::presentation::screenshotCanvasToolStyleDefaults());
        palette.setCreationStyleDefaults(
            snow_shot::presentation::screenshotCanvasToolStyleDefaults());
        palette.setHistoryState(canvas->canvasHistoryState());
        palette.setStyleToolbarState(canvas->canvasStyleToolbarState());
        palette.setWatermarkConfig(canvas->canvasWatermarkConfig());
        palette.setSpotlightConfig(canvas->canvasSpotlightConfig());
    }

    void cancelPendingStart() {
        ++startGeneration;
        startScheduled = false;
        countdownTimer.stop();
        if (sessionStatus.busyOperation() ==
            ScreenshotToolPalette::RecordingBusyOperation::CountingDown) {
            clearCountdown();
            sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
            automationRevision = snow_shot::presentation::nextAutomationRevision();
        }
    }

    using Command = ScreenshotToolPalette::RecordingCommand;
    enum class StartResult { Accepted, PermissionDenied, Unavailable };

    bool invokeRecordingCommand(Command command) {
        if (sessionEnding ||
            !sessionStatus.allows(command, trimRequested,
                                  trimRequested && (!trimSession || !trimSession->ready())))
            return false;
        switch (command) {
        case Command::Start:
            return start() == StartResult::Accepted;
        case Command::Stop:
            if (sessionOutputSettings.chooseAtExport)
                beginTrim(false);
            else
                stop(false);
            break;
        case Command::Pause:
            pause();
            break;
        case Command::Resume:
            resume();
            break;
        case Command::Copy:
        case Command::Save:
            if (trimSession)
                trimSession->exportClip(command == Command::Save);
            else if (sessionOutputSettings.chooseAtExport)
                beginTrim(false);
            else if (command == Command::Save)
                beginTrim(true);
            else
                stop(true);
            break;
        case Command::Trim:
            if (trimRequested)
                return exitTrim();
            beginTrim(false);
            break;
        case Command::Close:
            close();
            break;
        case Command::OpenFolder:
            openFolder();
            break;
        }
        return true;
    }

    void clearRecordingOperation() {
        operation.clear();
        latestExportId.clear();
        pendingSubmission.reset();
        pendingOutputPath.clear();
        retainedSourcePath.clear();
        renderFailurePolicy = RecordingRenderJob::FailurePolicy::AwaitDecision;
        finalizedOutputPath.clear();
        finalizedDurationMilliseconds = 0;
        automationError.clear();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
    }

    void beginRecordingOperation(const QString& sourcePath = {}) {
        clearRecordingOperation();
        operation = QUuid::createUuid().toString(QUuid::WithoutBraces);
        uiSession->exportState = {operation, {}, {}};
        retainedSourcePath = sourcePath;
    }

    void restoreManualRecordingSettings() {
        if (automationOwned && !automationNextStart) {
            automationRevision = snow_shot::presentation::nextAutomationRevision();
            automationOptions = {};
            automationOwned = false;
            webcamSettingsRefreshPending = true;
            followSettingsRefreshPending = true;
            const snow_shot::storage::RecordingSettings settings;
            microphoneEnabled = settings.microphoneEnabled();
            systemAudioEnabled = settings.systemAudioEnabled();
            microphoneGainDb = settings.microphoneGainDb();
            systemAudioGainDb = settings.systemAudioGainDb();
            outputFormat = settings.outputFormat();
            mouseTrailColor = settings.mouseTrailColor();
            mouseTrailDurationMs = settings.mouseTrailDurationMs();
            keyboardSize = settings.keyboardSize();
            keyboardBackgroundColor = settings.keyboardBackgroundColor();
            keyboardForegroundColor = settings.keyboardForegroundColor();
            mouseClickColor = settings.mouseClickColor();
            mouseHighlightEnabled = settings.mouseHighlightEnabled();
            recordMouseClicks = settings.recordMouseClicks();
            recordMouseScrolling = settings.recordMouseScrolling();
            mouseHighlightColor = settings.mouseHighlightColor();
            mouseHighlightRadius = settings.mouseHighlightRadius();
            showCursor = settings.showCursor();
            showKeyboard = settings.showKeyboard();
            recordNumberKeys = settings.recordNumberKeys();
            recordLettersAndSymbols = settings.recordLettersAndSymbols();
            recordControlKeys = settings.recordControlKeys();
            preserveKeyboardShortcuts = settings.preserveKeyboardShortcuts();
            startDelaySeconds = settings.startDelaySeconds();
            postProcessingEnabled = settings.postProcessingEnabled();
            postProcessingEffect = settings.postProcessingEffect();
            progressBarSize = settings.progressBarSize();
            progressBarColor = settings.progressBarColor();
            // Restore saved follow options while startup is still editable.
            if (uiSession)
                syncUi();
        }
    }

    StartResult start() {
        if (sessionEnding)
            return StartResult::Unavailable;
        if (trimRequested && !exitTrim())
            return StartResult::Unavailable;
        if (!isOpen() || !recordingOptionsEditable()) {
            return StartResult::Unavailable;
        }
        areaWindow->cancelWebcamInteraction();
        restoreManualRecordingSettings();
        automationNextStart = false;
        const auto sources = inputs();
        if (!sources.capturesScreen() && !sources.microphone && !sources.systemAudio) {
            showRecordingModal(
                tr("Enable the microphone or system audio before starting an M4A recording."),
                adqt::widgets::AdModal::Preset::Confirm);
            return StartResult::Unavailable;
        }
        sessionOutputSettings =
            directRecordingSettings(outputFormat, sources, captureRegion.size(), automationOptions);
        refreshWebcamSettings();
        if (!allowRecording(sources, true)) {
            setCaptureActivity(false);
            return StartResult::PermissionDenied;
        }
        setCaptureActivity(true);
        if (!uiSession)
            return StartResult::Unavailable;
        // A new accepted recording owns the state even during its countdown.
        // Earlier retained sources remain on disk; earlier exports cease being
        // eligible for this recording's Copy action.
        beginRecordingOperation();
        if (startDelaySeconds > 0) {
            beginCountdown();
            return StartResult::Accepted;
        }
        return scheduleStart();
    }

    void beginCountdown() {
        const int seconds = std::clamp(startDelaySeconds, 1, 10);
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::countingDown();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        // The busy status stops the motion preview and blocks recording-area
        // interactions before the countdown overlay appears.
        syncUi();
        // One clock drives both the overlay and the actual start, so the
        // displayed seconds can never drift away from the recording start.
        countdownTotalMilliseconds = static_cast<qint64>(seconds) * 1000;
        countdownElapsed.start();
        if (followsMouse() && uiSession) {
            if (!uiSession->followCountdown) {
                auto countdown = std::make_unique<
                    snow_shot::presentation::recording::RecordingCountdownOverlay>();
                countdown->setObjectName(QStringLiteral("screenRecordingFollowMouseCountdown"));
                countdown->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint |
                                          Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus |
                                          Qt::WindowTransparentForInput);
                countdown->setAttribute(Qt::WA_ShowWithoutActivating);
#ifdef Q_OS_MACOS
                countdown->setAttribute(Qt::WA_MacAlwaysShowToolWindow);
                snow_shot::platform::configureScreenRecordingToolbarWindow(countdown.get());
#endif
                uiSession->followCountdown = std::move(countdown);
            }
            auto* countdown = uiSession->followCountdown.get();
            auto* screen = QGuiApplication::screenAt(QCursor::pos());
            if (!screen)
                screen = QGuiApplication::primaryScreen();
            if (screen)
                countdown->move(screen->geometry().center() -
                                QPoint(countdown->width() / 2, countdown->height() / 2));
            countdown->start(seconds);
        } else if (areaWindow) {
            areaWindow->startCountdown(seconds);
        }
        countdownTimer.start();
    }

    void tickCountdown() {
        if (sessionStatus.busyOperation() !=
            ScreenshotToolPalette::RecordingBusyOperation::CountingDown) {
            countdownTimer.stop();
            return;
        }
        const qint64 remaining = countdownTotalMilliseconds - countdownElapsed.elapsed();
        if (remaining > 0) {
            if (areaWindow != nullptr) {
                areaWindow->updateCountdown(remaining);
            }
            if (uiSession && uiSession->followCountdown)
                uiSession->followCountdown->setRemainingMilliseconds(remaining);
            return;
        }
        countdownTimer.stop();
        clearCountdown();
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        scheduleStart();
    }

    bool needsMicrophonePermission() const {
        return inputs().microphone;
    }

    bool needsInputMonitoringPermission() const {
        return !audioOnly() && (showKeyboard || recordMouseClicks || recordMouseScrolling ||
                                mouseTrailColor.alpha() != 0 || mouseClickColor.alpha() != 0);
    }

    bool allowRecording(RecordingInputs sources, bool notify) {
        return !permissionCheck ||
               permissionCheck(sources.needsScreenPermission(), sources.microphone,
                               needsInputMonitoringPermission(), notify);
    }

    bool canChangeRecordingArea() const {
        return recordingOptionsEditable() && !sessionEnding && !trimRequested && !trimSession &&
               uiSession && areaWindow->canRestoreRecordingRegion() &&
               toolbarWindow->palette()->recordingExportSettingsVisible();
    }

    bool selectCurrentScreen() {
        const auto* screen = QGuiApplication::screenAt(QCursor::pos());
        if (!screen)
            return false;
        const QRect currentScreen = recordingDisplayBounds(*screen);
        if (!currentScreen.isValid())
            return false;

        QRect allScreens;
        for (const auto* display : QGuiApplication::screens())
            allScreens = allScreens.united(recordingDisplayBounds(*display));

        // Match screenshot selection: expand a whole display to the desktop.
        const bool expandToAllScreens =
            recordingRegion == currentScreen || recordingRegion == allScreens;
        return areaWindow->restoreRecordingRegion(expandToAllScreens ? allScreens : currentScreen);
    }

    void navigateAreaHistory(bool previous) {
        if (!canChangeRecordingArea())
            return;
        const auto entries = snow_shot::storage::RecordingAreaHistorySettings().entries();
        if (areaHistoryIndex >= entries.size())
            areaHistoryIndex = -1;
        if (areaHistoryIndex < 0 && !previous)
            return;
        const qsizetype step = previous ? -1 : 1;
        qsizetype index = areaHistoryIndex < 0 ? entries.size() - 1 : areaHistoryIndex + step;
        for (; index >= 0 && index < entries.size(); index += step) {
            const auto& entry = entries.at(index);
            if (entry.coordinateSpace != snow_shot::storage::recordingAreaCoordinateSpace())
                continue;
            bool onDesktop = false;
            for (const auto* screen : QGuiApplication::screens())
                onDesktop =
                    onDesktop || recordingDisplayBounds(*screen).intersects(entry.rectangle);
            if (!onDesktop)
                continue;
            const QScopedValueRollback<bool> restoring(restoringAreaHistory, true);
            if (areaWindow->restoreRecordingRegion(entry.rectangle))
                areaHistoryIndex = index;
            return;
        }
    }

    StartResult scheduleStart() {
        if (!audioOnly() && webcamFailed) {
            snow_webcam_retry(webcam.get());
            webcamFailed = false;
        }
        if (!allowRecording(sessionOutputSettings.inputs, true)) {
            setCaptureActivity(false);
            return StartResult::PermissionDenied;
        }
        setCaptureActivity(true);
        if (!uiSession)
            return StartResult::Unavailable;
        startScheduled = true;
        if (auto* popover = toolbarWindow->palette()->recordingFollowMousePopover()) {
            popover->hide();
        }
        syncPreview();
        uiSession->preview->stopAndClear(true);
        operationTimer.start();
        const quint64 generation = startGeneration;
        QTimer::singleShot(0, &owner, [this, generation]() {
            // An old callback must neither start a replacement session nor
            // clear the pending flag of a newer request.
            if (generation != startGeneration) {
                return;
            }
            startScheduled = false;
            if (sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle ||
                sessionStatus.busy() || recordingSession != nullptr || !isOpen()) {
                return;
            }
            sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::starting();
            if (sessionOutputSettings.inputs.capturesScreen()) {
                pendingAreaHistory = std::make_shared<RecordingAreaHistoryCommit>();
                pendingAreaHistory->rectangle = recordingRegion;
                pendingAreaHistory->configuration =
                    &snow_shot::storage::ApplicationStorage::instance().configuration();
            } else {
                pendingAreaHistory.reset();
            }
            discardPendingStart = false;
            automationRevision = snow_shot::presentation::nextAutomationRevision();
            syncUi();

            // Snapshot every UI and storage value on the GUI thread; the worker
            // below must not touch either.
            const snow_shot::storage::RecordingSettings settings;
#ifdef Q_OS_MACOS
            sessionCaptureBackendPreference = QStringLiteral("auto");
#else
            sessionCaptureBackendPreference = settings.apiMode();
#endif
            const auto sources = sessionOutputSettings.inputs;
            sessionDeferred = postProcessingEnabled && sources.capturesScreen();
            const uint32_t overlay = postProcessingEffect == QStringLiteral("playback_time")
                                         ? SNOW_RECORDING_PLAYBACK_OVERLAY_PLAYBACK_TIME
                                         : SNOW_RECORDING_PLAYBACK_OVERLAY_PROGRESS_BAR;
            const auto barSize = static_cast<uint32_t>(progressBarSize);
            const uint32_t barColor = packedRgba(progressBarColor);
            std::optional<RecordingKeyboardFont> keyboardFont;
            areaCaptureExcluded = followsMouse();
            refreshAreaCaptureExclusion();
            if (sources.capturesScreen() &&
                !automationOptions.value(QStringLiteral("capture_toolbar"))
                     .toBool(settings.captureToolbarInRecording())) {
                excludeToolbarFromCapture();
            }
            const auto excludedWindowIds =
                sources.capturesScreen() ? recordingExcludedWindowIds() : QVector<std::uint32_t>{};
            const auto previewRetirement = audioPreviewRetirement;
            SnowCaptureDirectRecordingConfig config{};
            config.version = SNOW_CAPTURE_DIRECT_RECORDING_CONFIG_VERSION;
            config.struct_size = sizeof(config);
            config.output_format = sessionOutputSettings.profile.format;
            config.enable_microphone = sessionOutputSettings.inputs.microphone;
            config.enable_system_audio = sessionOutputSettings.inputs.systemAudio;
            config.microphone_gain_db = microphoneGainDb;
            config.system_audio_gain_db = systemAudioGainDb;
            config.audio_bitrate_kbps = sessionOutputSettings.profile.audioBitrateKbps;
            config.audio_mode =
                sources.media != RecordingMedia::Animation &&
                        automationOptions.value(QStringLiteral("separate_audio_tracks"))
                            .toBool(settings.separateAudioTracks())
                    ? SNOW_CAPTURE_RECORDING_AUDIO_SEPARATE
                    : SNOW_CAPTURE_RECORDING_AUDIO_MIXED;
            if (const auto& video = sessionOutputSettings.profile.video) {
                keyboardFont.emplace();
                const RecordingKeyboardTheme keyboardTheme(keyboardBackgroundColor,
                                                           keyboardForegroundColor);
                config.x = captureRegion.x();
                config.y = captureRegion.y();
                config.width = static_cast<uint32_t>(captureRegion.width());
                config.height = static_cast<uint32_t>(captureRegion.height());
                config.capture_backend = recordingCaptureBackendPreference(settings);
                config.capture_fps = video->captureFps;
                config.output_fps = video->targetFps;
                config.mouse_effects_fps = static_cast<uint32_t>(settings.mouseEffectsFrameRate());
                config.maximum_width = static_cast<uint32_t>(video->maximumSize.width());
                config.maximum_height = static_cast<uint32_t>(video->maximumSize.height());
                config.codec = video->codec;
                config.preset = video->preset;
                // Deferred sources adjust their own first pass. Keep the original profile for
                // trimming and export, including retries after a failed MP4 upgrade.
                config.quality = !sessionDeferred && sessionOutputSettings.profile.exportPreset != 0
                                     ? snow_recording_reencode_source_quality(video->quality)
                                     : video->quality;
                config.encoder_preference = video->useHardwareEncoder
                                                ? SNOW_CAPTURE_ENCODER_PREFERENCE_HARDWARE
                                                : SNOW_CAPTURE_ENCODER_PREFERENCE_SOFTWARE;
                config.loop_animated_images = sessionOutputSettings.profile.loopAnimatedImages;
                config.show_cursor = showCursor;
                config.mouse_trail_rgba = packedRgba(mouseTrailColor);
                config.mouse_click_rgba = packedRgba(mouseClickColor);
                config.mouse_trail_duration_ms = static_cast<uint32_t>(mouseTrailDurationMs);
                config.mouse_highlight_radius = static_cast<uint32_t>(mouseHighlightRadius);
                config.mouse_highlight_rgba =
                    mouseHighlightEnabled ? packedRgba(mouseHighlightColor) : 0u;
                config.record_mouse_clicks = recordMouseClicks;
                config.record_mouse_scrolling = recordMouseScrolling;
                config.show_keyboard = showKeyboard;
                config.keyboard_background_rgba = packedRgba(keyboardTheme.background);
                config.keyboard_text_rgba = packedRgba(keyboardTheme.text);
                config.keyboard_border_rgba = packedRgba(keyboardTheme.border);
                config.keyboard_size = static_cast<uint32_t>(keyboardSize);
                config.record_number_keys = recordNumberKeys;
                config.record_letters_and_symbols = recordLettersAndSymbols;
                config.record_control_keys = recordControlKeys;
                config.preserve_keyboard_shortcuts = preserveKeyboardShortcuts;
                config.webcam_source = webcamEnabled ? webcam.get() : nullptr;
                config.webcam_size = static_cast<uint32_t>(webcamSize);
                config.webcam_shape = webcamShape == QStringLiteral("circle") ? 1u : 0u;
                config.webcam_offset_left = static_cast<uint32_t>(webcamOffset.x());
                config.webcam_offset_bottom = static_cast<uint32_t>(webcamOffset.y());
                config.webcam_orientation = static_cast<uint32_t>(webcamOrientation);
                config.follow_mouse = followsMouse();
                config.follow_mouse_smooth_movement = followMouseSmoothMovement;
                config.follow_mouse_reduce_jitter = followMouseReduceJitter;
                config.follow_mouse_optimize_full_screen = followMouseOptimizeFullScreen;
            }
            const QDateTime outputTimestamp = QDateTime::currentDateTime();
            const QString directoryTemplate = settings.videoSaveDirectory();
            const QString filenameTemplate = settings.videoFilenameFormat();
            auto context = captureExportContext(directoryTemplate, filenameTemplate);
            if (directoryTemplate.contains(u"{SCREEN}") || filenameTemplate.contains(u"{SCREEN}"))
                context.screen = screenshotScreenNameForNativeRegion(captureRegion);
            if (uiSession)
                uiSession->exportState.context = context;
            const QString extension = sessionOutputSettings.profile.extension;
            const bool keyboard = sources.capturesScreen() &&
                                  (showKeyboard || recordMouseClicks || recordMouseScrolling);
            const QString requestedPath =
                automationOptions.value(QStringLiteral("path")).toString();
            startupRecovery =
                std::make_shared<snow_shot::presentation::recording::StartupRecovery>();
            // Session creation blocks on capture, audio, hooks, and encoder
            // initialization; keep it off the GUI thread so the busy state can
            // paint. The FFI error string is thread-local, so it is read here.
            startFuture = std::async(
                std::launch::async,
                snow_shot::runtime::trackRuntimeWork(
                    [config, excludedWindowIds, directoryTemplate, filenameTemplate,
                     outputTimestamp, context, extension, keyboard, keyboardFont, requestedPath,
                     previewRetirement, deferred = sessionDeferred, overlay, barColor, barSize,
                     exportPreset = sessionOutputSettings.chooseAtExport
                                        ? 0u
                                        : sessionOutputSettings.profile.exportPreset,
                     recovery = startupRecovery,
                     webcamLease = config.webcam_source ? webcam : nullptr,
                     areaHistory = pendingAreaHistory]() mutable -> StartAttemptResult {
                        Q_UNUSED(webcamLease);
                        if (previewRetirement.valid())
                            previewRetirement.wait();
                        snow_shot::platform::applyApplicationQoSToCurrentThread();
                        StartAttemptResult result;
                        result.session.get_deleter().activity =
                            snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
                        if (requestedPath.isEmpty()) {
                            const auto directories =
                                snow_shot::presentation::recording::screenRecordingDirectories(
                                    directoryTemplate, outputTimestamp, context);
                            const auto baseName =
                                snow_shot::storage::expandScreenshotExportVariables(
                                    filenameTemplate, outputTimestamp, context);
                            result.outputLease =
                                snow_shot::presentation::recording::reserveRecordingOutputPath(
                                    directories, baseName, extension);
                        } else {
                            result.outputLease =
                                snow_shot::presentation::recording::reserveRecordingPath(
                                    requestedPath);
                        }
                        if (result.outputLease)
                            result.outputPath = *result.outputLease;
                        if (result.outputPath.isEmpty()) {
                            result.failure = QCoreApplication::translate(
                                "ScreenRecordingController",
                                "Unable to create the recording directory");
                            return result;
                        }
                        static_cast<void>(recovery->publishOutput(result.outputPath));
                        const QByteArray outputUtf8 =
                            QDir::toNativeSeparators(result.outputPath).toUtf8();
                        const RecordingKeyboardLabels labels(keyboard);
                        config.output_file_utf8 = outputUtf8.constData();
                        if (keyboardFont) {
                            keyboardFont->applyTo(config);
                            config.keyboard_labels = labels.entries.constData();
                            config.keyboard_label_count =
                                static_cast<uint32_t>(labels.entries.size());
                            config.exclusions.windows = excludedWindowIds.constData();
                            config.exclusions.window_count =
                                static_cast<size_t>(excludedWindowIds.size());
                        }
                        SnowRecordingSession* created = nullptr;
                        const SnowRecordingDeferredOptions deferredOptions{
                            SNOW_RECORDING_DEFERRED_OPTIONS_VERSION,
                            sizeof(SnowRecordingDeferredOptions),
                            overlay,
                            barColor,
                            nullptr,
                            barSize,
                            exportPreset};
                        const SnowRecordingResult createResult =
                            deferred ? snow_recording_session_create_deferred(
                                           &config, &deferredOptions, &created)
                                     : snow_recording_session_create_direct(&config, &created);
                        result.session.reset(created);
                        if (createResult != SNOW_RECORDING_RESULT_OK || result.session == nullptr ||
                            snow_recording_session_start(result.session.get()) == 0) {
                            result.failure = recordingFailure();
                            return result;
                        }
                        if (areaHistory) {
                            areaHistory->started.store(true);
                            QMetaObject::invokeMethod(
                                areaHistory->configuration,
                                [areaHistory] { areaHistory->commit(); }, Qt::QueuedConnection);
                        }
                        return result;
                    }));
            startPollTimer.start();
        });
        return StartResult::Accepted;
    }

    void pollStart() {
        if (!startFuture.valid() ||
            startFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            return;
        }
        startPollTimer.stop();
        StartAttemptResult result = startFuture.get();
        if (pendingAreaHistory) {
            pendingAreaHistory->commit();
            if (pendingAreaHistory->saved)
                areaHistoryIndex = -1;
        }
        if (discardPendingStart) {
            discardPendingStart = false;
            recordingSession = std::move(result.session);
            if (recordingSession != nullptr) {
                discard();
            } else {
                sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
                automationRevision = snow_shot::presentation::nextAutomationRevision();
                restoreRecordingCaptureVisibility();
            }
            return;
        }
        if (uiSession == nullptr) {
            // The UI was retired while the backend was starting. A session that
            // did start is shut down through the regular finalization path; any
            // other attempt is destroyed when this result is dropped.
            if (result.session != nullptr && !result.failure.failed()) {
                recordingSession = std::move(result.session);
                pendingOutputPath = result.outputPath;
                pendingOutputLease = std::move(result.outputLease);
                sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::recording();
                automationRevision = snow_shot::presentation::nextAutomationRevision();
                stop(false);
                return;
            }
            result.session.reset();
            restoreRecordingCaptureVisibility();
            sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
            automationRevision = snow_shot::presentation::nextAutomationRevision();
            if (!result.failure.silent() && result.failure.failed()) {
                report(QStringLiteral("recording.failed"), QtWarningMsg, result.failure.detail);
            }
            return;
        }
        if (result.session == nullptr || result.failure.failed()) {
            result.session.reset();
            restoreRecordingCaptureVisibility();
            sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
            automationRevision = snow_shot::presentation::nextAutomationRevision();
            syncUi();
            syncAreaPresentation();
            if (toolbarWindow != nullptr) {
                toolbarWindow->show();
                toolbarWindow->raise();
            }
            if (!result.failure.silent())
                showError(result.failure.detail);
            return;
        }

        recordingSession = std::move(result.session);
        pendingOutputPath = result.outputPath;
        pendingOutputLease = std::move(result.outputLease);
        durationMilliseconds = 0;
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::recording();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        syncUi();
        syncAreaPresentation();
        if (toolbarWindow != nullptr) {
            showRecordingControls();
        }
        durationTimer.start();
        refreshAreaCaptureExclusion();
        if (toolbarSurfaceGuard)
            toolbarSurfaceGuard->refresh();
        if (toolbarWindow)
            toolbarWindow->refreshAutoHideControl();
        report(QStringLiteral("recording.started"));
    }

    void pause() {
        if (recordingSession == nullptr ||
            sessionStatus.state() != ScreenshotToolPalette::RecordingState::Recording ||
            sessionStatus.busy()) {
            return;
        }
        if (snow_recording_session_pause(recordingSession.get()) == 0) {
            showError(captureError());
            return;
        }
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::paused();
        stopFollowTracking();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        report(QStringLiteral("recording.paused"));
        syncUi();
    }

    void resume() {
        if (recordingSession == nullptr ||
            sessionStatus.state() != ScreenshotToolPalette::RecordingState::Paused ||
            sessionStatus.busy()) {
            return;
        }
        if (snow_recording_session_resume(recordingSession.get()) == 0) {
            showError(captureError());
            return;
        }
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::recording();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        report(QStringLiteral("recording.resumed"));
        durationTimer.start();
        syncUi();
    }

    void resetTrim() {
        trimRequested = false;
        trimSaveWhenReady = false;
        if (trimSession)
            trimSession->detach();
        trimSession = nullptr;
        if (areaWindow) {
            areaWindow->setAudioOnly(audioOnly());
            areaWindow->setTrimming(false);
            areaWindow->setRecordingRegion(recordingRegion);
        }
    }

    bool exitTrim() {
        if (!trimSession || !trimSession->ready() || !uiSession)
            return false;
        resetTrim();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        syncUi();
        return true;
    }

    using Submission = RecordingExportCoordinator::Submission;

    bool canReplaceRecording() const {
        return !latestExportId.isEmpty() && !recordingSession && !sessionStatus.busy() &&
               !startScheduled && (!trimSession || trimSession->ready());
    }

    Submission submission(QString path, QString format, bool copy, qint64 duration) const {
        const snow_shot::storage::RecordingSettings settings;
        Submission result;
        result.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        result.recordingId = operation;
        result.destination = std::move(path);
        result.format = std::move(format);
        result.recoveryOutput = pendingOutputPath;
        result.durationMs = duration;
        result.copy = copy;
        result.notify = settings.notifyAfterExportCompletes();
        result.autoExit = settings.autoExitAfterRecordingEnds();
        result.automated = automationOwned;
        result.showProgress = !automationOwned || !automationCommand;
        return result;
    }

    void observeExport(const Submission& request,
                       const RecordingExportCoordinator::Snapshot& state) {
        if (request.recordingId == operation && request.id == latestExportId) {
            automationError = state.error;
            automationRevision = snow_shot::presentation::nextAutomationRevision();
        }
        if (request.automated)
            emit owner.exportTaskChanged(state.toJson(request), state.terminal());
    }

    void deliverExport(const Submission& request,
                       const RecordingExportCoordinator::Snapshot& state) {
        const bool ok = state.phase == RecordingExportState::Phase::Succeeded;
        if (ok && uiSession)
            uiSession->exportState.recordSuccess(request.recordingId, request.destination);
        // Automation tracks the latest submission and survives UI teardown.
        if (operation == request.recordingId && latestExportId == request.id) {
            retainedSourcePath = state.sourceRetained() ? state.sourcePath : QString();
            if (ok) {
                finalizedOutputPath = request.destination;
                const auto duration = state.durationMs.value_or(0);
                finalizedDurationMilliseconds = duration > 0 ? duration : request.durationMs;
            }
        }
        const QPointer<ScreenRecordingController> guard(&owner);
        observeExport(request, state);
        if (!guard || !ok)
            return;
        snow_shot::diagnostics::DiagnosticsService::instance().record(
            QtInfoMsg, QStringLiteral("snow_shot.recording"),
            QStringLiteral("recording.export_finished"), {},
            {{QStringLiteral("operation"), request.recordingId},
             {QStringLiteral("task_id"), request.id}});
        if (request.recovered)
            request.recovered();
        if (request.copy)
            copyFileToClipboard(request.destination);
        if (guard)
            notifyExportCompleted(request.destination, request.notify);
        if (guard)
            emit guard->finalized();
    }

    void acceptTrimExports(std::function<void()> recovered = {}) {
        trimSession->reportError = [this](const QString& error) { showError(error); };
        trimSession->presentationChanged = [this] { syncPreview(); };
        trimSession->showRenderWindow = [this] { return !automationOwned || !automationCommand; };
        trimSession->submitted =
            [this, recovered = std::move(recovered)](RecordingClipExportJob* job, bool copy,
                                                     const QString& format, qint64 duration) {
                auto request = submission(job->destination, format, copy, duration);
                request.recovered = recovered;
                latestExportId = request.id;
                finalizedOutputPath.clear();
                const QPointer<RecordingClipExportJob> guard(job);
                exports.announce(request, job);
                if (guard && request.autoExit)
                    destroyUi();
                if (guard)
                    guard->start();
            };
    }

    void beginTrim(bool save) {
        if (trimRequested || sessionStatus.busy() || !recordingSession || !uiSession)
            return;
        trimRequested = true;
        trimSaveWhenReady = save;
        stop(false);
        uiSession->preview->stopAndClear();
        if (!followCaptureActive())
            areaWindow->setTrimming(true);
        trimSession = new RecordingTrimSession(areaWindow, toolbarWindow, &owner,
                                               sessionOutputSettings.chooseAtExport);
        acceptTrimExports();
    }

    void stop(bool copyToClipboard) {
        if (sessionStatus.busy()) {
            return;
        }
        if (sessionStatus.state() == ScreenshotToolPalette::RecordingState::Idle ||
            recordingSession == nullptr) {
            return;
        }

        // Freeze the media endpoint before UI teardown or worker scheduling.
        static_cast<void>(snow_recording_session_request_stop(recordingSession.get()));
        if (!trimRequested) {
            pendingSubmission =
                submission(pendingOutputPath, sessionOutputSettings.profile.extension,
                           copyToClipboard, durationMilliseconds);
            latestExportId = pendingSubmission->id;
        }
        sessionStatus = sessionStatus.finishing(copyToClipboard);
        stopFollowTracking();
        setCaptureActivity(false);
        stopAudioMeter();
        exclusionPollTimer.stop();
        durationTimer.stop();
        // Keep the final duration on screen while the file is finalized;
        // pollFinalization resets it once the operation completes.
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        syncUi();
        // The member keeps ownership; pollFinalization destroys the session
        // only after the asynchronous stop has joined the worker.
        SnowRecordingSession* session = recordingSession.get();
        finalizationFuture = std::async(
            std::launch::async, snow_shot::runtime::trackRuntimeWork(
                                    [session, deferred = sessionDeferred, trim = trimRequested] {
                                        snow_shot::platform::applyApplicationQoSToCurrentThread();
                                        return FinalizationResult::finish(session, deferred, trim);
                                    }));
        finalizationPollTimer.start();
        if (pendingSubmission)
            exports.announce(*pendingSubmission);
    }

    void pollFinalization() {
        if (!finalizationFuture.valid() || finalizationFuture.wait_for(std::chrono::milliseconds(
                                               0)) != std::future_status::ready) {
            return;
        }
        finalizationPollTimer.stop();
        FinalizationResult result = finalizationFuture.get();
        recordingSession.reset();
        const bool returningToSelection =
            result.ok && !trimRequested && pendingSubmission && !pendingSubmission->autoExit;
        restoreRecordingCaptureVisibility(returningToSelection && followMouseSmoothMovement);
        if (trimRequested) {
            QString sourcePath = pendingOutputPath;
            if (result.source && !result.source->path.isEmpty()) {
                sourcePath = result.source->path;
                retainedSourcePath = sourcePath;
            }
            pendingOutputLease.reset();
            if (!result.ok) {
                resetTrim();
                sourceFailed(result.failure);
                return;
            }
            sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
            syncUi();
            if (trimSession && uiSession) {
                const auto options = sessionOutputSettings.profile.clipOptions();
                trimSession->open(sourcePath, pendingOutputPath, options, sessionDeferred,
                                  trimSaveWhenReady, uiSession->exportState.context,
                                  sessionOutputSettings.profile.exportPreset);
            }
            return;
        }
        auto request = std::exchange(pendingSubmission, std::nullopt);
        if (!result.ok || !request) {
            pendingOutputLease.reset();
            if (request)
                exports.finish(request->id, RecordingExportTask::Outcome::Failed,
                               result.failure.detail);
            sourceFailed(result.failure);
            return;
        }

        auto* screen = recordingRegionScreen();
        QRect anchor;
        if (areaWindow && !followGuideReturn)
            anchor = areaWindow->frameGeometry();
#ifdef Q_OS_MACOS
        else
            anchor = recordingRegion;
#else
        else
            anchor = ScreenshotGeometryMapper::logicalRectForPhysicalRect(recordingRegion, screen);
#endif
        RecordingRenderJob* job = nullptr;
        if (result.source) {
            job = new RecordingRenderJob(std::move(*result.source), request->showProgress, screen,
                                         &exports, anchor);
        } else if (!sessionDeferred && sessionOutputSettings.profile.exportPreset != 0) {
            job = new RecordingRenderJob(
                RecordingRenderJob::Mp4Upgrade{request->destination,
                                               sessionOutputSettings.profile.clipOptions(),
                                               sessionOutputSettings.profile.exportPreset},
                request->showProgress, screen, &exports, anchor);
        }
        auto outputLease = std::move(pendingOutputLease);
        if (job) {
            job->destination = request->destination;
            job->destinationLease = std::move(outputLease);
            job->setFailurePolicy(renderFailurePolicy);
            exports.attach(request->id, job);
        }
        const auto id = request->id;
        const QPointer<ScreenRecordingController> guard(&owner);
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
        durationMilliseconds = 0;
        if (request->autoExit)
            destroyUi();
        else
            syncUi();
        if (!guard)
            return;
        if (job)
            job->start();
        else {
            outputLease.reset();
            exports.finish(id, RecordingExportTask::Outcome::Succeeded);
        }
    }

    void sourceFailed(const snow_shot::CaptureFailure& failure) {
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
        durationMilliseconds = 0;
        automationError = failure.detail;
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        syncUi();
        if (!failure.silent())
            showError(failure.detail);
    }

    void notifyExportCompleted(const QString& path, bool enabled) {
        if (enabled)
            emit owner.exportNotificationRequested(path);
    }

    bool pollSessionLiveness() {
        if (recordingSession == nullptr || sessionStatus.busy() ||
            sessionStatus.state() == ScreenshotToolPalette::RecordingState::Idle) {
            return false;
        }
        SnowRecordingState nativeState = SNOW_RECORDING_STATE_CREATED;
        if (snow_recording_session_state(recordingSession.get(), &nativeState) == 0 ||
            nativeState != SNOW_RECORDING_STATE_STOPPED) {
            return false;
        }
        stop(false);
        return true;
    }

    void openFolder() {
        const auto target = uiSession ? uiSession->exportState : RecordingSessionExports{};
        static_cast<void>(snow_shot::presentation::recording::openScreenRecordingFolder(
            target.context, target.latestSuccessfulPath, fileManager));
    }

    QString recoveryMarkerDirectory() const {
#ifdef SNOW_SHOT_TEST_HOOKS
        if (!recoveryDirectoryForTests.isEmpty())
            return recoveryDirectoryForTests;
#endif
        return snow_shot::app::distribution::writableDataDirectory();
    }

    void offerRecovery(const QString& marker) {
        if (sessionEnding || marker.isEmpty() || offeredRecoveryMarkers.contains(marker))
            return;
        offeredRecoveryMarkers.insert(marker);
        recoveryMarkers.append(marker);
        offerNextRecovery();
    }

    void offerNextRecovery() {
        if (sessionEnding || recoveryNotice || isOpen())
            return;
        while (!recoveryMarkers.isEmpty() && !recoveryNotice)
            showRecovery(recoveryMarkers.takeFirst());
    }

    void showRecovery(const QString& marker) {
        using namespace snow_shot::presentation::recording;
        auto record = loadRecovery(marker);
        if (!record)
            return;
        *record = refreshRecoveryStaging(std::move(*record));
        const QString existing = QFileInfo(record->sourcePath).isFile()   ? record->sourcePath
                                 : QFileInfo(record->outputPath).isFile() ? record->outputPath
                                                                          : QString();
        const QString folder = recoveryDirectory(*record);
        const QString openTarget = !existing.isEmpty()                ? existing
                                   : record->stagingPaths.size() == 1 ? record->stagingPaths.front()
                                                                      : folder;
        if (existing.isEmpty() && !QFileInfo(folder).isDir())
            return;
        auto* notice =
            new QMessageBox(QMessageBox::Information, tr("Screen recording recovery"),
                            tr("A recording was interrupted when Windows ended the "
                               "session. Recover the saved recording or open its folder"),
                            QMessageBox::NoButton, QApplication::activeWindow());
        recoveryNotice = notice;
        QObject::connect(notice, &QObject::destroyed, &owner, [this] {
            recoveryNotice.clear();
            QTimer::singleShot(0, &owner, [this] { offerNextRecovery(); });
        });
        notice->setAttribute(Qt::WA_DeleteOnClose);
        QStringList details{record->sourcePath, record->outputPath, folder};
        details.append(record->stagingPaths);
        details.removeAll(QString());
        details.removeDuplicates();
        notice->setDetailedText(details.join(QLatin1Char('\n')));
        QAbstractButton* recover = nullptr;
        if (QFileInfo(record->sourcePath).isFile() &&
            record->sourcePath.endsWith(QStringLiteral(".snowrec"), Qt::CaseInsensitive))
            recover = notice->addButton(tr("Recover"), QMessageBox::AcceptRole);
        auto* openFolder = notice->addButton(tr("Open folder"), QMessageBox::ActionRole);
        notice->addButton(QMessageBox::Close);
        QObject::connect(
            notice, &QMessageBox::buttonClicked, &owner,
            [this, record = *record, marker, openTarget, recover,
             openFolder](QAbstractButton* button) {
                if (button == openFolder) {
                    static_cast<void>(
                        snow_shot::platform::revealInFileManager(openTarget, fileManager));
                    return;
                }
                if (button != recover || sessionEnding || isOpen())
                    return;
                auto* screen = QGuiApplication::primaryScreen();
                if (!screen)
                    return;
#ifdef Q_OS_MACOS
                const QRect region = screen->availableGeometry();
#else
                const QRect region = ScreenshotGeometryMapper::physicalRectForScreen(*screen);
#endif
                open(region);
                restoreManualRecordingSettings();
                if (!uiSession)
                    return;
                beginRecordingOperation(record.sourcePath);
                trimRequested = true;
                pendingOutputPath =
                    record.outputPath.isEmpty()
                        ? QFileInfo(record.sourcePath)
                              .dir()
                              .filePath(QFileInfo(record.sourcePath).completeBaseName() +
                                        QStringLiteral(".mp4"))
                        : record.outputPath;
                uiSession->preview->stopAndClear();
                trimSession = new RecordingTrimSession(areaWindow, toolbarWindow, &owner);
                acceptTrimExports(
                    [marker, record] { static_cast<void>(clearRecovery(marker, record)); });
                trimSession->open(record.sourcePath, pendingOutputPath, {}, true, false, {});
                syncPreview();
            });
        notice->open();
    }

    snow_shot::storage::ScreenshotExportContext
    captureExportContext(const QString& directory, const QString& filename) const {
        const auto fields = snow_shot::storage::screenshotWindowNameFields(directory, filename);
        if (!fields.any())
            return {};
        // Naming ignores recording UI even when those surfaces are included in the video.
        // Inspect existing identities only; lookup must not materialize hidden controls.
        QVector<std::uintptr_t> excluded;
        for (QWidget* widget : QApplication::topLevelWidgets()) {
            bool recordingSurface = false;
            for (QWidget* parent = widget; parent; parent = parent->parentWidget())
                recordingSurface |= parent == areaWindow || parent == toolbarWindow ||
                                    RecordingRenderDialog::isRenderWindow(parent);
            for (QWindow* window = widget->windowHandle(); window;
                 window = window->transientParent())
                recordingSurface |= (areaWindow && window == areaWindow->windowHandle()) ||
                                    (toolbarWindow && window == toolbarWindow->windowHandle());
            if (!recordingSurface || !widget->internalWinId())
                continue;
#ifdef Q_OS_MACOS
            if (const auto id = snow_shot::platform::captureWindowId(widget))
                excluded.push_back(*id);
#else
            excluded.push_back(static_cast<std::uintptr_t>(widget->internalWinId()));
#endif
        }
        // recordingRegion already uses native desktop units on both supported platforms.
        return snow_shot::platform::screenshotWindowNamesAtPoint(
            QRectF(recordingRegion).center(),
            {excluded.constData(), static_cast<size_t>(excluded.size())}, fields);
    }

    void discard() {
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::stopping();
        stopFollowTracking();
        setCaptureActivity(false);
        stopAudioMeter();
        exclusionPollTimer.stop();
        durationTimer.stop();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        syncUi();
        // Destroy cancels capture and removes only the session's private staging
        // files. It can join native workers, so retain ownership off the GUI thread.
        discardFuture = std::async(
            std::launch::async,
            snow_shot::runtime::trackRuntimeWork([session = std::move(recordingSession)]() mutable {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                session.reset();
            }));
        finalizationPollTimer.start();
    }

    void pollDiscard() {
        if (!discardFuture.valid() ||
            discardFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return;
        finalizationPollTimer.stop();
        discardFuture.get();
        pendingOutputPath.clear();
        pendingOutputLease.reset();
        durationMilliseconds = 0;
        sessionStatus = ScreenshotToolPalette::RecordingSessionStatus::idle();
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        restoreRecordingCaptureVisibility();
        syncUi();
    }

    void close() {
        if (!sessionEnding && automationOwned && automationCommand) {
            renderFailurePolicy = RecordingRenderJob::FailurePolicy::KeepSource;
            exports.keepSources(operation);
        }
        finishAndClose();
    }

    void finishAndClose() {
        if (sessionEnding)
            return;
        // Snapshot the preference for an in-flight start while its UI still
        // exists. Repeated Close commands must not change that decision.
        if (startFuture.valid() && uiSession != nullptr) {
            discardPendingStart =
                snow_shot::storage::RecordingSettings().deleteFilesOnRecordingClose();
            if (discardPendingStart)
                setCaptureActivity(false);
        }
        if (recordingSession != nullptr && !sessionStatus.busy() &&
            snow_shot::storage::RecordingSettings().deleteFilesOnRecordingClose()) {
            discard();
        } else {
            stop(false);
        }
        destroyUi();
    }

    void destroyUi() {
        if (!recoveryMarkers.isEmpty())
            QTimer::singleShot(0, &owner, [this] { offerNextRecovery(); });
        stopFollowTracking();
        if (!recordingSession)
            setCaptureActivity(false);
        if (trimSession) {
            trimSession->detach();
            trimSession = nullptr;
        }
        stopAudioMeter();
        if (toolbarWindow) {
            toolbarWindow->dismissAutoHide();
            toolbarWindow->setAutoHideControlShowGuard({});
            toolbarWindow->palette()->closeRecordingAudioGainPopovers();
        }
        cancelPendingStart();
        if (uiSession == nullptr) {
            restoreRecordingCaptureVisibility();
            return;
        }
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        auto* retiring = uiSession;
        if (retiring->settingsModal)
            retiring->settingsModal->close();
        webcamTimer.stop();
        if (webcam)
            snow_webcam_set_active(webcam.get(), 0);
        uiSession = nullptr;
        areaWindow = nullptr;
        toolbarWindow = nullptr;
        // Disconnect before hiding: hide/focus events can emit canvas and geometry signals.
        retiring->preview->setEligible(false);
        retiring->preview->stopAndClear();
        // Startup owns the borrowed FFI handle until creation returns. The native
        // session then owns its own source, so this window no longer needs a lease.
        webcam.reset();
        retiring->connections.reset();
        retiring->colorSampler.reset();
        retiring->shortcuts.reset();
        retiring->toolbar->hide();
        retiring->area->hide();
        // Capture may still be joining on its worker. Hide every retained surface
        // before clearing the exclusion policies and native show guards.
        restoreRecordingCaptureVisibility();
        // Close can originate in a toolbar button's event handler.
        retiring->deleteLater();
    }

    bool excludeToolbarFromCapture() {
        // Reveal an already-collapsed control before changing capture policy.
        // Restoration also refreshes pending transitions, so inhibit auto-hide
        // until both retained windows have their new exclusion policy applied.
        QObject policyTransition;
        if (toolbarWindow)
            toolbarWindow->setAutoHideBlocked(&policyTransition, true);
        restoreToolbarCaptureVisibility();
        toolbarPopupsExcluded = true;
        const bool excluded = captureExclusion.exclude(toolbarWindow);
        if (toolbarWindow) {
            // Create the retained native surface before collecting the capture
            // configuration, even when auto-hide is currently disabled.
            static_cast<void>(captureExclusion.exclude(toolbarWindow->autoHideControlWindow()));
            toolbarSurfaceGuard = std::make_unique<adqt::widgets::AdPopupSurfaceGuard>(
                toolbarWindow, [this](QWidget* surface) { return guardToolbarSurface(surface); });
            QObject::connect(toolbarSurfaceGuard.get(),
                             &adqt::widgets::AdPopupSurfaceGuard::surfaceRequested, &owner,
                             [this](QWidget*) { toolbarExclusions.retry(); });
        }
        if (toolbarSurfaceGuard)
            toolbarSurfaceGuard->refresh();
        return excluded;
    }

    QVector<std::uint32_t> recordingExcludedWindowIds() const {
        auto ids = captureExclusion.windowIds(snow_shot::platform::captureWindowId);
        for (auto id : areaCaptureExclusion.windowIds(snow_shot::platform::captureWindowId)) {
            if (!ids.contains(id))
                ids.push_back(id);
        }
        return ids;
    }

    void refreshAreaCaptureExclusion() {
        if (!areaCaptureExcluded || !areaWindow)
            return;
        // Revalidate even an existing lease: Qt can replace the native surface.
        if (captureExclusionSetter && captureExclusionSetter(areaWindow, true))
            static_cast<void>(areaCaptureExclusion.exclude(areaWindow));
#ifdef Q_OS_MACOS
        if (!recordingSession || sessionStatus.busy())
            return;
        const auto id = snow_shot::platform::captureWindowId(areaWindow);
        if (!id)
            return;
        static_cast<void>(toolbarExclusions.canShow(
            *id, recordingExcludedWindowIds(), [this](const auto& windows) {
                SnowCaptureExclusions exclusions{windows.constData(),
                                                 static_cast<size_t>(windows.size()), nullptr, 0};
                uint64_t generation = 0;
                if (!snow_recording_session_request_exclusions(
                        recordingSession.get(), &exclusions, windows.constData(),
                        static_cast<uint32_t>(windows.size()), &generation))
                    return uint64_t{0};
                return generation;
            }));
        if (toolbarExclusions.pending())
            exclusionPollTimer.start();
#endif
    }

    void restoreRecordingCaptureVisibility(bool animateReturn = false) {
        finishFollowReturn();
        stopFollowTracking();
        if (areaWindow) {
            const QRectF lastViewport = areaWindow->captureViewport();
            const QRectF selection(recordingRegion);
            if (animateReturn && areaWindow->isVisible() && followScreen &&
                followScreen == recordingRegionScreen() && lastViewport != selection &&
                lastViewport.size() == selection.size()) {
                followGuideReturn = FollowGuideReturn{lastViewport, followNow(), followScreen};
                captureViewportTimer.start();
            } else {
                areaWindow->setFollowCaptureActive(false);
            }
        }
        followSnapshot = {};
        followScreen.clear();
        followGuide.reset();
        areaCaptureExcluded = false;
        areaCaptureExclusion.restore();
        restoreToolbarCaptureVisibility();
    }

    void restoreToolbarCaptureVisibility() {
        exclusionPollTimer.stop();
        toolbarPopupsExcluded = false;
        toolbarExclusionErrorReported = false;
        toolbarExclusions = {};
        captureExclusion.restore();
        toolbarSurfaceGuard.reset();
        if (toolbarWindow)
            toolbarWindow->refreshAutoHideControl();
    }

    QJsonObject currentAutomationOptions() const {
        return {
            {QStringLiteral("region"),
             QJsonArray{recordingRegion.x(), recordingRegion.y(), recordingRegion.width(),
                        recordingRegion.height()}},
            {QStringLiteral("format"), outputFormat},
            {QStringLiteral("post_processing"), postProcessingEnabled},
            {QStringLiteral("post_processing_effect"), postProcessingEffect},
            {QStringLiteral("progress_bar_size"), progressBarSize},
            {QStringLiteral("progress_bar_color"),
             snow_shot::storage::colorToRgbaString(progressBarColor)},
            {QStringLiteral("microphone"), microphoneEnabled},
            {QStringLiteral("system_audio"), systemAudioEnabled},
            {QStringLiteral("system_audio_gain_db"), systemAudioGainDb},
            {QStringLiteral("microphone_gain_db"), microphoneGainDb},
            {QStringLiteral("show_cursor"), showCursor},
            {QStringLiteral("follow_mouse"), followMouse},
            {QStringLiteral("show_keyboard"), showKeyboard},
            {QStringLiteral("record_number_keys"), recordNumberKeys},
            {QStringLiteral("record_letters_and_symbols"), recordLettersAndSymbols},
            {QStringLiteral("record_control_keys"), recordControlKeys},
            {QStringLiteral("preserve_keyboard_shortcuts"), preserveKeyboardShortcuts},
            {QStringLiteral("webcam"), webcamEnabled},
            {QStringLiteral("webcam_size"), webcamSize},
            {QStringLiteral("webcam_offset_left"), webcamOffset.x()},
            {QStringLiteral("webcam_offset_bottom"), webcamOffset.y()},
            {QStringLiteral("webcam_shape"), webcamShape},
            {QStringLiteral("webcam_orientation"), webcamOrientation},
            {QStringLiteral("record_mouse_clicks"), recordMouseClicks},
            {QStringLiteral("record_mouse_scrolling"), recordMouseScrolling},
            {QStringLiteral("mouse_highlight"), mouseHighlightEnabled},
            {QStringLiteral("start_delay_seconds"), startDelaySeconds},
            {QStringLiteral("keyboard_size"), keyboardSize},
            {QStringLiteral("mouse_trail_duration_ms"), mouseTrailDurationMs},
            {QStringLiteral("mouse_trail"), mouseTrailColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_click"), mouseClickColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_highlight_color"), mouseHighlightColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_highlight_radius"), mouseHighlightRadius},
            {QStringLiteral("keyboard_background"), keyboardBackgroundColor.name(QColor::HexArgb)},
            {QStringLiteral("keyboard_foreground"), keyboardForegroundColor.name(QColor::HexArgb)}};
    }

    void retireAudioPreview() {
        if (!audioPreview)
            return;
        auto* retiring = std::exchange(audioPreview, nullptr);
        audioPreviewSource = -1;
        snow_recording_audio_monitor_cancel(retiring);
        std::promise<void> completion;
        audioPreviewRetirement = completion.get_future().share();
        std::thread(snow_shot::runtime::trackRuntimeWork([retiring, completion = std::move(
                                                                        completion)]() mutable {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            snow_recording_audio_monitor_destroy(retiring);
            completion.set_value();
        })).detach();
    }

    void stopAudioMeter() {
        audioMeterTimer.stop();
        if (recordingSession && !sessionStatus.busy())
            static_cast<void>(snow_recording_session_set_audio_metering(recordingSession.get(), 0));
        retireAudioPreview();
    }

    void syncAudioMeter() {
        auto* palette = toolbarWindow ? toolbarWindow->palette() : nullptr;
        int visibleSource = -1;
        if (palette && !sessionStatus.busy() && !startScheduled && supportsAudio()) {
            for (bool microphone : {false, true}) {
                auto* popup = palette->recordingAudioGainPopover(microphone);
                if (popup && popup->popover()->isVisible() && popup->popover()->surfaceWidget() &&
                    popup->popover()->surfaceWidget()->isVisible())
                    visibleSource = microphone ? 1 : 0;
            }
        }
        if (visibleSource < 0) {
            stopAudioMeter();
            audioMeterSource = -1;
            return;
        }
        audioMeterSource = visibleSource;
        const bool enabled = visibleSource == 1 ? microphoneEnabled : systemAudioEnabled;
        if (audioPreview && (recordingSession || audioPreviewSource != visibleSource || !enabled))
            retireAudioPreview();
        if (recordingSession)
            static_cast<void>(snow_recording_session_set_audio_metering(
                recordingSession.get(), enabled ? (1u << visibleSource) : 0u));
        if (!enabled) {
            palette->recordingAudioGainPopover(visibleSource == 1)
                ->setLevel(0, false, RecordingAudioGainPopover::LevelStatus::AudioOff);
            audioMeterTimer.stop();
        } else {
            if (!audioMeterTimer.isActive()) {
                audioMeterTimer.start();
                pollAudioMeter();
            }
        }
    }

    void applyAudioGain(bool microphone, int gainDb) {
        setOption(microphone ? microphoneGainDb : systemAudioGainDb, gainDb);
        if (recordingSession)
            static_cast<void>(snow_recording_session_set_audio_gain(
                recordingSession.get(),
                microphone ? SNOW_RECORDING_AUDIO_MICROPHONE : SNOW_RECORDING_AUDIO_SYSTEM,
                gainDb));
        if (audioPreview && audioPreviewSource == (microphone ? 1 : 0))
            static_cast<void>(snow_recording_audio_monitor_set_gain(audioPreview, gainDb));
    }

    void refreshAudioGains() {
        if (!audioSettingsRefreshPending || sessionStatus.busy() || automationOwned ||
            automationNextStart)
            return;
        audioSettingsRefreshPending = false;
        const snow_shot::storage::RecordingSettings settings;
        if (microphoneGainDb != settings.microphoneGainDb())
            applyAudioGain(true, settings.microphoneGainDb());
        if (systemAudioGainDb != settings.systemAudioGainDb())
            applyAudioGain(false, settings.systemAudioGainDb());
        if (toolbarWindow) {
            toolbarWindow->palette()->setRecordingMicrophoneGainDb(microphoneGainDb);
            toolbarWindow->palette()->setRecordingSystemAudioGainDb(systemAudioGainDb);
        }
    }

    void changeAudioGain(bool microphone, int gainDb) {
        if (gainDb < -24 || gainDb > 24 || sessionStatus.busy())
            return;
        applyAudioGain(microphone, gainDb);
        if (!automationOwned) {
            const snow_shot::storage::RecordingSettings settings;
            if (microphone)
                settings.setMicrophoneGainDb(gainDb);
            else
                settings.setSystemAudioGainDb(gainDb);
        }
    }

    void pollAudioMeter() {
        if (audioMeterSource < 0 || !toolbarWindow || sessionStatus.busy())
            return;
        auto* control = toolbarWindow->palette()->recordingAudioGainPopover(audioMeterSource == 1);
        if (!control || !control->popover()->isVisible() || !control->popover()->surfaceWidget() ||
            !control->popover()->surfaceWidget()->isVisible()) {
            stopAudioMeter();
            return;
        }
        SnowRecordingAudioLevels levels{};
        bool available = false;
        if (recordingSession)
            available =
                snow_recording_session_take_audio_levels(recordingSession.get(), &levels) != 0;
        else {
            if (!audioPreview) {
                if (audioPreviewRetirement.valid() &&
                    audioPreviewRetirement.wait_for(std::chrono::milliseconds(0)) !=
                        std::future_status::ready) {
                    control->setLevel(0, false, RecordingAudioGainPopover::LevelStatus::Starting);
                    return;
                }
                const auto source = audioMeterSource == 1 ? SNOW_RECORDING_AUDIO_MICROPHONE
                                                          : SNOW_RECORDING_AUDIO_SYSTEM;
                const int gain = audioMeterSource == 1 ? microphoneGainDb : systemAudioGainDb;
                if (snow_recording_audio_monitor_create(source, gain, &audioPreview) !=
                    SNOW_RECORDING_RESULT_OK) {
                    control->setLevel(0, false,
                                      RecordingAudioGainPopover::LevelStatus::Unavailable);
                    audioMeterTimer.stop();
                    return;
                }
                audioPreviewSource = audioMeterSource;
                static_cast<void>(snow_recording_audio_monitor_set_metering(audioPreview, 1));
            }
            available = snow_recording_audio_monitor_take_levels(audioPreview, &levels) != 0;
        }
        const auto& level = audioMeterSource == 1 ? levels.microphone : levels.system_audio;
        const qint64 now = audioMeterClock.elapsed();
        const double elapsed = static_cast<double>(std::max<qint64>(0, now - lastAudioMeterTick));
        lastAudioMeterTick = now;
        const bool ready = available && level.status == SNOW_RECORDING_AUDIO_READY;
        if (!ready || level.age_ms > 200)
            displayedAudioPeak = 0;
        else
            displayedAudioPeak = std::max(static_cast<double>(level.peak),
                                          displayedAudioPeak * std::exp(-elapsed / 200.0));
        if (ready && level.clipped)
            audioClipDeadline = now + 1000;
        auto status = RecordingAudioGainPopover::LevelStatus::Live;
        if (!available || level.status == SNOW_RECORDING_AUDIO_UNAVAILABLE ||
            level.status == SNOW_RECORDING_AUDIO_STOPPED)
            status = RecordingAudioGainPopover::LevelStatus::Unavailable;
        else if (level.status == SNOW_RECORDING_AUDIO_PERMISSION_DENIED)
            status = RecordingAudioGainPopover::LevelStatus::PermissionRequired;
        else if (level.status == SNOW_RECORDING_AUDIO_STARTING ||
                 level.status == SNOW_RECORDING_AUDIO_RECONNECTING)
            status = RecordingAudioGainPopover::LevelStatus::Starting;
        else if (level.status == SNOW_RECORDING_AUDIO_DISABLED)
            status = RecordingAudioGainPopover::LevelStatus::AudioOff;
        control->setLevel(displayedAudioPeak, ready && now < audioClipDeadline, status);
    }

    bool guardToolbarSurface(QWidget* surface) {
        if (!toolbarPopupsExcluded)
            return true;
        if (!surface || !snow_shot::platform::setWindowExcludedFromCapture(surface, true)) {
            reportToolbarExclusionError();
            return false;
        }
        static_cast<void>(captureExclusion.exclude(surface));
#ifdef Q_OS_MACOS
        if (!recordingSession || sessionStatus.busy())
            return false;
        const auto ids = recordingExcludedWindowIds();
        const auto windowId = snow_shot::platform::captureWindowId(surface);
        if (!windowId) {
            reportToolbarExclusionError();
            return false;
        }
        const bool canShow = toolbarExclusions.canShow(*windowId, ids, [this](const auto& windows) {
            SnowCaptureExclusions exclusions{windows.constData(),
                                             static_cast<size_t>(windows.size()), nullptr, 0};
            uint64_t generation = 0;
            if (!snow_recording_session_request_exclusions(
                    recordingSession.get(), &exclusions, windows.constData(),
                    static_cast<uint32_t>(windows.size()), &generation)) {
                reportToolbarExclusionError();
                return uint64_t{0};
            }
            return generation;
        });
        if (toolbarExclusions.pending() && !exclusionPollTimer.isActive())
            exclusionPollTimer.start();
        return canShow;
#else
        return true;
#endif
    }

    void showRecordingWarning(const QString& key, const QString& content) {
        if (!areaWindow)
            return;
        adqt::widgets::AdMessage::Request request;
        request.key = key;
        request.content = content;
        adqt::widgets::AdMessageService::warning(std::move(request), areaWindow);
    }

    void reportToolbarExclusionError() {
        if (toolbarExclusionErrorReported || !areaWindow)
            return;
        toolbarExclusionErrorReported = true;
        showRecordingWarning(
            QStringLiteral("recording-toolbar-exclusion-error"),
            QCoreApplication::translate("ScreenRecordingController",
                                        "Unable to exclude toolbar controls from recording"));
    }

    void pollToolbarExclusions() {
#ifdef Q_OS_MACOS
        if (!recordingSession || sessionStatus.busy() || !toolbarExclusions.pending()) {
            exclusionPollTimer.stop();
            return;
        }
        SnowRecordingExclusionStatus status{};
        if (!snow_recording_session_exclusion_status(recordingSession.get(), &status))
            return;
        const auto completion = toolbarExclusions.complete(
            status.requested_generation, status.applied_generation, status.status);
        if (completion == snow_shot::presentation::RecordingPopupExclusions::Completion::Pending)
            return;
        exclusionPollTimer.stop();
        if (completion == snow_shot::presentation::RecordingPopupExclusions::Completion::Failed &&
            toolbarPopupsExcluded)
            reportToolbarExclusionError();
        // Refresh on failure too: a native identity may have changed while the
        // failed request was in flight. Unchanged failed snapshots stay blocked.
        if (toolbarSurfaceGuard)
            toolbarSurfaceGuard->refresh();
        if (toolbarWindow)
            toolbarWindow->refreshAutoHideControl();
#endif
    }

    bool recordingOptionsEditable() const {
        return sessionStatus.state() == ScreenshotToolPalette::RecordingState::Idle &&
               !sessionStatus.busy() && !startScheduled && !recordingSession;
    }

    void refreshWebcamSettings() {
        if (!webcamSettingsRefreshPending || automationOwned || automationNextStart ||
            !recordingOptionsEditable())
            return;
        webcamSettingsRefreshPending = false;
        if (areaWindow)
            areaWindow->cancelWebcamInteraction();
        const snow_shot::storage::RecordingSettings saved;
        const bool enabledChanged = webcamEnabled != saved.webcamEnabled();
        setOption(webcamEnabled, saved.webcamEnabled());
        setOption(webcamSize, saved.webcamSize());
        setOption(webcamOffset, QPoint(saved.webcamOffsetLeft(), saved.webcamOffsetBottom()));
        setOption(webcamShape, saved.webcamShape());
        setOption(webcamOrientation, saved.webcamOrientation());
        if (enabledChanged) {
            webcamFailed = false;
            if (webcamEnabled)
                snow_webcam_retry(webcam.get());
        }
    }

    void syncWebcam() {
        if (audioOnly() || !webcamEnabled || !uiSession) {
            if (webcam)
                snow_webcam_set_active(webcam.get(), 0);
            webcamTimer.stop();
            return;
        }
        if (!webcamTimer.isActive())
            webcamTimer.start();
        if (webcamFailed)
            return;
        // Preview needs a stable source even before the area is shown. Device capture
        // stays inactive until a visible preview or the recording worker needs it.
        if (!webcam) {
            webcam = std::shared_ptr<SnowWebcam>(
                snow_webcam_create(static_cast<uint32_t>(webcamSize), 30), snow_webcam_destroy);
            if (!webcam) {
                webcamFailed = true;
                notifyWebcamError(tr("The webcam could not be initialized"));
                return;
            }
        }
        char error[1024]{};
        if (snow_webcam_error(webcam.get(), error, sizeof(error)) != 0) {
            webcamFailed = true;
            notifyWebcamError(QString::fromUtf8(error));
            return;
        }
        // Once startup begins, the recording worker owns capture and pause/resume.
        if (!recordingOptionsEditable())
            return;
        const bool preview =
            !trimRequested && areaWindow && areaWindow->isVisible() &&
            !adqt::widgets::detail::blockingModalWindow(areaWindow->windowHandle());
        static_cast<void>(
            snow_webcam_configure(webcam.get(), static_cast<uint32_t>(webcamSize), 30));
        snow_webcam_set_active(webcam.get(), static_cast<uint8_t>(preview));
    }

    void notifyWebcamError(const QString& error) {
        if (areaWindow)
            areaWindow->setWebcamOverlay({});
        showRecordingWarning(QStringLiteral("screen-recording-webcam-error"),
                             tr("Webcam unavailable: %1").arg(error));
    }

#ifdef Q_OS_MACOS
    bool previewScreenAccessGranted() const {
        return !previewPermissionSnapshot ||
               previewPermissionSnapshot->granted(
                   snow_shot::presentation::AppPermission::ScreenRecording);
    }

    bool previewPermissionsGranted() const {
        using snow_shot::presentation::AppPermission;
        return !previewPermissionSnapshot ||
               (previewScreenAccessGranted() &&
                (!needsMicrophonePermission() ||
                 previewPermissionSnapshot->granted(AppPermission::Microphone)) &&
                (!needsInputMonitoringPermission() ||
                 previewPermissionSnapshot->granted(AppPermission::InputMonitoring)));
    }

    void invalidatePreviewDimensions() {
        ++dimensionsGeneration;
        dimensionsResolved = false;
        previewOutput = {};
    }

    void
    setPreviewPermissionSnapshot(const snow_shot::presentation::AppPermissionSnapshot& snapshot) {
        const bool previewAllowed = previewPermissionsGranted();
        const bool screenAllowed = previewScreenAccessGranted();
        previewPermissionSnapshot = snapshot;
        if (screenAllowed != previewScreenAccessGranted()) {
            // Native sizing also reads screen capture metadata. Ignore any result
            // obtained across an authorization change, including a failed lookup.
            invalidatePreviewDimensions();
        }
        if (uiSession && previewAllowed != previewPermissionsGranted()) {
            // An action's live permission check can publish a snapshot synchronously.
            // Reconcile preview after the action has finished its state transition.
            QMetaObject::invokeMethod(
                uiSession->connections.get(), [this] { syncPreview(); }, Qt::QueuedConnection);
        }
    }
#endif

    void syncPreview() {
        const bool idle = !trimRequested && recordingOptionsEditable();
        if (uiSession) {
            const bool recorded = trimRequested || sessionStatus.state() !=
                                                       ScreenshotToolPalette::RecordingState::Idle;
            uiSession->preview->setStatusPrompts(
                snow_shot::storage::RecordingSettings().showStatusPrompts(),
                trimRequested && areaWindow->audioOnly() ? QStringLiteral("m4a") : outputFormat,
                recorded ? sessionOutputSettings.inputs.microphone
                         : supportsAudio() && microphoneEnabled,
                recorded ? sessionOutputSettings.inputs.systemAudio
                         : supportsAudio() && systemAudioEnabled,
                idle || (areaWindow->audioOnly() && recorded));
            if (audioOnly()) {
                syncWebcam();
                uiSession->preview->setEligible(false);
                return;
            }
        }
#ifdef Q_OS_MACOS
        // Geometry changes and pending sizing results can both reach this path
        // during a drag. Defer preview work until the geometry settles.
        if (uiSession) {
            if (areaWindow->regionInteractionActive()) {
                uiSession->previewSyncDeferred = true;
                uiSession->preview->setEligible(false);
                return;
            }
            uiSession->previewSyncDeferred = false;
        }
#endif
        syncWebcam();
        if (uiSession == nullptr) {
            return;
        }
        if (!idle) {
            uiSession->preview->setEligible(false);
            return;
        }
        const auto output = outputSettings().profile;
#ifdef Q_OS_MACOS
        if (!previewPermissionsGranted()) {
            uiSession->preview->setEligible(false);
            return;
        }
        if (dimensionsRegion != captureRegion || dimensionsMaximum != output.video->maximumSize ||
            dimensionsFormat != output.format) {
            dimensionsRegion = captureRegion;
            dimensionsMaximum = output.video->maximumSize;
            dimensionsFormat = output.format;
            invalidatePreviewDimensions();
        }
        if (!dimensionsResolved) {
            uiSession->preview->setEligible(false);
            if (!dimensionsFuture.valid()) {
                const QRect region = captureRegion;
                const QSize maximum = output.video->maximumSize;
                const auto format = output.format;
                const auto generation = dimensionsGeneration;
                dimensionsFuture = std::async(
                    std::launch::async,
                    snow_shot::runtime::trackRuntimeWork([region, maximum, format, generation] {
                        snow_shot::platform::applyApplicationQoSToCurrentThread();
                        uint32_t width = 0, height = 0;
                        const bool ok =
                            snow_recording_region_output_dimensions(
                                region.x(), region.y(), static_cast<uint32_t>(region.width()),
                                static_cast<uint32_t>(region.height()),
                                static_cast<uint32_t>(maximum.width()),
                                static_cast<uint32_t>(maximum.height()),
                                static_cast<uint32_t>(format), &width, &height) != 0;
                        return std::make_pair(generation, ok ? QSize(static_cast<int>(width),
                                                                     static_cast<int>(height))
                                                             : QSize());
                    }));
                dimensionsPollTimer.start();
            }
            return;
        }
        if (previewOutput.isEmpty()) {
            uiSession->preview->setEligible(false);
            return;
        }
        const auto width = previewOutput.width();
        const auto height = previewOutput.height();
#else
        uint32_t width = 0;
        uint32_t height = 0;
        if (snow_recording_output_dimensions(
                static_cast<uint32_t>(captureRegion.width()),
                static_cast<uint32_t>(captureRegion.height()),
                static_cast<uint32_t>(output.video->maximumSize.width()),
                static_cast<uint32_t>(output.video->maximumSize.height()),
                static_cast<uint32_t>(output.format), &width, &height) == 0) {
            uiSession->preview->setEligible(false);
            return;
        }
#endif
        uiSession->preview->configure(
            captureRegion, QSize(static_cast<int>(width), static_cast<int>(height)),
            mouseTrailColor, mouseClickColor, showKeyboard, mouseTrailDurationMs,
            keyboardBackgroundColor, keyboardForegroundColor, keyboardSize,
            mouseHighlightEnabled && showCursor ? mouseHighlightColor : QColor(0, 0, 0, 0),
            recordMouseClicks, mouseHighlightRadius,
            !postProcessingEnabled ? SNOW_RECORDING_PLAYBACK_OVERLAY_NONE
            : postProcessingEffect == QStringLiteral("playback_time")
                ? SNOW_RECORDING_PLAYBACK_OVERLAY_PLAYBACK_TIME
                : SNOW_RECORDING_PLAYBACK_OVERLAY_PROGRESS_BAR,
            progressBarColor, progressBarSize,
            webcamEnabled && !webcamFailed ? webcam.get() : nullptr, webcamSize,
            webcamShape == QStringLiteral("circle") ? 1u : 0u, webcamOffset, recordMouseScrolling,
            static_cast<uint32_t>(webcamOrientation), recordNumberKeys, recordLettersAndSymbols,
            recordControlKeys, preserveKeyboardShortcuts);
        uiSession->preview->setEligible(true);
    }

    void syncUi() {
        if (followSettingsRefreshPending && !automationOwned && !automationNextStart &&
            recordingOptionsEditable()) {
            followSettingsRefreshPending = false;
            const snow_shot::storage::RecordingSettings settings;
            setOption(followMouse, settings.followMouse());
            setOption(followMouseSmoothMovement, settings.followMouseSmoothMovement());
            setOption(followMouseReduceJitter, settings.followMouseReduceJitter());
            setOption(followMouseOptimizeFullScreen, settings.followMouseOptimizeFullScreen());
        }
        refreshAudioGains();
        refreshWebcamSettings();
        if (uiSession != nullptr && sessionStatus.busy())
            uiSession->colorSampler->cancel();
        if (uiSession != nullptr && uiSession->settingsModal &&
            (sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle ||
             sessionStatus.busy()))
            uiSession->settingsModal->close();
        if (areaWindow && !trimRequested)
            areaWindow->setAudioOnly(audioOnly());
        syncAreaPresentation();
        syncPreview();
        if (areaWindow != nullptr) {
            areaWindow->setRecordingState(sessionStatus.state());
            areaWindow->setDrawingBlocked(sessionStatus.busy());
        }
        ScreenshotToolPalette* palette =
            toolbarWindow != nullptr ? toolbarWindow->palette() : nullptr;
        if (palette != nullptr) {
            palette->setRecordingSession(sessionStatus);
            palette->setRecordingDuration(durationMilliseconds);
            palette->setRecordingMicrophoneEnabled(microphoneEnabled);
            palette->setRecordingSystemAudioEnabled(systemAudioEnabled);
            palette->setRecordingMicrophoneGainDb(microphoneGainDb);
            palette->setRecordingSystemAudioGainDb(systemAudioGainDb);
            palette->setRecordingOutputFormat(outputFormat);
            palette->setRecordingPostProcessingEnabled(!audioOnly() && postProcessingEnabled);
            palette->setRecordingPostProcessingEffect(postProcessingEffect);
            palette->setRecordingProgressBarSize(progressBarSize);
            palette->setRecordingProgressBarColor(progressBarColor);
            palette->setRecordingMouseTrailColor(mouseTrailColor);
            palette->setRecordingMouseTrailDurationMs(mouseTrailDurationMs);
            palette->setRecordingKeyboardSize(keyboardSize);
            palette->setRecordingWebcamEnabled(webcamEnabled && !audioOnly());
            palette->setRecordingFollowMouseEnabled(followsMouse());
            palette->setRecordingFollowMouseOptions(
                followMouseSmoothMovement, followMouseReduceJitter, followMouseOptimizeFullScreen);
            palette->setRecordingWebcamSize(webcamSize);
            palette->setRecordingWebcamShape(webcamShape);
            palette->setRecordingKeyboardBackgroundColor(keyboardBackgroundColor);
            palette->setRecordingKeyboardForegroundColor(keyboardForegroundColor);
            palette->setRecordingMouseClickColor(mouseClickColor);
            palette->setRecordingMouseHighlightEnabled(mouseHighlightEnabled);
            palette->setRecordingRecordMouseClicks(recordMouseClicks);
            palette->setRecordingRecordMouseScrolling(recordMouseScrolling);
            palette->setRecordingMouseHighlightColor(mouseHighlightColor);
            palette->setRecordingMouseHighlightRadius(mouseHighlightRadius);
            palette->setRecordingStartDelaySeconds(startDelaySeconds);
            palette->setRecordingCursorVisible(showCursor);
            palette->setRecordingKeyboardVisible(showKeyboard);
            palette->setRecordingRecordNumberKeys(recordNumberKeys);
            palette->setRecordingRecordLettersAndSymbols(recordLettersAndSymbols);
            palette->setRecordingRecordControlKeys(recordControlKeys);
            palette->setRecordingPreserveKeyboardShortcuts(preserveKeyboardShortcuts);
        }
        syncAudioMeter();
    }

    void updateCaptureRegion() {
        if (followsMouse()) {
            // The backend keeps output fixed and handles source alignment itself.
            captureRegion = recordingRegion;
            return;
        }
#ifdef Q_OS_MACOS
        captureRegion = recordingRegion;
#else
        QScreen* screen = ScreenshotGeometryMapper::screenForPhysicalRect(recordingRegion);
        const QRect bounds =
            screen != nullptr ? ScreenshotGeometryMapper::physicalRectForScreen(*screen) : QRect();
        captureRegion = snow_shot::presentation::recording::screenRecordingCompatibleCaptureRegion(
            recordingRegion, bounds);
#endif
    }

    void showError(const QString& message) {
        if (!recordingSession)
            setCaptureActivity(false);
        report(QStringLiteral("recording.failed"), QtWarningMsg, message);
        automationError = message;
        automationRevision = snow_shot::presentation::nextAutomationRevision();
        if (automationOwned || automationCommand)
            return;
        showRecordingModal(message, adqt::widgets::AdModal::Preset::Error);
    }

    void showRecordingModal(const QString& message, adqt::widgets::AdModal::Preset preset) {
        using adqt::widgets::AdModal;
        auto* modal = snow_shot::presentation::createScreenRecordingModal(
            uiSession ? static_cast<QObject*>(uiSession) : &owner, areaWindow, preset);
        modal->setObjectName(preset == AdModal::Preset::Confirm
                                 ? QStringLiteral("screenRecordingAudioSourceModal")
                                 : QStringLiteral("screenRecordingErrorModal"));
        if (toolbarWindow) {
            toolbarWindow->setAutoHideBlocked(modal, true);
            QObject::connect(modal, &adqt::widgets::AdModal::finished, uiSession->connections.get(),
                             [this, modal] {
                                 if (toolbarWindow)
                                     toolbarWindow->setAutoHideBlocked(modal, false);
                             });
        }
        modal->setWindowTitle(tr("Screen recording"));
        modal->setText(message.isEmpty() ? tr("The recording operation failed") : message);
        modal->setStandardButtons(AdModal::StandardButton::Ok);
        QObject::connect(modal, &AdModal::finished, modal, &QObject::deleteLater);
        modal->open();
    }

    PermissionCheck permissionCheck;
    bool sessionEnding = false;
    QSet<QString> offeredRecoveryMarkers;
    QStringList recoveryMarkers;
    QPointer<QMessageBox> recoveryNotice;
    QJsonObject automationOptions;
    QString automationError;
    QString finalizedOutputPath;
    qint64 finalizedDurationMilliseconds = 0;
    bool automationOwned = false;
    RecordingRenderJob::FailurePolicy renderFailurePolicy =
        RecordingRenderJob::FailurePolicy::AwaitDecision;
    bool automationCommand = false;
    quint64 automationRevision = snow_shot::presentation::nextAutomationRevision();
    bool automationNextStart = false;
#ifdef Q_OS_MACOS
    std::optional<snow_shot::presentation::AppPermissionSnapshot> previewPermissionSnapshot;
    QTimer dimensionsPollTimer;
    std::future<std::pair<quint64, QSize>> dimensionsFuture;
    quint64 dimensionsGeneration = 0;
    QRect dimensionsRegion;
    QSize dimensionsMaximum;
    SnowRecordingOutputFormat dimensionsFormat = SNOW_RECORDING_OUTPUT_FORMAT_MP4;
    QSize previewOutput;
    bool dimensionsResolved = false;
#endif
    ScreenRecordingController& owner;
    ScreenRecordingController::EffectsSourceFactory effectsSourceFactory;
    RecordingUiSession* uiSession = nullptr;
    ScreenRecordingAreaWindow* areaWindow = nullptr;
    ScreenRecordingToolbarWindow* toolbarWindow = nullptr;
    RecordingSessionHandle recordingSession;
    QRect recordingRegion;
    QRect captureRegion;
    QTimer durationTimer;
    QTimer captureViewportTimer;
    SnowRecordingFollowSnapshot followSnapshot{};
    QPointer<QScreen> followScreen;
    std::optional<snow_shot::presentation::recording::ScreenRecordingFollowGuideMotion> followGuide;
    std::optional<std::chrono::steady_clock::time_point> followGuideTick;
    struct FollowGuideReturn {
        QRectF from;
        std::chrono::steady_clock::time_point started;
        QPointer<QScreen> screen;
    };
    std::optional<FollowGuideReturn> followGuideReturn;
#ifdef SNOW_SHOT_TEST_HOOKS
    std::function<std::chrono::steady_clock::time_point()> followClock;
    QString recoveryDirectoryForTests;
#endif
    bool areaCaptureExcluded = false;
    QTimer finalizationPollTimer;
    QTimer startPollTimer;
    QTimer countdownTimer;
    QElapsedTimer countdownElapsed;
    qint64 countdownTotalMilliseconds = 0;
    std::future<FinalizationResult> finalizationFuture;
    std::future<void> discardFuture;
    bool discardPendingStart = false;
    RecordingExportCoordinator exports;
    snow_shot::platform::FileManagerLauncher fileManager;
    QString latestExportId;
    std::optional<Submission> pendingSubmission;
    snow_shot::presentation::recording::RecordingPathLease pendingOutputLease;
    QPointer<RecordingTrimSession> trimSession;
    bool trimRequested = false;
    bool trimSaveWhenReady = false;
    QString retainedSourcePath;
    bool sessionDeferred = false;
    bool postProcessingEnabled = false;
    QString postProcessingEffect = QStringLiteral("progress_bar");
    int progressBarSize = 12;
    QColor progressBarColor{22, 119, 255};
    std::future<StartAttemptResult> startFuture;
    std::shared_ptr<RecordingAreaHistoryCommit> pendingAreaHistory;
    qsizetype areaHistoryIndex = -1;
    bool restoringAreaHistory = false;
    std::shared_ptr<snow_shot::presentation::recording::StartupRecovery> startupRecovery =
        std::make_shared<snow_shot::presentation::recording::StartupRecovery>();
    ScreenshotToolPalette::RecordingSessionStatus sessionStatus =
        ScreenshotToolPalette::RecordingSessionStatus::idle();
    qint64 durationMilliseconds = 0;
    QString pendingOutputPath;
    bool webcamEnabled = false;
    bool followMouse = false;
    bool followMouseSmoothMovement = true;
    bool followMouseReduceJitter = true;
    bool followMouseOptimizeFullScreen = true;
    bool followSettingsRefreshPending = false;
    int webcamSize = 150;
    QPoint webcamOffset{48, 48};
    QString webcamShape = QStringLiteral("square");
    int webcamOrientation = 0;
    bool webcamSettingsRefreshPending = false;
    std::shared_ptr<SnowWebcam> webcam;
    bool webcamFailed = false;
    QTimer webcamTimer;
    bool microphoneEnabled = false;
    bool systemAudioEnabled = true;
    int microphoneGainDb = 0;
    int systemAudioGainDb = 0;
    bool audioSettingsRefreshPending = false;
    bool audioSettingsRefreshQueued = false;
    QTimer audioMeterTimer;
    QElapsedTimer audioMeterClock;
    qint64 lastAudioMeterTick = 0;
    qint64 audioClipDeadline = 0;
    double displayedAudioPeak = 0;
    int audioMeterSource = -1;
    SnowRecordingAudioMonitor* audioPreview = nullptr;
    int audioPreviewSource = -1;
    std::shared_future<void> audioPreviewRetirement;
    QTimer exclusionPollTimer;
    bool toolbarPopupsExcluded = false;
    bool toolbarExclusionErrorReported = false;
    snow_shot::presentation::RecordingPopupExclusions toolbarExclusions;
    std::unique_ptr<adqt::widgets::AdPopupSurfaceGuard> toolbarSurfaceGuard;
    QString outputFormat = QStringLiteral("mp4");
    int startDelaySeconds = 0;
    int mouseTrailDurationMs = 500;
    int keyboardSize = 64;
    QColor keyboardBackgroundColor{0, 0, 0, 204};
    QColor keyboardForegroundColor{Qt::white};
    QColor mouseTrailColor{0, 0, 0, 0};
    QColor mouseClickColor{0, 0, 0, 0};
    bool mouseHighlightEnabled = false;
    bool recordMouseClicks = false;
    bool recordMouseScrolling = false;
    QColor mouseHighlightColor{255, 255, 0, 128};
    int mouseHighlightRadius = 41;
    bool showCursor = true;
    bool showKeyboard = false;
    bool recordNumberKeys = true;
    bool recordLettersAndSymbols = true;
    bool recordControlKeys = true;
    bool preserveKeyboardShortcuts = true;
    RecordingOutputSettings sessionOutputSettings;
    QString sessionCaptureBackendPreference = QStringLiteral("auto");
    void report(const QString& event, QtMsgType level = QtInfoMsg,
                const QString& message = {}) const {
        QJsonObject details{{QStringLiteral("operation"), operation},
                            {QStringLiteral("format"), sessionOutputSettings.profile.extension},
                            {QStringLiteral("deferred"), sessionDeferred},
                            {QStringLiteral("duration_ms"),
                             operationTimer.isValid() ? operationTimer.elapsed() : 0}};
        if (const auto& video = sessionOutputSettings.profile.video) {
            details.insert(QStringLiteral("backend_preference"), sessionCaptureBackendPreference);
#ifdef Q_OS_MACOS
            details.insert(QStringLiteral("backend"), QStringLiteral("screencapturekit"));
#else
            details.insert(QStringLiteral("backend"), QStringLiteral("auto"));
#endif
            details.insert(QStringLiteral("width"), recordingRegion.width());
            details.insert(QStringLiteral("height"), recordingRegion.height());
            details.insert(QStringLiteral("codec"), static_cast<int>(video->codec));
            details.insert(QStringLiteral("hardware"), video->useHardwareEncoder);
            details.insert(QStringLiteral("fps"), static_cast<int>(video->targetFps));
            details.insert(QStringLiteral("quality"), static_cast<int>(video->quality));
            details.insert(QStringLiteral("encoding_preset"), static_cast<int>(video->preset));
        }
        snow_shot::diagnostics::DiagnosticsService::instance().record(
            level, QStringLiteral("snow_shot.recording"), event, message, details);
    }
    QString operation;
    QElapsedTimer operationTimer;
    bool desktopCaptureActive = false;
    bool startScheduled = false;
    quint64 startGeneration = 0;
    snow_shot::presentation::WindowCaptureExclusion::Setter captureExclusionSetter{
#if defined(Q_OS_WIN) || defined(_WIN32) || defined(Q_OS_MACOS)
        snow_shot::platform::setWindowExcludedFromCapture
#endif
    };
    snow_shot::presentation::WindowCaptureExclusion areaCaptureExclusion{
        [this](QWidget* window, bool excluded) {
            return captureExclusionSetter && captureExclusionSetter(window, excluded);
        }};
    snow_shot::presentation::WindowCaptureExclusion captureExclusion{
        [this](QWidget* window, bool excluded) {
            return captureExclusionSetter && captureExclusionSetter(window, excluded);
        }};
};

#if defined(SNOW_SHOT_TEST_HOOKS) || defined(SNOW_SHOT_CONTROLLER_LIFETIME_TESTS)
void ScreenRecordingController::setFileManagerForTests(
    snow_shot::platform::FileManagerLauncher launcher) {
    m_impl->fileManager = std::move(launcher);
}
#endif

#ifdef SNOW_SHOT_CONTROLLER_LIFETIME_TESTS
void ScreenRecordingController::completeRecordingForTests(const QString& path) {
    auto& s = *m_impl;
    s.beginRecordingOperation();
    const auto request = s.submission(path, s.outputFormat, false, 0);
    s.latestExportId = request.id;
    s.exports.announce(request);
    s.exports.finish(request.id, RecordingExportTask::Outcome::Succeeded);
}
#endif

#ifdef SNOW_SHOT_TEST_HOOKS
void ScreenRecordingController::setCaptureExclusionSetterForTests(
    std::function<bool(QWidget*, bool)> setter) {
    m_impl->captureExclusionSetter = std::move(setter);
}

void ScreenRecordingController::setFollowClockForTests(
    std::function<std::chrono::steady_clock::time_point()> clock) {
    m_impl->followClock = std::move(clock);
}

void ScreenRecordingController::pollCaptureViewportForTests() {
    m_impl->pollCaptureViewport();
}

void ScreenRecordingController::setRecoveryDirectoryForTests(const QString& directory) {
    m_impl->recoveryDirectoryForTests = directory;
}

#endif

ScreenRecordingController::ScreenRecordingController(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {}

ScreenRecordingController::ScreenRecordingController(EffectsSourceFactory factory, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(factory))) {}

ScreenRecordingController::~ScreenRecordingController() {
    // Capture-activity observers can query the controller during final UI retirement.
    // Keep m_impl available until those notifications and worker transfers have completed.
    if (m_impl->sessionEnding) {
        // Process termination owns the remaining native/preview resources. Ordinary shutdown
        // cancellation could remove recoverable staging or join an unfinished native worker.
        static_cast<void>(m_impl.release());
    } else {
        m_impl->shutdown();
    }
}

void ScreenRecordingController::setPermissionCheck(PermissionCheck check) {
    m_impl->permissionCheck = std::move(check);
}

#ifdef Q_OS_MACOS
void ScreenRecordingController::setPreviewPermissionSnapshot(
    const snow_shot::presentation::AppPermissionSnapshot& snapshot) {
    m_impl->setPreviewPermissionSnapshot(snapshot);
}
#endif

void ScreenRecordingController::openAudioRecorder() {
    m_impl->open(audioRecorderPlacement());
}

void ScreenRecordingController::open(const QRect& recordingRegion) {
    m_impl->open(recordingRegion);
}

bool ScreenRecordingController::isOpen() const {
    return m_impl->isOpen();
}

bool ScreenRecordingController::isRecording() const {
    return m_impl->sessionStatus.state() != ScreenshotToolPalette::RecordingState::Idle;
}

bool ScreenRecordingController::blocksMemoryTrimming() const {
    const auto& state = *m_impl;
    return state.isOpen() || isRecording() || state.recordingSession || state.startFuture.valid() ||
           state.finalizationFuture.valid() || state.discardFuture.valid() ||
           state.exports.active() || state.trimSession || state.audioPreview ||
           (state.audioPreviewRetirement.valid() &&
            state.audioPreviewRetirement.wait_for(std::chrono::milliseconds(0)) !=
                std::future_status::ready);
}

bool ScreenRecordingController::hasPendingExports() const {
    return m_impl->exports.active();
}
void ScreenRecordingController::startRecording() {
    m_impl->invokeRecordingCommand(Impl::Command::Start);
}

void ScreenRecordingController::stopRecordingAndCopy() {
    m_impl->invokeRecordingCommand(Impl::Command::Copy);
}

void ScreenRecordingController::openRecordingFolder() {
    m_impl->invokeRecordingCommand(Impl::Command::OpenFolder);
}

void ScreenRecordingController::prepareForSessionEnd(int timeoutMs) {
    auto& s = *m_impl;
    if (s.sessionEnding)
        return;
    s.sessionEnding = true;
    const bool hasUnfinishedRecording = s.recordingSession || s.startFuture.valid() ||
                                        s.finalizationFuture.valid() || s.exports.active() ||
                                        s.trimSession;
    s.stopFollowTracking();
    s.durationTimer.stop();
    s.finalizationPollTimer.stop();
    s.startPollTimer.stop();
    s.countdownTimer.stop();
    s.clearCountdown();
    s.exclusionPollTimer.stop();
    s.audioMeterTimer.stop();
    s.webcamTimer.stop();
#ifdef Q_OS_MACOS
    s.dimensionsPollTimer.stop();
#endif
    s.startScheduled = false;
    if (s.uiSession) {
        // QObject's ordinary child destruction would join preview workers even though Impl is
        // retained. Retain its UI owners too, and prevent callbacks into the retiring controller.
        s.uiSession->setParent(nullptr);
        s.uiSession->connections.reset();
        s.uiSession->shortcuts.reset();
        s.uiSession->preview->prepareForSessionEnd();
    }
    auto background = s.exports.prepareForSessionEnd();
    if (!hasUnfinishedRecording)
        return;
    const QString directory = m_impl->recoveryMarkerDirectory();
    const QString marker =
        directory.isEmpty() ? QString()
                            : QDir(directory).filePath(QStringLiteral("recording-recovery.json"));
    QString sourcePath = s.retainedSourcePath;
    QString outputPath = s.pendingOutputPath;
    if (s.trimSession) {
        if (!s.trimSession->sourcePath().isEmpty())
            sourcePath = s.trimSession->sourcePath();
        if (!s.trimSession->outputPath().isEmpty())
            outputPath = s.trimSession->outputPath();
        s.trimSession->prepareForSessionEnd();
        s.trimSession = nullptr;
    }
    const bool foreground = s.recordingSession || s.startFuture.valid() ||
                            s.finalizationFuture.valid() || !sourcePath.isEmpty();
    if (auto current = background.find(s.operation); current != background.end()) {
        sourcePath = current->sourcePath;
        outputPath = current->outputPath;
        background.erase(current);
    } else if (!foreground) {
        outputPath.clear();
    }
    using namespace snow_shot::presentation::recording;
    // Publish known durable locations before waiting for native finalization. On a forced
    // deadline the worker retains every borrowed handle; the GUI never destroys its future.
    // Keep native owners in the terminal Impl until the worker starts. Allocating its task or
    // completion state can fail; unwinding a closure that already owns futures could join here.
    auto* terminal = &s;
    static_cast<void>(runBoundedPreservation(
        [terminal, background = std::move(background), directory, deferred = s.sessionDeferred,
         marker = QString(marker), sourcePath, outputPath, recovery = s.startupRecovery]() mutable {
            if (!directory.isEmpty()) {
                for (auto it = background.cbegin(); it != background.cend(); ++it) {
                    const auto path = QDir(directory).filePath(
                        QStringLiteral("recording-recovery-%1.json").arg(it.key()));
                    static_cast<void>(saveRecovery(path, refreshRecoveryStaging(it.value())));
                }
            }
            if (outputPath.isEmpty() && sourcePath.isEmpty() && !terminal->startFuture.valid() &&
                !terminal->recordingSession && !terminal->finalizationFuture.valid())
                return;
            // Keep a previous launch's unanswered recovery prompt intact.
            if (!marker.isEmpty() && QFileInfo::exists(marker)) {
                const auto previous = loadRecovery(marker);
                if (!previous ||
                    (previous->sourcePath != sourcePath || previous->outputPath != outputPath))
                    marker = QDir(directory).filePath(
                        QStringLiteral("recording-recovery-%1.json").arg(terminal->operation));
            }
            auto start = std::move(terminal->startFuture);
            auto finish = std::move(terminal->finalizationFuture);
            auto discard = std::move(terminal->discardFuture);
            auto session = std::move(terminal->recordingSession);
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            struct PreserveSessionOnFailure {
                RecordingSessionHandle& session;
                ~PreserveSessionOnFailure() {
                    static_cast<void>(session.release());
                }
            } preserveOnFailure{session};
            static_cast<void>(recovery->beginPreservation(marker, {sourcePath, outputPath, {}}));
            if (start.valid()) {
                auto started = start.get();
                if (!started.outputPath.isEmpty())
                    outputPath = started.outputPath;
                if (started.session && !session)
                    session = std::move(started.session);
                static_cast<void>(
                    recovery->beginPreservation(marker, {sourcePath, outputPath, {}}));
            }
            FinalizationResult result;
            if (finish.valid()) {
                result = finish.get();
            } else if (session) {
                static_cast<void>(snow_recording_session_request_stop(session.get()));
                result = FinalizationResult::finish(session.get(), deferred);
            }
            if (result.source && !result.source->path.isEmpty())
                sourcePath = result.source->path;
            static_cast<void>(recovery->beginPreservation(marker, {sourcePath, outputPath, {}}));
            if (discard.valid())
                discard.wait();
            if (result.ok)
                session.reset();
        },
        timeoutMs));
    // Session-end preservation may block the GUI event loop, so drain the
    // successful-start commit directly before application storage is flushed.
    if (s.pendingAreaHistory)
        s.pendingAreaHistory->commit();
}

void ScreenRecordingController::offerRecordingRecovery(const QStringList& markers) {
    QTimer::singleShot(0, this, [this, markers] {
        for (const auto& marker : markers)
            m_impl->offerRecovery(marker);
    });
}

QJsonObject ScreenRecordingController::automationState() const {
    const auto& s = *m_impl;
    auto options = s.automationOptions;
    const auto currentOptions = s.currentAutomationOptions();
    for (auto field = currentOptions.begin(); field != currentOptions.end(); ++field)
        options.insert(field.key(), field.value());
    const QStringList states{QStringLiteral("idle"), QStringLiteral("recording"),
                             QStringLiteral("paused")};
    const QStringList busy{QStringLiteral("none"), QStringLiteral("starting"),
                           QStringLiteral("stopping"), QStringLiteral("copying"),
                           QStringLiteral("counting_down")};
    QJsonObject result{
        {QStringLiteral("revision"), static_cast<qint64>(s.automationRevision)},
        {QStringLiteral("automated"), s.automationOwned},
        {QStringLiteral("options"), options},
        {QStringLiteral("canvas_revision"),
         s.areaWindow ? static_cast<qint64>(s.areaWindow->canvasRuntime().documentRevision()) : 0},
        {QStringLiteral("open"), s.isOpen()},
        {QStringLiteral("state"), s.trimSession
                                      ? s.trimSession->phase()
                                      : states.at(static_cast<int>(s.sessionStatus.state()))},
        {QStringLiteral("operation"), busy.at(static_cast<int>(s.sessionStatus.busyOperation()))},
        {QStringLiteral("busy"),
         s.sessionStatus.busy() || s.startScheduled || (s.trimSession && !s.trimSession->ready())},
        {QStringLiteral("duration_ms"), s.finalizedOutputPath.isEmpty()
                                            ? s.durationMilliseconds
                                            : s.finalizedDurationMilliseconds},
        {QStringLiteral("format"), s.outputFormat},
        {QStringLiteral("path"), s.finalizedOutputPath},
        {QStringLiteral("finalized"), !s.finalizedOutputPath.isEmpty()},
        {QStringLiteral("error"), s.automationError},
        {QStringLiteral("render_mode"), s.sessionDeferred && !s.audioOnly()
                                            ? QStringLiteral("post_recording")
                                            : QStringLiteral("realtime")},
        {QStringLiteral("source_path"), s.retainedSourcePath},
        {QStringLiteral("source_retained"), !s.retainedSourcePath.isEmpty()},
        {QStringLiteral("render_phase"), QStringLiteral("none")},
        {QStringLiteral("render_progress"), 0}};
    if (!s.audioOnly()) {
        result.insert(QStringLiteral("region"),
                      QJsonArray{s.recordingRegion.x(), s.recordingRegion.y(),
                                 s.recordingRegion.width(), s.recordingRegion.height()});
        const auto video = s.sessionOutputSettings.profile.video &&
                                   s.sessionOutputSettings.profile.extension == s.outputFormat
                               ? *s.sessionOutputSettings.profile.video
                               : *s.outputSettings().profile.video;
        result.insert(QStringLiteral("effective_frame_rate"), static_cast<int>(video.targetFps));
        result.insert(QStringLiteral("maximum_output_size"),
                      QJsonArray{video.maximumSize.width(), video.maximumSize.height()});
    }
    result.insert(QStringLiteral("recording_id"), s.operation);
    result.insert(QStringLiteral("task_id"), s.latestExportId);
    if (const auto* task = s.exports.state(s.latestExportId)) {
        result.insert(QStringLiteral("busy"), true);
        task->writeProgress(result);
    }
    return result;
}

bool ScreenRecordingController::startAutomation(const QRect& region, const QJsonObject& options,
                                                QString* error) {
    auto fail = [error](const char* code) {
        if (error)
            *error = QString::fromLatin1(code);
        return false;
    };
    auto& s = *m_impl;
    if (s.sessionEnding || (s.isOpen() && !s.canReplaceRecording()) || s.sessionStatus.busy() ||
        s.recordingSession || s.startScheduled)
        return fail("busy");
    const auto& contracts = snow_shot::app::mcp::recordingAutomationOptionContracts();
    for (auto it = options.begin(); it != options.end(); ++it) {
        const QJsonValue descriptor = contracts.value(it.key());
        if (!descriptor.isObject())
            return fail("invalid_parameters");
        const QJsonObject contract = descriptor.toObject();
        const QString format = contract.value(QStringLiteral("format")).toString();
        if (format == QStringLiteral("output-path")) {
            if (!it->isString() || !QFileInfo(it->toString()).isAbsolute() ||
                QFileInfo::exists(it->toString()) ||
                snow_shot::presentation::recording::recordingPathInUse(it->toString()) ||
                !QFileInfo(QFileInfo(it->toString()).absolutePath()).isDir())
                return fail("output_path_unavailable");
        }
        const QString type = contract.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("boolean")) {
            if (!it->isBool())
                return fail("invalid_parameters");
        } else if (type == QStringLiteral("string")) {
            if (!it->isString())
                return fail("invalid_parameters");
        } else if (type == QStringLiteral("integer")) {
            const double number = it->toDouble();
            if (!it->isDouble() || !std::isfinite(number) || std::floor(number) != number)
                return fail("invalid_parameters");
            const QJsonValue minimum = contract.value(QStringLiteral("minimum"));
            const QJsonValue maximum = contract.value(QStringLiteral("maximum"));
            if ((minimum.isDouble() && number < minimum.toDouble()) ||
                (maximum.isDouble() && number > maximum.toDouble()))
                return fail("invalid_parameters");
        } else {
            return fail("invalid_parameters");
        }
        const QJsonValue choices = contract.value(QStringLiteral("enum"));
        if (choices.isArray() && !choices.toArray().contains(it.value()))
            return fail("invalid_parameters");
        if (format == QStringLiteral("qt-color")) {
            const QColor parsed = it.key() == QStringLiteral("progress_bar_color")
                                      ? progressBarColorFromString(it->toString())
                                      : QColor(it->toString());
            if (!parsed.isValid())
                return fail("invalid_parameters");
        }
    }
    const snow_shot::storage::RecordingSettings settings;
    QString format = options.value(QStringLiteral("format")).toString(settings.outputFormat());
    if (format == snow_shot::presentation::chooseRecordingFormatAtExport)
        format = QStringLiteral("mp4");
    const bool microphone =
        options.value(QStringLiteral("microphone")).toBool(settings.microphoneEnabled());
    const bool systemAudio =
        options.value(QStringLiteral("system_audio")).toBool(settings.systemAudioEnabled());
    const auto sources = RecordingInputs::resolve(format, microphone, systemAudio);
    if (!sources.capturesScreen() && !sources.microphone && !sources.systemAudio)
        return fail("invalid_parameters");
    const QRect placement =
        region.isNull() && !sources.capturesScreen() ? audioRecorderPlacement() : region;
    if (!placement.isValid() || placement.width() > 32768 || placement.height() > 32768)
        return fail("invalid_region");
    s.outputFormat = format;
    s.postProcessingEnabled =
        options.value(QStringLiteral("post_processing")).toBool(settings.postProcessingEnabled());
    s.postProcessingEffect = options.value(QStringLiteral("post_processing_effect"))
                                 .toString(settings.postProcessingEffect());
    s.microphoneEnabled = microphone;
    s.systemAudioEnabled = systemAudio;
    s.systemAudioGainDb =
        options.value(QStringLiteral("system_audio_gain_db")).toInt(settings.systemAudioGainDb());
    s.microphoneGainDb =
        options.value(QStringLiteral("microphone_gain_db")).toInt(settings.microphoneGainDb());
    s.startDelaySeconds =
        options.value(QStringLiteral("start_delay_seconds")).toInt(settings.startDelaySeconds());
    s.showCursor = options.value(QStringLiteral("show_cursor")).toBool(settings.showCursor());
    s.followMouse = options.value(QStringLiteral("follow_mouse")).toBool(settings.followMouse());
    s.followMouseSmoothMovement = settings.followMouseSmoothMovement();
    s.followMouseReduceJitter = settings.followMouseReduceJitter();
    s.followMouseOptimizeFullScreen = settings.followMouseOptimizeFullScreen();
    s.showKeyboard = options.value(QStringLiteral("show_keyboard")).toBool(settings.showKeyboard());
    s.recordNumberKeys =
        options.value(QStringLiteral("record_number_keys")).toBool(settings.recordNumberKeys());
    s.recordLettersAndSymbols = options.value(QStringLiteral("record_letters_and_symbols"))
                                    .toBool(settings.recordLettersAndSymbols());
    s.recordControlKeys =
        options.value(QStringLiteral("record_control_keys")).toBool(settings.recordControlKeys());
    s.preserveKeyboardShortcuts = options.value(QStringLiteral("preserve_keyboard_shortcuts"))
                                      .toBool(settings.preserveKeyboardShortcuts());
    s.webcamEnabled = options.value(QStringLiteral("webcam")).toBool(settings.webcamEnabled());
    s.webcamSize = options.value(QStringLiteral("webcam_size")).toInt(settings.webcamSize());
    s.webcamOffset = QPoint(settings.webcamOffsetLeft(), settings.webcamOffsetBottom());
    s.webcamShape = options.value(QStringLiteral("webcam_shape")).toString(settings.webcamShape());
    s.webcamOrientation = settings.webcamOrientation();
    s.recordMouseClicks =
        options.value(QStringLiteral("record_mouse_clicks")).toBool(settings.recordMouseClicks());
    s.recordMouseScrolling = options.value(QStringLiteral("record_mouse_scrolling"))
                                 .toBool(settings.recordMouseScrolling());
    s.mouseHighlightEnabled =
        options.value(QStringLiteral("mouse_highlight")).toBool(settings.mouseHighlightEnabled());
    s.mouseTrailDurationMs = options.value(QStringLiteral("mouse_trail_duration_ms"))
                                 .toInt(settings.mouseTrailDurationMs());
    s.keyboardSize = options.value(QStringLiteral("keyboard_size")).toInt(settings.keyboardSize());
    const auto color = [&options](const char* key, QColor fallback) {
        return options.contains(QLatin1String(key))
                   ? QColor(options.value(QLatin1String(key)).toString())
                   : fallback;
    };
    s.progressBarSize =
        options.value(QStringLiteral("progress_bar_size")).toInt(settings.progressBarSize());
    s.progressBarColor = options.contains(QStringLiteral("progress_bar_color"))
                             ? progressBarColorFromString(
                                   options.value(QStringLiteral("progress_bar_color")).toString())
                             : settings.progressBarColor();
    s.mouseTrailColor = color("mouse_trail", settings.mouseTrailColor());
    s.mouseClickColor = color("mouse_click", settings.mouseClickColor());
    s.mouseHighlightColor = color("mouse_highlight_color", settings.mouseHighlightColor());
    s.mouseHighlightRadius = options.value(QStringLiteral("mouse_highlight_radius"))
                                 .toInt(settings.mouseHighlightRadius());
    s.keyboardBackgroundColor = color("keyboard_background", settings.keyboardBackgroundColor());
    s.keyboardForegroundColor = color("keyboard_foreground", settings.keyboardForegroundColor());
    if (!s.allowRecording(s.inputs(), false))
        return fail("permission_required");
    // A new automation capture can reuse the same region and window as an earlier recording.
    if (s.areaWindow && !s.areaWindow->canvasRuntime().clearDocumentPreservingViewports())
        return fail("capture_unavailable");
    s.automationOwned = true;
    s.automationNextStart = true;
    s.automationOptions = options;
    s.open(placement);
    const auto result = s.start();
    if (result == Impl::StartResult::Accepted)
        return true;

    // The new automation attempt has replaced the selection. Retire it without
    // letting an earlier export become the current recording again.
    s.clearRecordingOperation();
    s.destroyUi();
    s.automationNextStart = false;
    s.restoreManualRecordingSettings();
    return fail(result == Impl::StartResult::PermissionDenied ? "permission_required"
                                                              : "capture_unavailable");
}

bool ScreenRecordingController::controlAutomation(const QString& action, const QJsonObject& payload,
                                                  QString* error) {
    auto& s = *m_impl;
    const QScopedValueRollback<bool> automationCommand(s.automationCommand, true);
    auto fail = [error](const char* code) {
        if (error)
            *error = QString::fromLatin1(code);
        return false;
    };
    if (s.sessionEnding)
        return fail("busy");
    const auto exportAction = RecordingExportState::parseAction(action);
    if (exportAction != RecordingExportState::Action::None) {
        const auto ids = s.exports.eligible(s.operation, exportAction);
        if (ids.size() > 1)
            return fail("task_id_required");
        return (ids.size() == 1 && s.exports.control(ids.front(), exportAction)) ||
               fail("invalid_state");
    }
    if (action == QStringLiteral("close"))
        return s.invokeRecordingCommand(Impl::Command::Close);
    if (action == QStringLiteral("cancel")) {
        s.finishAndClose();
        return true;
    }
    if (s.trimRequested) {
        if (action == QStringLiteral("copy") && s.invokeRecordingCommand(Impl::Command::Copy))
            return true;
        return fail("invalid_state");
    }
    if (action == QStringLiteral("copy") && !s.finalizedOutputPath.isEmpty()) {
        copyFileToClipboard(s.finalizedOutputPath);
        return true;
    }
    if (s.sessionStatus.busy() || s.startScheduled)
        return fail("busy");
    using Command = Impl::Command;
    static constexpr std::pair<QLatin1StringView, Command> transports[]{
        {QLatin1StringView("pause"), Command::Pause},
        {QLatin1StringView("resume"), Command::Resume},
        {QLatin1StringView("stop"), Command::Stop},
        {QLatin1StringView("copy"), Command::Copy}};
    for (const auto& [id, command] : transports) {
        if (action == id) {
            if (!s.recordingSession)
                return fail("invalid_state");
            s.automationError.clear();
            if (!s.invokeRecordingCommand(command))
                return fail("invalid_state");
            return s.automationError.isEmpty() || fail("recording_failed");
        }
    }
    if (s.areaWindow &&
        (action == QStringLiteral("annotations") || action == QStringLiteral("undo") ||
         action == QStringLiteral("redo") || action == QStringLiteral("reset"))) {
        if (s.followsMouse() || s.audioOnly())
            return fail("action_unavailable");
        s.automationError.clear();
        auto& runtime = s.areaWindow->canvasRuntime();
        bool ok = false;
        if (action == QStringLiteral("annotations")) {
            const auto result =
                QJsonDocument::fromJson(runtime.applyAnnotationTransaction(
                                            QJsonDocument(payload).toJson(QJsonDocument::Compact)))
                    .object();
            ok = !result.isEmpty();
        } else if (action == QStringLiteral("undo"))
            ok = runtime.undo();
        else if (action == QStringLiteral("redo"))
            ok = runtime.redo();
        else
            ok = s.areaWindow->canvas()->deleteAllElements();
        if (!ok)
            return fail("action_unavailable");
        s.areaWindow->canvas()->update();
        s.automationRevision = snow_shot::presentation::nextAutomationRevision();
    } else
        return fail("invalid_parameters");
    return s.automationError.isEmpty() || fail("recording_failed");
}

bool ScreenRecordingController::controlExportTask(const QString& taskId, const QString& action) {
    return !m_impl->sessionEnding &&
           m_impl->exports.control(taskId, RecordingExportState::parseAction(action));
}

void ScreenRecordingController::detachAutomation(const QString& recordingId) {
    if (m_impl->sessionEnding)
        return;
    const auto id = recordingId.isEmpty() ? m_impl->operation : recordingId;
    m_impl->exports.keepSources(id);
    if (m_impl->automationOwned && m_impl->operation == id) {
        const QScopedValueRollback<bool> automationCommand(m_impl->automationCommand, true);
        m_impl->close();
    }
}
