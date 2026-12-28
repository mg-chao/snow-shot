#ifndef SNOW_SHOT_PRESENTATION_RECORDINGMICROPHONES_H
#define SNOW_SHOT_PRESENTATION_RECORDINGMICROPHONES_H

#include <QByteArray>
#include <QString>
#include <QVector>
#include <optional>

namespace snow_shot::presentation {

struct RecordingMicrophone {
    // Opaque UTF-8. Text select values can be trimmed by the editor.
    QByteArray id;
    QString name;
};

// Runs on a worker. The settings library can also be used without the recording runtime.
// An empty list is a successful scan. A failed scan leaves previous choices intact.
using RecordingMicrophoneList = std::optional<QVector<RecordingMicrophone>>;
using RecordingMicrophoneProvider = RecordingMicrophoneList (*)();
[[nodiscard]] RecordingMicrophoneList enumerateRecordingMicrophones();

} // namespace snow_shot::presentation
#endif
