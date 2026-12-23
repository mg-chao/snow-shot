#pragma once
#include "snow_recording.h"
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Obtain before start. The independently owned token may cancel a blocked
 * start from another thread without accessing or destroying the session. */
typedef struct SnowMacRecordingCancellation SnowMacRecordingCancellation;
SnowMacRecordingCancellation* snow_recording_macos_cancellation(const SnowRecordingSession*);
void snow_recording_macos_cancel(const SnowMacRecordingCancellation*);
void snow_recording_macos_cancellation_destroy(SnowMacRecordingCancellation*);

/* Native microphone setup/cleanup failures, including exception names/reasons.
 * The callback runs synchronously on a worker; copy the UTF-8 bytes before
 * returning. Install before capture starts; callback code must outlive capture.
 * Pass NULL to disconnect. Applies to both live meters and recording startup. */
typedef void (*SnowMacMicrophoneDiagnosticCallback)(const uint8_t*, size_t);
void snow_recording_macos_set_microphone_diagnostic_callback(SnowMacMicrophoneDiagnosticCallback);
#ifdef __cplusplus
}
#endif
