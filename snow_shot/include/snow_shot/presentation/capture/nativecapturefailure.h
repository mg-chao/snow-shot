#pragma once

#include "snow_shot/capturefailure.h"
#include "snow_capture.h"

namespace snow_shot {

inline CaptureFailure lastCaptureFailure(const char* fallback = "") {
    const auto status = snow_capture_last_error_status();
    const auto* detail = snow_capture_last_error_message();
    const auto message = QString::fromUtf8(detail && *detail ? detail : fallback);
    switch (status) {
    case SNOW_CAPTURE_ERROR_DISPLAY_CHANGE:
        return {message, CaptureFailure::Kind::DisplayChange};
    case SNOW_CAPTURE_ERROR_FIRST_FRAME_TIMEOUT:
        return {message, CaptureFailure::Kind::FirstFrameTimeout};
    case SNOW_CAPTURE_ERROR_BLOCKING_FIRST_FRAME_TIMEOUT:
        return {message, CaptureFailure::Kind::BlockingFirstFrameTimeout};
    default:
        return {message};
    }
}

} // namespace snow_shot
