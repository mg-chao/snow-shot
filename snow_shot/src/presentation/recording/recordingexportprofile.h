#pragma once

#include "recordingeffectstyle.h"
#include "snow_recording.h"
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <optional>

namespace snow_shot::presentation::recording {

struct RecordingVideoSettings {
    SnowCaptureVideoCodec codec;
    SnowCaptureVideoEncodingPreset preset;
    uint32_t quality;
    bool useHardwareEncoder;
    QSize maximumSize;
    uint32_t captureFps;
    uint32_t targetFps;
};

// Own the selected font across asynchronous capture and repeated trim exports.
// Pointers in the C options are borrowed only during native plan preparation.
struct RecordingPlaybackSettings {
    uint32_t overlay = SNOW_RECORDING_PLAYBACK_OVERLAY_NONE;
    uint32_t barColor = 0;
    uint32_t barSize = 0;
    std::optional<RecordingKeyboardFont> font;

    [[nodiscard]] bool enabled() const {
        return overlay != SNOW_RECORDING_PLAYBACK_OVERLAY_NONE;
    }
    void applyTo(SnowRecordingClipExportOptions& options) const;
};

struct RecordingExportProfile {
    SnowRecordingOutputFormat format = SNOW_RECORDING_OUTPUT_FORMAT_MP4;
    QString extension = QStringLiteral("mp4");
    std::optional<RecordingVideoSettings> video;
    uint32_t exportPreset = 0;
    uint32_t audioBitrateKbps = 160;
    bool loopAnimatedImages = false;

    static RecordingExportProfile resolve(const QString& format, const QSize& sourceSize,
                                          const QJsonObject& overrides = {});
    [[nodiscard]] SnowRecordingClipOptions clipOptions() const;
    [[nodiscard]] SnowRecordingClipOptions captureOptions(bool postProcessing) const;
    [[nodiscard]] SnowRecordingClipExportOptions exportOptions() const;
};

} // namespace snow_shot::presentation::recording
