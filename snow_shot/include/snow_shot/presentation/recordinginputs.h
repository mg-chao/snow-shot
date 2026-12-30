#pragma once

#include "snow_shot/microphonenoisereduction.h"
#include <QString>
#include <QCoreApplication>
#include <QStringView>
#include <array>

namespace snow_shot::presentation {

inline constexpr QStringView chooseRecordingFormatAtExport{u"choose_at_export"};
struct RecordingFormatOption {
    QStringView id;
    const char* label;
};
inline constexpr std::array<RecordingFormatOption, 5> recordingExportFormats{{
    {u"mp4", QT_TRANSLATE_NOOP("RecordingStatusPrompt", "MP4")},
    {u"gif", QT_TRANSLATE_NOOP("RecordingStatusPrompt", "GIF")},
    {u"apng", QT_TRANSLATE_NOOP("RecordingStatusPrompt", "APNG")},
    {u"webp", QT_TRANSLATE_NOOP("RecordingStatusPrompt", "WebP")},
    {u"m4a", QT_TRANSLATE_NOOP("RecordingStatusPrompt", "M4A")},
}};

inline QString recordingFormatLabel(QStringView format) {
    const char* label = QT_TRANSLATE_NOOP("RecordingStatusPrompt", "Choose at export");
    if (format != chooseRecordingFormatAtExport) {
        label = recordingExportFormats.front().label;
        for (const auto& option : recordingExportFormats) {
            if (format == option.id)
                label = option.label;
        }
    }
    return QCoreApplication::translate("RecordingStatusPrompt", label);
}

enum class RecordingMedia { VideoWithAudio, AudioOnly, Animation };

inline RecordingMedia recordingMedia(QStringView format) {
    if (format == u"m4a")
        return RecordingMedia::AudioOnly;
    if (format == u"mp4" || format == chooseRecordingFormatAtExport)
        return RecordingMedia::VideoWithAudio;
    return RecordingMedia::Animation;
}

struct RecordingInputs {
    RecordingMedia media;
    bool microphone;
    bool systemAudio;
    QString microphoneDeviceId{};
    MicrophoneNoiseReduction microphoneNoiseReduction = MicrophoneNoiseReduction::Disabled;

    static RecordingInputs resolve(QStringView format, bool microphoneEnabled, bool systemEnabled,
                                   const QString& microphoneDeviceId,
                                   MicrophoneNoiseReduction microphoneNoiseReduction) {
        const auto media = recordingMedia(format);
        const bool audio = media != RecordingMedia::Animation;
        const bool microphone = audio && microphoneEnabled;
        return {media, microphone, audio && systemEnabled,
                microphone ? microphoneDeviceId : QString{},
                microphone ? microphoneNoiseReduction : MicrophoneNoiseReduction::Disabled};
    }

    bool capturesScreen() const {
        return media != RecordingMedia::AudioOnly;
    }
    bool needsScreenPermission() const {
        return capturesScreen() || systemAudio;
    }
};

} // namespace snow_shot::presentation
