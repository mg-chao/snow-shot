#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "recordingtrimsession.h"
#include "recordingexportprofile.h"
#include "recordingtrimtoolbar.h"
#include "snow_shot/presentation/screenrecordingfolder.h"
#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/screenrecordingtoolbarwindow.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QUuid>
#include <algorithm>
#include <climits>
#include <thread>
#include <utility>

namespace {
QString trimText(const char* text) {
    return QCoreApplication::translate("RecordingTrimSession", text);
}
QString nativeError() {
    return QString::fromUtf8(snow_recording_last_error_message());
}
template <class Read> QString nativeText(Read read) {
    const size_t size = read(nullptr, 0);
    if (size == 0 || size > 1024 * 1024)
        return {};
    QByteArray data(static_cast<qsizetype>(size), '\0');
    read(data.data(), size);
    return QString::fromUtf8(data.constData());
}
QString exportBaseName(const snow_shot::storage::ScreenshotExportContext& context) {
    return snow_shot::storage::expandScreenshotExportVariables(
        snow_shot::storage::RecordingSettings().videoFilenameFormat(), QDateTime::currentDateTime(),
        context);
}
} // namespace

RecordingTrimSession::RecordingTrimSession(ScreenRecordingAreaWindow* area,
                                           ScreenRecordingToolbarWindow* toolbar, QObject* parent,
                                           bool chooseAtExport)
    : QObject(parent), m_area(area), m_toolbar(toolbar), m_chooseAtExport(chooseAtExport) {
    m_panel = new RecordingTrimToolbar(nullptr, area);
    if (m_chooseAtExport) {
        m_format = snow_shot::storage::RecordingSettings().lastTrimExportFormat();
        m_panel->setExportFormat(m_format, true);
    }
    m_toolbar->palette()->setRecordingTrimPanel(m_panel, true);
    m_panel->commitControlScale(adqt::widgets::controlScaleContextFor(m_toolbar->palette()));
    m_panel->replayRequested = [this] { seek(static_cast<int>(m_first), true); };
    m_panel->playbackToggleRequested = [this] { togglePlayback(); };
    m_panel->seekRequested = [this](int frame) { seek(frame, false); };
    m_panel->rangeChanged = [this](int first, int end, int preview) {
        m_first = static_cast<quint64>(first);
        m_end = static_cast<quint64>(end);
        seek(preview, false);
    };
    m_panel->speedChanged = [this](quint32 percent) { setSpeed(percent); };
    m_panel->formatChanged = [this](const QString& format) {
        if (!ready() || m_detached || !m_chooseAtExport)
            return;
        if (!setPreviewPresentation(format, m_volumePercent)) {
            m_panel->setExportFormat(m_format, true);
            return;
        }
        m_format = format;
        snow_shot::storage::RecordingSettings().setLastTrimExportFormat(format);
        updatePresentation();
    };
    m_panel->volumePreviewChanged = [this](std::optional<quint32> percent) {
        if (!m_clip || m_detached || (percent && !ready()))
            return false;
        return setPreviewPresentation(m_format, percent.value_or(m_volumePercent));
    };
    m_panel->volumeChanged = [this](quint32 percent) {
        if (!ready() || m_detached)
            return;
        if (setPreviewPresentation(m_format, percent))
            m_volumePercent = percent;
        else
            m_panel->setVolumePercent(m_volumePercent);
    };
    m_timer.setInterval(16);
    connect(&m_timer, &QTimer::timeout, this, [this] { poll(); });
}

RecordingTrimSession::~RecordingTrimSession() {
    if (m_saveDialog) {
        disconnect(m_saveDialog, nullptr, this, nullptr);
        m_saveDialog->reject();
    }
    if (!m_clip && !m_openFuture.valid())
        return;
    std::thread(snow_shot::runtime::trackRuntimeWork([open = std::move(m_openFuture), clip = m_clip,
                                                      source = std::move(m_sourceLease)]() mutable {
        snow_shot::platform::applyApplicationQoSToCurrentThread();
        if (open.valid())
            clip = open.get().clip;
        if (clip)
            snow_recording_clip_destroy(clip);
    })).detach();
}

void RecordingTrimSession::open(
    const QString& sourcePath, const QString& outputPath,
    const snow_shot::presentation::recording::RecordingExportProfile& profile,
    const snow_shot::presentation::recording::RecordingPlaybackSettings& playback,
    std::shared_ptr<SnowRecordingCapture> published, bool saveWhenReady,
    snow_shot::storage::ScreenshotExportContext exportContext) {
    if (!m_chooseAtExport)
        m_format = QFileInfo(outputPath).suffix().toLower();
    m_panel->setExportFormat(m_format, m_chooseAtExport);
    m_area->setAudioOnly(m_format == u"m4a");
    m_area->setTrimming(true);
    m_mediaActivity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
    m_sourcePath = sourcePath;
    m_sourceLease = snow_shot::presentation::recording::reserveRecordingPath(sourcePath, true);
    if (!m_sourceLease) {
        if (reportError)
            reportError(trimText(QT_TRANSLATE_NOOP("RecordingTrimSession",
                                                   "This file is in use by another export")));
        return;
    }
    m_outputPath = outputPath;
    m_exportContext = std::move(exportContext);
    m_saveWhenReady = saveWhenReady;
    m_playback = playback;
    m_options = profile.captureOptions(playback.enabled());
    m_exportOptions = profile.exportOptions();
    // With a direct recording, retain its exact timing, including animation delays.
    if (!playback.enabled())
        m_exportOptions.target = {};
    m_operation = QUuid::createUuid().toString(QUuid::Id128);
    report(QStringLiteral("recording.trim_open_started"));
    m_openFuture = std::async(
        std::launch::async,
        snow_shot::runtime::trackRuntimeWork([sourcePath, options = m_options,
                                              published = std::move(published)] {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            OpenResult result;
            result.clip = published
                              ? snow_recording_capture_open_clip(published.get(), &options)
                              : snow_recording_clip_open(sourcePath.toUtf8().constData(), &options);
            if (!result.clip)
                result.error = nativeError();
            return result;
        }));
    m_timer.start();
}

bool RecordingTrimSession::ready() const {
    return m_clip && !m_busy;
}
QString RecordingTrimSession::phase() const {
    switch (m_phase) {
    case Phase::Preparing:
        return QStringLiteral("preparing");
    case Phase::Trimming:
        return QStringLiteral("trimming");
    }
    Q_UNREACHABLE();
}
void RecordingTrimSession::setBusy(bool busy) {
    m_busy = busy;
    if (m_toolbar && m_panel)
        m_toolbar->palette()->setRecordingTrimPanel(m_panel, busy);
}
void RecordingTrimSession::seek(int frame, bool play) {
    if (!ready() || m_detached || m_previewFailed)
        return;
    const auto revision =
        snow_recording_clip_seek(m_clip, static_cast<quint64>(frame), m_end, play ? 1 : 0);
    if (!revision)
        return;
    m_revision = revision;
    m_position = snow_recording_clip_boundary(m_clip, static_cast<quint64>(frame));
    m_playing = play;
    m_panel->setPlaying(m_playing);
    m_timer.setInterval(16);
}
void RecordingTrimSession::togglePlayback() {
    if (!ready() || m_detached || m_previewFailed)
        return;
    quint64 frame = m_first;
    if (m_playing || m_position < snow_recording_clip_boundary(m_clip, m_end)) {
        // Find the frame containing the displayed position, including variable-duration frames.
        quint64 low = m_first, high = m_end;
        while (low + 1 < high) {
            const quint64 middle = low + (high - low) / 2;
            if (snow_recording_clip_boundary(m_clip, middle) <= m_position)
                low = middle;
            else
                high = middle;
        }
        frame = low;
    }
    seek(static_cast<int>(frame), !m_playing);
}
void RecordingTrimSession::setSpeed(quint32 percent) {
    if (!ready() || m_detached || percent == m_speedPercent)
        return;
    const auto revision = snow_recording_clip_set_speed(m_clip, percent);
    if (!revision) {
        if (m_panel)
            m_panel->setSpeedPercent(m_speedPercent);
        if (reportError)
            reportError(trimText(QT_TRANSLATE_NOOP("RecordingTrimSession",
                                                   "Unable to preview recording: %1"))
                            .arg(nativeError()));
        return;
    }
    m_speedPercent = percent;
    m_revision = revision;
    m_timer.setInterval(16);
}

void RecordingTrimSession::poll() {
    if (m_openFuture.valid() &&
        m_openFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        const auto result = m_openFuture.get();
        m_clip = result.clip;
        if (m_detached) {
            releaseMedia();
            return;
        }
        if (!m_clip || !snow_recording_clip_info(m_clip, &m_info) || m_info.frame_count > INT_MAX) {
            m_timer.stop();
            report(QStringLiteral("recording.trim_open_failed"),
                   result.error.isEmpty() ? QStringLiteral("Invalid clip metadata or frame count")
                                          : result.error,
                   QtWarningMsg);
            if (reportError)
                reportError(trimText(QT_TRANSLATE_NOOP("RecordingTrimSession",
                                                       "Unable to preview recording: %1"))
                                .arg(result.error));
            return;
        }
        if (m_info.width == 0 && m_info.height == 0)
            m_format = QStringLiteral("m4a");
        setPreviewPresentation(m_format, m_volumePercent);
        updatePresentation();
        m_end = m_info.frame_count;
        m_panel->setTimeline(static_cast<int>(m_end), m_info.duration_us, [this](int frame) {
            return snow_recording_clip_boundary(m_clip, static_cast<quint64>(frame));
        });
        m_phase = Phase::Trimming;
        report(QStringLiteral("recording.trim_ready"));
        setBusy(false);
        if (m_saveWhenReady) {
            exportClip(true);
            return;
        }
        seek(0, true);
    }
    if (!m_clip || m_detached || m_previewFailed)
        return;
    SnowRecordingClipPreview preview{};
    auto* lease = snow_recording_clip_acquire(m_clip, &preview);
    const size_t expectedBytes =
        m_area->audioOnly() ? 0 : static_cast<size_t>(m_info.width) * m_info.height * 4;
    if (lease && preview.revision >= m_revision && preview.byte_count == expectedBytes) {
        if (preview.byte_count) {
            const QImage frame(
                preview.rgba, static_cast<int>(m_info.width), static_cast<int>(m_info.height),
                static_cast<qsizetype>(m_info.width) * 4, QImage::Format_RGBA8888,
                [](void* value) {
                    snow_recording_clip_frame_destroy(static_cast<SnowRecordingClipFrame*>(value));
                },
                lease);
            m_area->setPreviewFrame(frame);
        } else {
            snow_recording_clip_frame_destroy(lease);
        }
        m_position = preview.position_us;
        m_playing = preview.playing != 0;
        m_panel->setPosition(preview.position_us);
        m_panel->setPlaying(m_playing);
        m_timer.setInterval(preview.playing ? 16 : 100);
    } else if (lease)
        snow_recording_clip_frame_destroy(lease);
    const QString error = nativeText([this](char* data, size_t capacity) {
        return snow_recording_clip_error(m_clip, data, capacity);
    });
    if (!error.isEmpty()) {
        m_previewFailed = true;
        report(QStringLiteral("recording.trim_preview_failed"), error, QtWarningMsg);
        m_playing = false;
        m_panel->setPlaying(false);
        m_panel->setPlaybackAvailable(false);
        if (reportError)
            reportError(trimText(QT_TRANSLATE_NOOP("RecordingTrimSession",
                                                   "Unable to preview recording: %1"))
                            .arg(error));
    }
}

void RecordingTrimSession::exportClip(bool save) {
    if (!ready() || m_detached || m_saveDialog)
        return;
    seek(static_cast<int>(m_first), false);
    auto edits = selection();
    auto options = m_exportOptions;
    if (m_chooseAtExport) {
        const QSize sourceSize(static_cast<int>(m_info.width), static_cast<int>(m_info.height));
        options = snow_shot::presentation::recording::RecordingExportProfile::resolve(m_format,
                                                                                      sourceSize)
                      .exportOptions();
    }
    m_playback.applyTo(options);
    options.speed_percent = edits.speedPercent;
    options.volume_percent = edits.volumePercent;
    edits.plan.reset(snow_recording_clip_prepare_export(m_clip, edits.first, edits.end, &options),
                     snow_recording_clip_export_plan_destroy);
    if (!edits.plan) {
        if (reportError)
            reportError(nativeError());
        return;
    }
    if (save)
        chooseSavePath(edits);
    else
        beginExport(ExportKind::Copy, edits);
}

RecordingTrimSession::Selection RecordingTrimSession::selection() const {
    const bool animated = snow_shot::presentation::recordingMedia(m_format) ==
                          snow_shot::presentation::RecordingMedia::Animation;
    return {m_first, m_end, m_speedPercent, animated ? 100u : m_volumePercent, m_format, {}};
}

bool RecordingTrimSession::setPreviewPresentation(const QString& format, quint32 volumePercent) {
    using snow_shot::presentation::RecordingMedia;
    const auto media = snow_shot::presentation::recordingMedia(format);
    const auto nativeFormat = media == RecordingMedia::AudioOnly ? SNOW_RECORDING_OUTPUT_FORMAT_M4A
                              : media == RecordingMedia::Animation
                                  ? SNOW_RECORDING_OUTPUT_FORMAT_GIF
                                  : SNOW_RECORDING_OUTPUT_FORMAT_MP4;
    const auto revision = snow_recording_clip_set_presentation(m_clip, nativeFormat, volumePercent);
    if (!revision) {
        if (reportError)
            reportError(trimText(QT_TRANSLATE_NOOP("RecordingTrimSession",
                                                   "Unable to preview recording: %1"))
                            .arg(nativeError()));
        return false;
    }
    m_revision = revision;
    m_timer.setInterval(16);
    return true;
}

void RecordingTrimSession::updatePresentation() {
    m_area->setAudioOnly(m_format == u"m4a");
    m_panel->setExportFormat(m_format, m_chooseAtExport);
    if (presentationChanged)
        presentationChanged();
}

void RecordingTrimSession::chooseSavePath(const Selection& selection, bool conflict) {
    const QString suffix = selection.suffix;
    const QString filter = QStringLiteral("%1 (*.%2)").arg(suffix.toUpper(), suffix);
    auto* dialog = new QFileDialog(
        m_area,
        trimText(conflict ? QT_TRANSLATE_NOOP("RecordingTrimSession",
                                              "This file is in use by another export")
                          : QT_TRANSLATE_NOOP("RecordingTrimSession", "Save to file")),
        snow_shot::presentation::recording::screenRecordingOutputPath(
            {QFileInfo(m_outputPath).absolutePath()}, exportBaseName(m_exportContext), suffix),
        filter);
    m_saveDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
#ifdef Q_OS_MACOS
    // Cocoa presents a window-modal sheet on show(), but defers application-modal panels to exec().
    dialog->setWindowModality(Qt::WindowModal);
#else
    dialog->setWindowModality(Qt::ApplicationModal);
#endif
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setDefaultSuffix(suffix);
    connect(dialog, &QDialog::finished, this, [this, dialog, selection](int result) {
        if (m_saveDialog != dialog)
            return;
        m_saveDialog.clear();
        if (!m_detached && result == QDialog::Accepted)
            beginExport(ExportKind::Save, selection, dialog->selectedFiles().value(0));
    });
    dialog->show();
}

void RecordingTrimSession::beginExport(ExportKind kind, const Selection& selection,
                                       QString destination) {
    if (kind == ExportKind::Save) {
        if (destination.isEmpty())
            return;
        const QFileInfo target(destination);
        const QFileInfo source(m_sourcePath);
        const QString canonicalDestination = target.canonicalFilePath();
        if (target.absoluteFilePath() == source.absoluteFilePath() ||
            (!canonicalDestination.isEmpty() &&
             canonicalDestination == source.canonicalFilePath())) {
            if (reportError)
                reportError(trimText(QT_TRANSLATE_NOOP(
                    "RecordingTrimSession",
                    "Choose a different file to preserve the original recording")));
            return;
        }
    }
    const bool copy = kind == ExportKind::Copy;
    auto fields = diagnosticFields(selection);
    fields.insert(QStringLiteral("action"), copy ? QStringLiteral("copy") : QStringLiteral("save"));
    fields.insert(QStringLiteral("export_attempt"), ++m_exportAttempt);
    const auto firstUs = snow_recording_clip_boundary(m_clip, selection.first);
    const auto endUs = snow_recording_clip_boundary(m_clip, selection.end);
    fields.insert(QStringLiteral("start_us"), static_cast<qint64>(firstUs));
    fields.insert(QStringLiteral("end_us"), static_cast<qint64>(endUs));
    auto job = std::make_unique<RecordingClipExportJob>(
        selection, m_cache, m_sourceLease, copy, std::move(fields),
        !showRenderWindow || showRenderWindow(), m_area->screen(), m_area->frameGeometry());
    if (!job->prepare(destination, [&] {
            return snow_shot::presentation::recording::reserveRecordingOutputPath(
                {QFileInfo(m_outputPath).absolutePath()}, exportBaseName(m_exportContext),
                selection.suffix);
        })) {
        if (!copy && !m_detached)
            chooseSavePath(selection, true);
        else if (reportError)
            reportError(trimText(
                QT_TRANSLATE_NOOP("RecordingTrimSession", "Unable to create an export file")));
        return;
    }
    if (submitted) {
        const auto handoff = submitted;
        handoff(job.release(), copy, selection.suffix,
                static_cast<qint64>((endUs - firstUs) / (10 * selection.speedPercent)));
    }
}
void RecordingTrimSession::detach() {
    m_detached = true;
    if (m_saveDialog)
        m_saveDialog->reject();
    if (m_panel)
        m_panel->setPlaybackAvailable(false);
    if (m_toolbar)
        m_toolbar->palette()->setRecordingTrimPanel(nullptr, false);
    if (m_panel)
        m_panel->deleteLater();
    m_area = nullptr;
    m_toolbar = nullptr;
    m_panel = nullptr;
    reportError = {};
    submitted = {};
    if (!m_openFuture.valid())
        releaseMedia();
}
void RecordingTrimSession::prepareForSessionEnd() {
    m_timer.stop();
    reportError = {};
    submitted = {};
    m_detached = true;
    if (m_saveDialog)
        m_saveDialog->reject();
    // Keep pending native open/export/publication owners alive until process exit. Their
    // destructors may cancel work or join, which is unsuitable during session termination.
    setParent(nullptr);
}
void RecordingTrimSession::releaseMedia() {
    m_timer.stop();
    deleteLater();
}

void RecordingTrimSession::report(const QString& event, const QString& message, QtMsgType level) {
    auto fields = diagnosticFields(selection());
    fields.insert(QStringLiteral("stage"), phase());
    fields.insert(QStringLiteral("action"),
                  m_saveWhenReady ? QStringLiteral("save") : QStringLiteral("preview"));
    snow_shot::diagnostics::DiagnosticsService::instance().record(
        level, QStringLiteral("snow_shot.recording"), event, message, fields);
}

QJsonObject RecordingTrimSession::diagnosticFields(const Selection& selection) const {
    return {{QStringLiteral("operation"), m_operation},
            {QStringLiteral("post_processing"), m_playback.enabled()},
            {QStringLiteral("detached"), m_detached},
            {QStringLiteral("width"), static_cast<int>(m_info.width)},
            {QStringLiteral("height"), static_cast<int>(m_info.height)},
            {QStringLiteral("fps"), static_cast<int>(m_options.fps)},
            {QStringLiteral("format"), static_cast<int>(m_options.format)},
            {QStringLiteral("codec"), static_cast<int>(m_options.codec)},
            {QStringLiteral("hardware"), m_options.hardware != 0},
            {QStringLiteral("quality"), static_cast<int>(m_options.quality)},
            {QStringLiteral("encoding_preset"), static_cast<int>(m_options.preset)},
            {QStringLiteral("first_frame"), static_cast<qint64>(selection.first)},
            {QStringLiteral("end_frame"), static_cast<qint64>(selection.end)},
            {QStringLiteral("speed_percent"), static_cast<int>(selection.speedPercent)},
            {QStringLiteral("volume_percent"), static_cast<int>(selection.volumePercent)},
            {QStringLiteral("output_format"), selection.suffix}};
}
