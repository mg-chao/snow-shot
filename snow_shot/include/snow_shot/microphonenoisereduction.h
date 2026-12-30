#pragma once

#include <QStringView>
#include <array>

namespace snow_shot {

enum class MicrophoneNoiseReduction { Disabled, Low, Medium, High };
inline constexpr auto defaultMicrophoneNoiseReduction = MicrophoneNoiseReduction::Low;

// Stable settings and automation IDs. Display labels belong to the settings catalog.
inline constexpr std::array<QStringView, 4> microphoneNoiseReductionIds{u"disabled", u"low",
                                                                        u"medium", u"high"};

constexpr QStringView microphoneNoiseReductionId(MicrophoneNoiseReduction level) {
    return microphoneNoiseReductionIds[static_cast<std::size_t>(level)];
}

inline MicrophoneNoiseReduction parseMicrophoneNoiseReduction(QStringView id) {
    for (std::size_t i = 0; i < microphoneNoiseReductionIds.size(); ++i) {
        if (id == microphoneNoiseReductionIds[i])
            return static_cast<MicrophoneNoiseReduction>(i);
    }
    return defaultMicrophoneNoiseReduction;
}

} // namespace snow_shot
