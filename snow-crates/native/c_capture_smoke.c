#include "snow_capture_macos.h"
#define REQUIRE(condition)                                                                         \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return __LINE__;                                                                       \
    } while (0)

int main(void) {
    REQUIRE(snow_capture_macos_live_window_stream_create(0, NULL, NULL) ==
            SNOW_MAC_INVALID_ARGUMENT);
    REQUIRE(snow_capture_macos_frame_retain(NULL) == NULL);
    snow_capture_macos_frame_release(NULL);
    snow_capture_macos_stream_destroy(NULL);
    SnowMacCancellation* cancellation = snow_capture_macos_cancellation_create();
    REQUIRE(cancellation != NULL);
    snow_capture_macos_cancellation_cancel(cancellation);
    SnowMacStream* stream = NULL;
    REQUIRE(snow_capture_macos_live_window_stream_create(42, cancellation, &stream) ==
            SNOW_MAC_CANCELED);
    REQUIRE(stream == NULL);
    snow_capture_macos_cancellation_release(cancellation);
    return 0;
}
