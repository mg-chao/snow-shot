#include "snow_shot/presentation/recordingmicrophones.h"

#include "snow_recording.h"

#include <algorithm>

namespace snow_shot::presentation {

RecordingMicrophoneList enumerateRecordingMicrophones() {
    QVector<RecordingMicrophone> devices;
    const auto append = [](void* context, const char* id, const char* name) {
        static_cast<QVector<RecordingMicrophone>*>(context)->append(
            {QByteArray(id), QString::fromUtf8(name)});
    };
    if (snow_recording_enumerate_microphones(append, &devices) != SNOW_RECORDING_RESULT_OK)
        return std::nullopt;

    // Identically named inputs must remain distinguishable across enumeration order changes.
    std::sort(devices.begin(), devices.end(), [](const auto& left, const auto& right) {
        if (left.name == right.name)
            return left.id < right.id;
        return left.name < right.name;
    });
    for (qsizetype first = 0; first < devices.size();) {
        qsizetype end = first + 1;
        while (end < devices.size() && devices[end].name == devices[first].name)
            ++end;
        if (end - first > 1) {
            for (qsizetype i = first; i < end; ++i)
                devices[i].name += QStringLiteral(" (%1)").arg(i - first + 1);
        }
        first = end;
    }
    return devices;
}

} // namespace snow_shot::presentation
