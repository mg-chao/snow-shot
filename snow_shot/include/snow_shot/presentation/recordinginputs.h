#pragma once

#include <QStringView>

namespace snow_shot::presentation {

enum class RecordingMedia { VideoWithAudio, AudioOnly, Animation };

inline RecordingMedia recordingMedia(QStringView format) {
    if (format == u"m4a")
        return RecordingMedia::AudioOnly;
    if (format == u"mp4")
        return RecordingMedia::VideoWithAudio;
    return RecordingMedia::Animation;
}

struct RecordingInputs {
    RecordingMedia media;
    bool microphone;
    bool systemAudio;

    static RecordingInputs resolve(QStringView format, bool microphoneEnabled, bool systemEnabled) {
        const auto media = recordingMedia(format);
        const bool audio = media != RecordingMedia::Animation;
        return {media, audio && microphoneEnabled, audio && systemEnabled};
    }

    bool capturesScreen() const {
        return media != RecordingMedia::AudioOnly;
    }
    bool needsScreenPermission() const {
        return capturesScreen() || systemAudio;
    }
};

} // namespace snow_shot::presentation
