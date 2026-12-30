#include "snow_recording_macos.h"
#include "snow_recording.h"
#include <stddef.h>

_Static_assert(sizeof(SnowCaptureDirectRecordingConfig) == 376, "recording config size");
_Static_assert(offsetof(SnowCaptureDirectRecordingConfig, microphone_noise_reduction) == 356,
               "microphone noise reduction offset");

#define REQUIRE(condition)                                                                         \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return __LINE__;                                                                       \
    } while (0)

int main(void) {
    snow_recording_macos_set_microphone_diagnostic_callback(NULL);
    SnowCaptureDirectRecordingConfig config = {0};
    config.version = SNOW_CAPTURE_DIRECT_RECORDING_CONFIG_VERSION;
    config.struct_size = sizeof(config);
    config.output_file_utf8 = "capture.mp4";
    config.width = 640;
    config.height = 480;
    config.capture_fps = 30;
    config.output_fps = 30;
    config.keyboard_size = 64;
    config.mouse_highlight_radius = 41;
    config.mouse_trail_duration_ms = 500;

    SnowRecordingSession* session = NULL;
    --config.version;
    REQUIRE(snow_recording_session_create_direct(&config, &session) ==
            SNOW_RECORDING_RESULT_INVALID_ARGUMENT);
    REQUIRE(session == NULL);
    ++config.version;
    config.microphone_noise_reduction = SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_HIGH + 1;
    REQUIRE(snow_recording_session_create_direct(&config, &session) ==
            SNOW_RECORDING_RESULT_INVALID_ARGUMENT);
    REQUIRE(session == NULL);
    config.microphone_noise_reduction = SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_LOW;
    REQUIRE(snow_recording_session_create_direct(&config, &session) == SNOW_RECORDING_RESULT_OK);
    SnowRecordingState state;
    REQUIRE(snow_recording_session_state(session, &state));
    REQUIRE(state == SNOW_RECORDING_STATE_CREATED);
    snow_recording_session_destroy(session);

    config.retain_capture_identity = 2;
    REQUIRE(snow_recording_session_create_direct(&config, &session) ==
            SNOW_RECORDING_RESULT_INVALID_ARGUMENT);
    config.retain_capture_identity = 1;
    REQUIRE(snow_recording_session_create_direct(&config, &session) == SNOW_RECORDING_RESULT_OK);
    snow_recording_session_destroy(session);
    config.retain_capture_identity = 0;
    config.playback_overlay = SNOW_RECORDING_PLAYBACK_OVERLAY_PLAYBACK_TIME;
    REQUIRE(snow_recording_session_create_direct(&config, &session) == SNOW_RECORDING_RESULT_OK);
    snow_recording_session_destroy(session);
    REQUIRE(snow_recording_clip_open("capture.mp4", NULL) == NULL);
    return 0;
}
