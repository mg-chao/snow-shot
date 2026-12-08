#pragma once

#include "snow_capture.h"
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
    [[nodiscard]] SnowRecordingClipExportOptions exportOptions() const;
};

} // namespace snow_shot::presentation::recording
