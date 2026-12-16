#include "recordingexportprofile.h"
#include "screenrecordinggeometry.h"
#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/settingsadapters.h"

namespace snow_shot::presentation::recording {
namespace {

int validRecordingFrameRate(int frameRate) {
    if (frameRate > 0)
        return frameRate;
    return snow_shot::storage::ConfigurationSchema::defaultValue(
               QStringLiteral("screen_recording/frame_rate"))
        .toInt();
}

int validAnimatedImageFrameRate(int frameRate) {
    return frameRate > 0 ? frameRate : 10;
}

SnowCaptureVideoCodec videoCodec(const QString& encoder) {
    return encoder == QStringLiteral("h265") || encoder == QStringLiteral("h265_hw")
               ? SNOW_CAPTURE_VIDEO_CODEC_H265
               : SNOW_CAPTURE_VIDEO_CODEC_H264;
}

std::optional<SnowCaptureVideoEncodingPreset> videoEncodingPreset(const QString& preset) {
    if (preset == QStringLiteral("veryfast")) {
        return SNOW_CAPTURE_VIDEO_ENCODING_PRESET_VERYFAST;
    }
    if (preset == QStringLiteral("ultrafast")) {
        return SNOW_CAPTURE_VIDEO_ENCODING_PRESET_ULTRAFAST;
    }
    if (preset == QStringLiteral("medium")) {
        return SNOW_CAPTURE_VIDEO_ENCODING_PRESET_MEDIUM;
    }
    if (preset == QStringLiteral("veryslow")) {
        return SNOW_CAPTURE_VIDEO_ENCODING_PRESET_VERYSLOW;
    }
    if (preset == QStringLiteral("placebo")) {
        return SNOW_CAPTURE_VIDEO_ENCODING_PRESET_PLACEBO;
    }
    return std::nullopt;
}

} // namespace

RecordingExportProfile RecordingExportProfile::resolve(const QString& outputFormat,
                                                       const QSize& captureSize,
                                                       const QJsonObject& overrides) {
    const storage::RecordingSettings settings;
    RecordingExportProfile result;
    const auto media = recordingMedia(outputFormat);
    const auto audioQuality =
        overrides.value(QStringLiteral("audio_quality")).toString(settings.audioQuality());
    result.audioBitrateKbps = audioQuality == QStringLiteral("highest")  ? 192u
                              : audioQuality == QStringLiteral("medium") ? 128u
                                                                         : 160u;
    if (media == RecordingMedia::AudioOnly) {
        result.format = SNOW_RECORDING_OUTPUT_FORMAT_M4A;
        result.extension = QStringLiteral("m4a");
        return result;
    }
    result.loopAnimatedImages =
        overrides.value(QStringLiteral("loop")).toBool(settings.loopAnimatedImages());
    auto& video = result.video.emplace();
    const QString encoder = overrides.value(QStringLiteral("encoder")).toString(settings.encoder());
    video.codec = videoCodec(encoder);
    video.preset =
        videoEncodingPreset(
            overrides.value(QStringLiteral("encoding_preset")).toString(settings.encodingPreset()))
            .value_or(SNOW_CAPTURE_VIDEO_ENCODING_PRESET_VERYFAST);
    video.quality = static_cast<uint32_t>(
        qBound(0, overrides.value(QStringLiteral("quality")).toInt(settings.videoQuality()), 100));
    video.useHardwareEncoder =
        encoder == QStringLiteral("h264_hw") || encoder == QStringLiteral("h265_hw");
    video.captureFps = static_cast<uint32_t>(validRecordingFrameRate(
        overrides.value(QStringLiteral("frame_rate")).toInt(settings.frameRate())));
    const bool mp4 = media == RecordingMedia::VideoWithAudio;
    const QString clarity =
        mp4 ? overrides.value(QStringLiteral("clarity")).toString(settings.screenRecordingClarity())
            : overrides.value(QStringLiteral("animated_clarity"))
                  .toString(settings.animatedImageClarity());
    video.maximumSize = screenRecordingOrientedMaximumSize(
        screenRecordingMaximumSizeForClarity(clarity), captureSize);
    video.targetFps = mp4 ? video.captureFps
                          : static_cast<uint32_t>(validAnimatedImageFrameRate(
                                overrides.value(QStringLiteral("animated_frame_rate"))
                                    .toInt(settings.animatedImageFrameRate())));
    if (mp4) {
        const auto preset =
            videoEncodingPreset(overrides.value(QStringLiteral("export_encoding_preset"))
                                    .toString(settings.exportEncodingPreset()));
        if (preset)
            result.exportPreset = 1u + static_cast<uint32_t>(*preset);
        return result;
    }
    if (outputFormat == QStringLiteral("apng")) {
        result.format = SNOW_RECORDING_OUTPUT_FORMAT_APNG;
        result.extension = QStringLiteral("apng");
    } else if (outputFormat == QStringLiteral("webp")) {
        result.format = SNOW_RECORDING_OUTPUT_FORMAT_WEBP;
        result.extension = QStringLiteral("webp");
    } else {
        result.format = SNOW_RECORDING_OUTPUT_FORMAT_GIF;
        result.extension = QStringLiteral("gif");
    }
    return result;
}

SnowRecordingClipOptions RecordingExportProfile::clipOptions() const {
    SnowRecordingClipOptions options{};
    options.version = 1;
    options.struct_size = sizeof(options);
    options.format = format;
    if (video) {
        options.codec = video->codec;
        options.preset = video->preset;
        options.quality = video->quality;
        options.fps = video->targetFps;
        options.hardware = video->useHardwareEncoder;
        options.loop = loopAnimatedImages;
    }
    return options;
}

void RecordingPlaybackSettings::applyTo(SnowRecordingClipExportOptions& options) const {
    if (options.target.version && options.target.format == SNOW_RECORDING_OUTPUT_FORMAT_M4A)
        return;
    options.playback.overlay = overlay;
    options.playback.progress_bar_rgba = barColor;
    options.playback.progress_bar_size = barSize;
    if (font)
        font->applyTo(options.playback);
}

SnowRecordingClipOptions RecordingExportProfile::captureOptions(bool postProcessing) const {
    auto options = clipOptions();
    if (postProcessing && video) {
        // An animation has no requested video codec. Use H.264 for the temporary
        // recording so even small regions can be encoded with software.
        if (format != SNOW_RECORDING_OUTPUT_FORMAT_MP4)
            options.codec = SNOW_CAPTURE_VIDEO_CODEC_H264;
        options.format = SNOW_RECORDING_OUTPUT_FORMAT_MP4;
        options.quality = snow_recording_reencode_source_quality(options.quality);
    }
    return options;
}

SnowRecordingClipExportOptions RecordingExportProfile::exportOptions() const {
    SnowRecordingClipExportOptions options{};
    options.version = SNOW_RECORDING_CLIP_EXPORT_OPTIONS_VERSION;
    options.struct_size = sizeof(options);
    options.speed_percent = 100;
    options.volume_percent = 100;
    options.target = clipOptions();
    if (video) {
        options.maximum_width = static_cast<uint32_t>(video->maximumSize.width());
        options.maximum_height = static_cast<uint32_t>(video->maximumSize.height());
    }
    options.audio_bitrate_kbps = audioBitrateKbps;
    options.export_preset = exportPreset;
    return options;
}

} // namespace snow_shot::presentation::recording
