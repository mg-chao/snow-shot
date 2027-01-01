#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Shared ScreenCaptureKit stream startup and first video timestamps. The
 * stage is a static ASCII identifier, value is stage-specific numeric metadata.
 * Delivery runs on a serial diagnostics queue. Pass NULL to drain and disconnect
 * before shutdown. Do not change registration from the callback. */
typedef void (*SnowMacCaptureDiagnosticCallback)(const char* stage, uint64_t operation,
                                                 uint32_t attempt, uint32_t source,
                                                 uint64_t duration_ms, int64_t value);
void snow_capture_macos_set_startup_callback(SnowMacCaptureDiagnosticCallback);

/* A rejected Core Graphics layout, delivered synchronously on the reading
 * thread. The ASCII reason is static. Copy the UTF-8 details before returning.
 * Pass NULL to stop new deliveries. An in-flight callback can still finish. */
typedef void (*SnowMacDisplayDiagnosticCallback)(const char* reason, const uint8_t* details,
                                                 size_t length);
void snow_capture_macos_set_display_diagnostic_callback(SnowMacDisplayDiagnosticCallback);

/* macOS 15+. Blocking calls belong on a worker thread while the host runs its
 * main run loop. They fail explicitly if invoked on the main thread.
 * Every output lease must be released. Lease clones survive stream destruction.
 * Serialize calls on each stream; never destroy a handle while it is in use.
 * Window IDs are scoped to the current WindowServer session. */
typedef struct SnowMacFrame SnowMacFrame;
typedef struct SnowMacStream SnowMacStream;
typedef enum SnowMacStatus {
    SNOW_MAC_OK = 0,
    SNOW_MAC_INVALID_ARGUMENT = 1,
    SNOW_MAC_PERMISSION_DENIED = 2,
    SNOW_MAC_TARGET_UNAVAILABLE = 3,
    SNOW_MAC_UNSUPPORTED = 4,
    SNOW_MAC_TIMEOUT = 5,
    SNOW_MAC_CANCELED = 6,
    SNOW_MAC_INTERRUPTED = 7,
    /* Both conditions below end this stream. Only TIMEOUT and INTERRUPTED
     * can be retried on the same producer. */
    SNOW_MAC_STREAM_STOPPED = 8,
    SNOW_MAC_STARTUP_TIMEOUT = 9,
    SNOW_MAC_INTERNAL = 255
} SnowMacStatus;

/* Cancellation may be requested from another thread. Keep this handle alive
 * through the cancel call. Streams copy its state; release after create returns
 * is safe and does not cancel the session. NULL selects no external token. */
typedef struct SnowMacCancellation SnowMacCancellation;
SnowMacCancellation* snow_capture_macos_cancellation_create(void);
void snow_capture_macos_cancellation_cancel(const SnowMacCancellation*);
void snow_capture_macos_cancellation_release(SnowMacCancellation*);

typedef struct SnowMacFrameInfo {
    uint32_t width, height;
    uint32_t alpha_mode; /* 0 opaque, 1 straight, 2 premultiplied */
    uint32_t duplicate;
    double desktop_x, desktop_y, desktop_width, desktop_height;
} SnowMacFrameInfo;
typedef struct SnowMacCaptureEvent {
    uint32_t kind;       /* 1 configuration, 2 frame */
    SnowMacFrame* frame; /* caller owns this lease for kind=2 */
} SnowMacCaptureEvent;
typedef struct SnowMacPlane {
    const uint8_t* data;
    size_t len, width, height, stride;
} SnowMacPlane;

uint8_t snow_capture_macos_permission_check(void);
/* Live pins use native-sized SDR frames, hidden cursor and 30 fps.
 * The stream follows size changes and retains offscreen windows. */
SnowMacStatus snow_capture_macos_live_window_stream_create(uint32_t window_id,
                                                           const SnowMacCancellation*,
                                                           SnowMacStream**);
SnowMacStatus snow_capture_macos_stream_next(SnowMacStream*, uint32_t timeout_ms,
                                             SnowMacCaptureEvent*);
void snow_capture_macos_stream_destroy(SnowMacStream*);
SnowMacFrame* snow_capture_macos_frame_retain(const SnowMacFrame*);
void snow_capture_macos_frame_release(SnowMacFrame*);
SnowMacStatus snow_capture_macos_frame_info(const SnowMacFrame*, SnowMacFrameInfo*);
/* Read-only RGBA8 pixels cached for the frame lease lifetime. */
SnowMacStatus snow_capture_macos_frame_map_rgba(const SnowMacFrame*, SnowMacPlane*);
/* Borrowed, immutable CVPixelBufferRef. Keep the lease alive through GPU completion. */
const void* snow_capture_macos_frame_pixel_buffer(const SnowMacFrame*);
#ifdef __cplusplus
}
#endif
