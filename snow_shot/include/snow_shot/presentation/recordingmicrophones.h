#ifndef SNOW_SHOT_PRESENTATION_RECORDINGMICROPHONES_H
#define SNOW_SHOT_PRESENTATION_RECORDINGMICROPHONES_H

#include <QString>
#include <QVector>
#include <optional>

namespace snow_shot::presentation {

struct RecordingMicrophone {
    QString id;
    QString name;
};

// Runs on a worker. The settings library can also be used without the recording runtime.
// An empty list is a successful scan. A failed scan leaves previous choices intact.
using RecordingMicrophoneList = std::optional<QVector<RecordingMicrophone>>;
using RecordingMicrophoneProvider = RecordingMicrophoneList (*)();
[[nodiscard]] RecordingMicrophoneList enumerateRecordingMicrophones();

} // namespace snow_shot::presentation
#endif
