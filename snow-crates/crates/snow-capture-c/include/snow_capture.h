#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SnowCaptureDesktopSessionImpl SnowCaptureDesktopSession;
typedef struct SnowCaptureDesktopLayoutImpl SnowCaptureDesktopLayout;
typedef struct SnowCaptureRegionSessionImpl SnowCaptureRegionSession;
typedef struct SnowCaptureWindowSessionImpl SnowCaptureWindowSession;
typedef struct SnowCaptureMonitorSessionImpl SnowCaptureMonitorSession;
typedef struct SnowCaptureFrameLeaseImpl SnowCaptureFrameLease;
typedef struct SnowCaptureCancellationTokenImpl SnowCaptureCancellationToken;
typedef struct SnowCaptureScreenshotResultImpl SnowCaptureScreenshotResult;
typedef struct SnowCaptureCursorSnapshotImpl SnowCaptureCursorSnapshot;

/* Immutable 32x32 RGBA crosshair artwork, with a white fill, black outline and
 * hotspot (16,16). Pixels remain valid for the lifetime of the process. */
typedef struct SnowCaptureCursorImageView {
    const uint8_t* rgba;
    size_t rgba_len;
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
} SnowCaptureCursorImageView;

/* Returns 1 and fills the view, or 0 when view is null. For physical scaling,
 * sample source pixel (x*32/width, y*32/height) using integer division. Scale
 * the hotspot using ceiling division, clamped to width-1/height-1, to select
 * the first physical pixel of the white center. */
uint8_t snow_capture_crosshair_cursor_image(SnowCaptureCursorImageView* view);

/* Copies the current global cursor, including its pixels, hotspot, desktop position and
 * visibility (physical pixels on Windows, desktop points on macOS).
 * Immutable and safe to share across capture threads. Null reports a sampling error;
 * a hidden cursor is a valid snapshot. */
SnowCaptureCursorSnapshot* snow_capture_cursor_snapshot_create(void);
void snow_capture_cursor_snapshot_destroy(SnowCaptureCursorSnapshot* snapshot);
/* Returns 1 for a sampled position in desktop units (pixels on Windows, points on macOS).
 * A missing or hidden observation returns 0, leaving the outputs untouched. */
uint8_t snow_capture_cursor_snapshot_position(const SnowCaptureCursorSnapshot* snapshot, double* x,
                                              double* y);
/* Apply once to a result captured WITHOUT INCLUDE_CURSOR, before publishing image leases.
 * Uses this exact snapshot for every display, never the backend's cached cursor metadata.
 * Existing leases remain immutable. Returns 1 on success, including a hidden/out-of-frame cursor.
 */
uint8_t snow_capture_screenshot_result_composite_cursor(SnowCaptureScreenshotResult* result,
                                                        const SnowCaptureCursorSnapshot* snapshot);
typedef struct SnowCaptureStreamImpl SnowCaptureStream;
typedef struct SnowCaptureStreamFrameImpl SnowCaptureStreamFrame;

typedef enum SnowCaptureBackendKind {
    SNOW_CAPTURE_BACKEND_AUTO = 0,
    SNOW_CAPTURE_BACKEND_DXGI = 1,
    SNOW_CAPTURE_BACKEND_WGC = 2,
    SNOW_CAPTURE_BACKEND_GDI = 3,
    SNOW_CAPTURE_BACKEND_SCREEN_CAPTURE_KIT = 4,
} SnowCaptureBackendKind;

#ifdef _WIN32
typedef struct SnowCaptureDiagnosticText {
    const uint8_t* data;
    size_t size;
} SnowCaptureDiagnosticText;

typedef struct SnowCaptureBackendAttempt {
    uint64_t group_id;
    uint64_t elapsed_us;
    SnowCaptureDiagnosticText backend;
    SnowCaptureDiagnosticText operation;
    SnowCaptureDiagnosticText outcome;
    SnowCaptureDiagnosticText stage;
    SnowCaptureDiagnosticText reason;
    SnowCaptureDiagnosticText error;
    int32_t hresult;
    uint8_t has_hresult;
} SnowCaptureBackendAttempt;

/* Records from the same fallback chain share a group ID. Optional text fields
 * are empty and has_hresult indicates whether hresult is present.
 * The process-wide Windows callback may be called
 * concurrently on capture threads. The record and its UTF-8 views are borrowed
 * for the duration of the call. Pass NULL to disable subsequent callbacks. */
typedef void (*SnowCaptureBackendAttemptCallback)(const SnowCaptureBackendAttempt* attempt);
void snow_capture_set_backend_attempt_callback(SnowCaptureBackendAttemptCallback callback);

typedef struct SnowCaptureFirstFrameTimeout {
    SnowCaptureDiagnosticText backend;
    SnowCaptureDiagnosticText target;
    uint64_t elapsed_us;
    uint64_t budget_us;
    uint8_t blocking_call;
} SnowCaptureFirstFrameTimeout;

/* The record is borrowed for the duration of the callback. */
typedef void (*SnowCaptureFirstFrameTimeoutCallback)(const SnowCaptureFirstFrameTimeout* timeout);
void snow_capture_set_first_frame_timeout_callback(SnowCaptureFirstFrameTimeoutCallback callback);
#endif

/* Desktop and monitor screenshot preference. On Windows, prefer WGC when any
 * active display uses HDR, otherwise prefer GDI. An inconclusive query keeps
 * the process's last confirmed preference, initially GDI. Other platforms use Auto. */
#define SNOW_CAPTURE_SCREENSHOT_BACKEND_DISPLAY_AUTO 5u

typedef enum SnowCaptureWgcUpdateMode {
    SNOW_CAPTURE_WGC_UPDATE_MODE_AUTO = 0,
    SNOW_CAPTURE_WGC_UPDATE_MODE_COMPLETE_ONLY = 1,
    SNOW_CAPTURE_WGC_UPDATE_MODE_ORDERED_INCREMENTAL = 2,
} SnowCaptureWgcUpdateMode;

typedef enum SnowCapturePixelFormat {
    SNOW_CAPTURE_PIXEL_FORMAT_RGBA8 = 0,
    SNOW_CAPTURE_PIXEL_FORMAT_BGRA8 = 1,
} SnowCapturePixelFormat;

/* Shared by capture and recording. Lists are copied and deduplicated during creation,
 * limited to 4096 entries each, and use macOS WindowServer IDs / process IDs.
 * Nonempty lists require non-null pointers. Filters are fixed for the session's
 * lifetime and apply to display/region captures; independent window captures
 * reject filters. Windows continues to use native display affinity. */
#ifndef SNOW_CAPTURE_EXCLUSIONS_DEFINED
#define SNOW_CAPTURE_EXCLUSIONS_DEFINED
typedef struct SnowCaptureExclusions {
    const uint32_t* windows;
    size_t window_count;
    const int32_t* processes;
    size_t process_count;
} SnowCaptureExclusions;
#endif

typedef struct SnowCaptureDesktopSessionConfig {
    size_t capture_retry_count;
    uint8_t wgc_update_mode;
    /* Preferred backend; remaining backends are tried in default order on eligible failures.
       AUTO retains the default priority for each capture target. A desktop screenshot
       can opt into SNOW_CAPTURE_SCREENSHOT_BACKEND_DISPLAY_AUTO. */
    uint8_t capture_backend;
    uint8_t pixel_format;
    uint8_t reserved[29];
    SnowCaptureExclusions exclusions;
} SnowCaptureDesktopSessionConfig;

/* No complete byte accounting exists for native resources and shared runtimes.
   Check this
 * sentinel before displaying, adding, or comparing resource bytes. */
#define SNOW_CAPTURE_RESOURCE_BYTES_UNKNOWN UINT64_MAX

typedef struct SnowCaptureDesktopSessionState {
    size_t worker_count;
    uint8_t prepared;
    uint8_t reserved0[3];
    uint32_t active_capture_access_count;
    /* SNOW_CAPTURE_RESOURCE_BYTES_UNKNOWN when no complete measurement exists.
       Zero must not
     * be inferred from active_capture_access_count == 0. */
    uint64_t retained_resource_bytes;
    const char* backend_kind;
} SnowCaptureDesktopSessionState;

typedef struct SnowCaptureFrameInfo {
    const char* stable_id;
    const char* name;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint8_t is_primary;
    uint8_t backend_kind;
    uint8_t pixel_format;
    uint8_t reserved0;
    uint32_t stride_bytes;
    const uint8_t* rgba_bytes;
    size_t rgba_len;
} SnowCaptureFrameInfo;

/* Final replacement pixels, including the background and its alpha, in the target frame's
 * local coordinates, channel order and alpha convention. Use a display index or
 * SNOW_CAPTURE_CURSOR_FOCUSED_WINDOW for the standalone window. Existing leases stay immutable.
 * Success with a null lease means hidden or out of frame. Release a non-null lease with
 * snow_capture_frame_lease_release. */
#define SNOW_CAPTURE_CURSOR_FOCUSED_WINDOW SIZE_MAX
uint8_t snow_capture_screenshot_result_cursor_patch(const SnowCaptureScreenshotResult* result,
                                                    const SnowCaptureCursorSnapshot* snapshot,
                                                    size_t index, SnowCaptureFrameInfo* out_info,
                                                    SnowCaptureFrameLease** out_lease);

/* Geometry belongs to the captured frame, not a later desktop enumeration.
 * coordinate_space: 0 = desktop pixels (Windows), 1 = desktop points (macOS).
 * width/height here describe desktop geometry; FrameInfo dimensions are pixels. */
#define SNOW_CAPTURE_FRAME_GEOMETRY_VERSION 1
typedef struct SnowCaptureFrameGeometry {
    uint32_t version;
    uint32_t struct_size;
    uint32_t coordinate_space;
    uint32_t display_id;
    double x;
    double y;
    double width;
    double height;
    double backing_scale;
} SnowCaptureFrameGeometry;

uint8_t snow_capture_screenshot_result_display_geometry(const SnowCaptureScreenshotResult* result,
                                                        size_t index,
                                                        SnowCaptureFrameGeometry* geometry);
uint8_t
snow_capture_screenshot_result_focused_window_geometry(const SnowCaptureScreenshotResult* result,
                                                       SnowCaptureFrameGeometry* geometry);

/* A single monitor identified by its native device name (for example \\.\DISPLAY1).
 * Uses DXGI, WGC, then GDI on eligible failures, independently of desktop sessions. */
typedef struct SnowCaptureMonitorSessionConfig {
    const char* device_name_utf8;
    size_t capture_retry_count;
    uint8_t pixel_format;
    uint8_t reserved[31];
    SnowCaptureExclusions exclusions;
} SnowCaptureMonitorSessionConfig;

SnowCaptureMonitorSession*
snow_capture_monitor_session_create(const SnowCaptureMonitorSessionConfig* config);
void snow_capture_monitor_session_destroy(SnowCaptureMonitorSession* session);
uint8_t snow_capture_monitor_session_capture(SnowCaptureMonitorSession* session,
                                             SnowCaptureFrameInfo* out_info);
/* Retained pixels survive the next capture and session destruction. */
SnowCaptureFrameLease*
snow_capture_monitor_session_frame_retain(const SnowCaptureMonitorSession* session);

typedef struct SnowCaptureRegionSessionConfig {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    size_t capture_retry_count;
    uint8_t wgc_update_mode;
    uint8_t capture_backend;
    uint8_t pixel_format;
    uint8_t reserved[29];
    SnowCaptureExclusions exclusions;
} SnowCaptureRegionSessionConfig;

typedef struct SnowCaptureRegionFrameInfo {
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint8_t is_duplicate;
    uint8_t pixel_format;
    uint8_t reserved0[2];
    const uint8_t* rgba_bytes;
    size_t rgba_len;
} SnowCaptureRegionFrameInfo;

#define SNOW_CAPTURE_STREAM_CONFIG_VERSION 2u
#define SNOW_CAPTURE_STREAM_FRAME_INFO_VERSION 1u

typedef enum SnowCaptureStreamEventKind {
    SNOW_CAPTURE_STREAM_EVENT_TIMEOUT = 0,
    SNOW_CAPTURE_STREAM_EVENT_FRAME = 1,
    SNOW_CAPTURE_STREAM_EVENT_FRAMES_DROPPED = 2,
    SNOW_CAPTURE_STREAM_EVENT_RESOLUTION_CHANGED = 3,
    SNOW_CAPTURE_STREAM_EVENT_PAUSED = 4,
    SNOW_CAPTURE_STREAM_EVENT_RESUMED = 5,
    SNOW_CAPTURE_STREAM_EVENT_ENDED = 6,
    SNOW_CAPTURE_STREAM_EVENT_ERROR = 7,
} SnowCaptureStreamEventKind;

typedef struct SnowCaptureStreamConfig {
    uint32_t version;
    uint32_t struct_size;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t target_fps;
    uint32_t min_fps;
    uint32_t buffer_depth;
    uint32_t max_consecutive_errors;
    size_t capture_retry_count;
    uint8_t wgc_update_mode;
    uint8_t capture_backend;
    uint8_t pixel_format;
    uint8_t adaptive_fps;
    /* Set to zero for scrolling captures to avoid cursor compositing work. */
    uint8_t include_cursor;
    /* Opt in to reversal of supported full-screen Magnifier effects.
       The effect is sampled once when the stream is created. */
    uint8_t restore_original_colors;
    uint8_t reserved[26];
    SnowCaptureExclusions exclusions;
} SnowCaptureStreamConfig;

#define SNOW_CAPTURE_WINDOW_STREAM_CONFIG_VERSION 1u

/* Independent native window stream. Windows always uses WGC; macOS uses
 * ScreenCaptureKit's persistent window profile. Cursor capture is disabled.
 * target_fps is 1..30 and buffer_depth is 1..3. */
typedef struct SnowCaptureWindowStreamConfig {
    uint32_t version;
    uint32_t struct_size;
    intptr_t window_id;
    uint32_t target_fps;
    uint32_t buffer_depth;
    uint32_t max_consecutive_errors;
    uint32_t reserved0;
    size_t capture_retry_count;
    uint8_t pixel_format;
    uint8_t reserved[31];
} SnowCaptureWindowStreamConfig;

#define SNOW_CAPTURE_WINDOW_GEOMETRY_VERSION 1u
#define SNOW_CAPTURE_WINDOW_GEOMETRY_PHYSICAL_PIXELS 0u
#define SNOW_CAPTURE_WINDOW_GEOMETRY_DESKTOP_POINTS 1u

/* Geometry belongs to the retained frame, not to a later window query.
 * The desktop bounds are in units; pixel dimensions describe the frame raster. */
typedef struct SnowCaptureWindowGeometry {
    uint32_t version;
    uint32_t struct_size;
    double x;
    double y;
    double width;
    double height;
    uint32_t pixel_width;
    uint32_t pixel_height;
    uint64_t generation;
    uint8_t units;
    uint8_t reserved[7];
} SnowCaptureWindowGeometry;

typedef struct SnowCaptureStreamEvent {
    SnowCaptureStreamEventKind kind;
    SnowCaptureStreamFrame* frame;
    uint64_t dropped_count;
    uint32_t old_width;
    uint32_t old_height;
    uint32_t new_width;
    uint32_t new_height;
    uint8_t reserved[32];
} SnowCaptureStreamEvent;

typedef struct SnowCaptureStreamFrameInfo {
    uint32_t version;
    uint32_t struct_size;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint8_t is_duplicate;
    uint8_t pixel_format;
    /* Actual frame backend; consumes a reserved byte without changing ABI layout. */
    uint8_t backend_kind;
    uint8_t reserved0[1];
    uint64_t sequence;
    const uint8_t* rgba_bytes;
    size_t rgba_len;
} SnowCaptureStreamFrameInfo;

typedef struct SnowCaptureStreamStats {
    uint64_t frames_captured;
    uint64_t frames_dropped;
    uint64_t errors_recovered;
    double current_fps;
    uint32_t target_fps;
    uint32_t buffer_fill;
    uint64_t capture_latency_ns;
} SnowCaptureStreamStats;

/* A native top-level window capture backed by Windows Graphics Capture when
 * the platform supports it. The returned pixel pointer remains valid until
 * the next capture, explicit frame release, or destroy. */
typedef struct SnowCaptureWindowSessionConfig {
    intptr_t hwnd;
    size_t capture_retry_count;
    uint8_t wgc_update_mode;
    uint8_t capture_backend;
    uint8_t pixel_format;
    uint8_t reserved[29];
} SnowCaptureWindowSessionConfig;

#define SNOW_CAPTURE_WINDOW_FRAME_INFO_VERSION 1u

typedef struct SnowCaptureWindowFrameInfo {
    uint32_t version;
    uint32_t struct_size;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    const uint8_t* rgba_bytes;
    size_t rgba_len;
    uint8_t backend_kind;
    uint8_t pixel_format;
    uint8_t reserved[6];
} SnowCaptureWindowFrameInfo;

#define SNOW_CAPTURE_SCREENSHOT_REQUEST_VERSION 1u
#define SNOW_CAPTURE_SCREENSHOT_REQUEST_REFRESH_LAYOUT (1u << 0)
#define SNOW_CAPTURE_SCREENSHOT_REQUEST_RESTORE_ORIGINAL_COLORS (1u << 1)
#define SNOW_CAPTURE_SCREENSHOT_REQUEST_INCLUDE_CURSOR (1u << 2)

typedef struct SnowCaptureScreenshotRequest {
    uint32_t version;
    uint32_t struct_size;
    uint32_t flags;
    uint32_t reserved0;
    intptr_t focused_window;
    const SnowCaptureCancellationToken* cancellation_token;
    uint8_t reserved[32];
} SnowCaptureScreenshotRequest;

/* Target-only transaction: opens and captures exactly one monitor or one window.
 * Unlike desktop capture, a window result contains no display frames; a monitor
 * result contains exactly one. Existing result/geometry/lease APIs apply.
 * Exactly one of screenshot.focused_window and monitor_utf8 must select a target.
 * Monitor identity accepts device name, stable ID, or macOS display:<native ID>.
 * Cursor/color/cancellation flags retain desktop semantics; REFRESH_LAYOUT is invalid.
 * Run on a worker thread. Request, string and token remain live until return. */
#define SNOW_CAPTURE_TARGET_SCREENSHOT_REQUEST_VERSION 1u
typedef struct SnowCaptureTargetScreenshotRequest {
    uint32_t version;
    uint32_t struct_size;
    SnowCaptureScreenshotRequest screenshot;
    const char* monitor_utf8;
    uint8_t pixel_format;
    /* Preferred backend, retaining automatic fallback. Zero keeps target Auto priority.
       A monitor target can opt into SNOW_CAPTURE_SCREENSHOT_BACKEND_DISPLAY_AUTO. */
    uint8_t capture_backend;
    uint8_t reserved[6];
    /* Optional thread-safe callback before native/CPU raster preparation. Invoked
     * synchronously on capture/native workers, which are joined before return.
     * Rejection is sticky for this transaction, including backend fallback.
     * Context must remain live until return; callbacks must not unwind. */
    void* admission_context;
    uint8_t (*admit_raster)(void* context, uint32_t width, uint32_t height);
} SnowCaptureTargetScreenshotRequest;
SnowCaptureScreenshotResult*
snow_capture_target_screenshot(const SnowCaptureTargetScreenshotRequest* request);

SnowCaptureDesktopSession*
snow_capture_desktop_session_create(const SnowCaptureDesktopSessionConfig* config);
void snow_capture_desktop_session_destroy(SnowCaptureDesktopSession* session);

uint8_t snow_capture_desktop_session_prepare(SnowCaptureDesktopSession* session);
uint8_t snow_capture_desktop_session_state(SnowCaptureDesktopSession* session,
                                           SnowCaptureDesktopSessionState* out_state);
/* Immutable owned snapshot. Descriptor strings live until snapshot destruction. Snapshot calls
 * run on the session's owning thread; descriptor reads may run on any thread. */
typedef struct SnowCaptureDisplayDescriptor {
    uint32_t version, struct_size;
    const char* stable_id;
    const char* name;
    uint32_t display_id, coordinate_space;
    double x, y, width, height, backing_scale;
    uint32_t pixel_width, pixel_height, is_primary;
} SnowCaptureDisplayDescriptor;
SnowCaptureDesktopLayout* snow_capture_desktop_session_layout_snapshot(SnowCaptureDesktopSession*,
                                                                       uint8_t refresh);
void snow_capture_desktop_layout_destroy(SnowCaptureDesktopLayout*);
size_t snow_capture_desktop_layout_count(const SnowCaptureDesktopLayout*);
uint8_t snow_capture_desktop_layout_display(const SnowCaptureDesktopLayout*, size_t,
                                            SnowCaptureDisplayDescriptor*);
SnowCaptureScreenshotResult*
snow_capture_desktop_session_capture_with_layout(SnowCaptureDesktopSession*,
                                                 const SnowCaptureScreenshotRequest*,
                                                 const SnowCaptureDesktopLayout*);

uint8_t snow_capture_desktop_session_refresh_layout(SnowCaptureDesktopSession* session);
#ifdef _WIN32
/* Refresh geometry for a capture request. Each worker prepares its backend during acquisition. */
uint8_t snow_capture_desktop_session_refresh_layout_for_capture(SnowCaptureDesktopSession* session);
#endif
/* Refresh layout and prepare each monitor once, revalidating retained snapshot backends.
 * No frame is acquired. On failure the caller can discard the session and retry on demand. */
uint8_t snow_capture_desktop_session_recover(SnowCaptureDesktopSession* session);
uint8_t snow_capture_desktop_session_reset_to_prepared(SnowCaptureDesktopSession* session);
/* Captures every display and, when focused_window is nonzero, the requested
 * window as one all-or-nothing transaction. The returned result owns its
 * frame buffers and must be destroyed by the caller. */
SnowCaptureScreenshotResult*
snow_capture_desktop_session_capture(SnowCaptureDesktopSession* session,
                                     const SnowCaptureScreenshotRequest* request);

/* Cancellation may be signaled from another thread. The token must remain
 * alive until every capture call that references it has returned. */
SnowCaptureCancellationToken* snow_capture_cancellation_token_create(void);
void snow_capture_cancellation_token_cancel(SnowCaptureCancellationToken* token);
void snow_capture_cancellation_token_destroy(SnowCaptureCancellationToken* token);

/* Pointers returned through frame-info structures remain valid until the
 * result is destroyed. Retaining the corresponding frame lease extends the
 * pixel-buffer lifetime beyond result destruction. */
size_t snow_capture_screenshot_result_display_count(const SnowCaptureScreenshotResult* result);
uint8_t snow_capture_screenshot_result_display_info(const SnowCaptureScreenshotResult* result,
                                                    size_t index, SnowCaptureFrameInfo* out_info);
SnowCaptureFrameLease*
snow_capture_screenshot_result_display_retain(const SnowCaptureScreenshotResult* result,
                                              size_t index);
uint8_t
snow_capture_screenshot_result_focused_window_info(const SnowCaptureScreenshotResult* result,
                                                   SnowCaptureWindowFrameInfo* out_info);
SnowCaptureFrameLease*
snow_capture_screenshot_result_focused_window_retain(const SnowCaptureScreenshotResult* result);
void snow_capture_screenshot_result_destroy(SnowCaptureScreenshotResult* result);

SnowCaptureRegionSession*
snow_capture_region_session_create(const SnowCaptureRegionSessionConfig* config);
void snow_capture_region_session_destroy(SnowCaptureRegionSession* session);
uint8_t snow_capture_region_session_prepare(SnowCaptureRegionSession* session);
/* The returned pixel pointer remains valid until the next capture or destroy. */
uint8_t snow_capture_region_session_capture(SnowCaptureRegionSession* session,
                                            SnowCaptureRegionFrameInfo* out_info);

/* Starts a continuous region stream. Frames are delivered as explicit leases;
 * a frame event must be released with snow_capture_stream_frame_release(). */
SnowCaptureStream* snow_capture_stream_create_region(const SnowCaptureStreamConfig* config);
SnowCaptureStream* snow_capture_stream_create_window(const SnowCaptureWindowStreamConfig* config);
uint8_t snow_capture_stream_frame_window_geometry(const SnowCaptureStreamFrame* frame,
                                                  SnowCaptureWindowGeometry* out_geometry);
void snow_capture_stream_destroy(SnowCaptureStream* stream);
uint8_t snow_capture_stream_stop(SnowCaptureStream* stream);
uint8_t snow_capture_stream_set_target_fps(SnowCaptureStream* stream, uint32_t target_fps);
/* A timeout is a successful receive with kind TIMEOUT. The function only
 * returns zero for invalid arguments or an internal API error. */
uint8_t snow_capture_stream_receive(SnowCaptureStream* stream, uint32_t timeout_ms,
                                    SnowCaptureStreamEvent* out_event);
uint8_t snow_capture_stream_frame_info(const SnowCaptureStreamFrame* frame,
                                       SnowCaptureStreamFrameInfo* out_info);
void snow_capture_stream_frame_release(SnowCaptureStreamFrame* frame);
uint8_t snow_capture_stream_stats(const SnowCaptureStream* stream,
                                  SnowCaptureStreamStats* out_stats);

SnowCaptureWindowSession*
snow_capture_window_session_create(const SnowCaptureWindowSessionConfig* config);
void snow_capture_window_session_destroy(SnowCaptureWindowSession* session);
uint8_t snow_capture_window_session_prepare(SnowCaptureWindowSession* session);
uint8_t snow_capture_window_session_capture(SnowCaptureWindowSession* session,
                                            SnowCaptureWindowFrameInfo* out_info);
SnowCaptureFrameLease*
snow_capture_window_session_frame_retain(const SnowCaptureWindowSession* session);
/* Clears the session-owned frame and restores the prepared state. Retained
 * frame leases remain valid; pointers obtained from frame-info calls are
 * invalid after this function returns. */
uint8_t snow_capture_window_session_release_frame(SnowCaptureWindowSession* session);

void snow_capture_frame_lease_release(SnowCaptureFrameLease* lease);

const char* snow_capture_last_error_message(void);
typedef enum SnowCaptureErrorStatus {
    SNOW_CAPTURE_ERROR_OTHER = 0,
    SNOW_CAPTURE_ERROR_FIRST_FRAME_TIMEOUT = 1,
    SNOW_CAPTURE_ERROR_BLOCKING_FIRST_FRAME_TIMEOUT = 2
} SnowCaptureErrorStatus;
SnowCaptureErrorStatus snow_capture_last_error_status(void);

#ifdef __cplusplus
}
#endif
