#pragma once

#include <QString>
#include <utility>

namespace snow_shot {

struct CaptureFailure {
    enum class Kind {
        None,
        Other,
        FirstFrameTimeout,
        BlockingFirstFrameTimeout,
        OutputTooLarge,
        DisplayChange
    };

    CaptureFailure() = default;
    CaptureFailure(QString detail, Kind kind = Kind::Other)
        : detail(std::move(detail)), kind(kind) {}

    [[nodiscard]] bool failed() const {
        return kind != Kind::None;
    }
    [[nodiscard]] bool firstFrameTimeout() const {
        return kind == Kind::FirstFrameTimeout || kind == Kind::BlockingFirstFrameTimeout;
    }
    [[nodiscard]] bool silent() const {
        return kind == Kind::BlockingFirstFrameTimeout;
    }

    QString detail;
    Kind kind = Kind::None;
};

} // namespace snow_shot
