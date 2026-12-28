#include "snow_shot/presentation/recordingmicrophones.h"

#include "snow_recording.h"

#include <QStringDecoder>
#include <algorithm>

namespace snow_shot::presentation {

RecordingMicrophoneList enumerateRecordingMicrophones() {
    QVector<RecordingMicrophone> devices;
    const auto append = [](void* context, const char* id, const char* name) {
        QStringDecoder decodeId(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
        const QString key = decodeId(QByteArrayView(id));
        const auto label = QString::fromUtf8(name).trimmed();
        static_cast<QVector<RecordingMicrophone>*>(context)->append(
            {key, label.isEmpty() ? key : label});
    };
    if (snow_recording_enumerate_microphones(append, &devices) != SNOW_RECORDING_RESULT_OK)
        return std::nullopt;

    // Identically named inputs must remain distinguishable across enumeration order changes.
    std::sort(devices.begin(), devices.end(), [](const auto& left, const auto& right) {
        if (left.name == right.name)
            return left.id < right.id;
        return left.name < right.name;
    });
    return devices;
}

} // namespace snow_shot::presentation
