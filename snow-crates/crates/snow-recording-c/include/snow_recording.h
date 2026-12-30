#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SnowWebcam SnowWebcam;
typedef struct SnowRecordingSessionImpl SnowRecordingSession;
typedef struct SnowRecordingCaptureImpl SnowRecordingCapture;
typedef struct SnowRecordingSourceImpl SnowRecordingSource;
typedef struct SnowRecordingRenderTaskImpl SnowRecordingRenderTask;
typedef struct SnowRecordingClipImpl SnowRecordingClip;
typedef struct SnowRecordingClipFrameImpl SnowRecordingClipFrame;
typedef struct SnowRecordingClipExportImpl SnowRecordingClipExport;
typedef struct SnowRecordingClipExportPlanImpl SnowRecordingClipExportPlan;
typedef struct SnowRecordingClipExportResultImpl SnowRecordingClipExportResult;
/* Recorded media settings are required when opening a finalized file. */
typedef struct SnowRecordingClipOptions {
    uint32_t version, struct_size;
    uint32_t format, codec, preset, quality, fps, hardware, loop;
} SnowRecordingClipOptions;
#define SNOW_RECORDING_CLIP_EXPORT_OPTIONS_VERSION 3u
/* Font strings are copied while preparing the export. */
typedef struct SnowRecordingPlaybackOptions {
    uint32_t overlay, progress_bar_rgba, progress_bar_size;
    const char* keyboard_font_family_utf8;
    const char* keyboard_cjk_font_family_utf8;
    uint32_t keyboard_font_weight;
} SnowRecordingPlaybackOptions;
/* A zero-initialized target retains the recorded encoder settings. Otherwise target
 * uses version 1 and maximum dimensions are oriented to the source canvas. */
typedef struct SnowRecordingClipExportOptions {
    uint32_t version, struct_size;
    SnowRecordingClipOptions target;
    uint32_t maximum_width, maximum_height, audio_bitrate_kbps;
    uint32_t speed_percent, volume_percent;
    /* 0 disables the override, 1..5 are SnowCaptureVideoEncodingPreset + 1. */
    uint32_t export_preset;
    SnowRecordingPlaybackOptions playback;
} SnowRecordingClipExportOptions;
/* For M4A, width and height are zero and timeline boundaries are millisecond ticks.
 * Use snow_recording_clip_boundary for the exact presentation time of each boundary. */
typedef struct SnowRecordingClipInfo {
    uint32_t width, height;
    uint64_t duration_us, frame_count;
} SnowRecordingClipInfo;
/* Audio-only clips publish position and playing state with null rgba and zero bytes. */
typedef struct SnowRecordingClipPreview {
    uint64_t revision, position_us;
    uint32_t playing;
    const uint8_t* rgba;
    size_t byte_count;
} SnowRecordingClipPreview;
/* Open and destroy may block and must run on a worker. Other preview calls do not wait. */
SnowRecordingClip* snow_recording_clip_open(const char* path,
                                            const SnowRecordingClipOptions* options);
void snow_recording_clip_destroy(SnowRecordingClip* clip);
uint8_t snow_recording_clip_info(const SnowRecordingClip* clip, SnowRecordingClipInfo* info);
uint64_t snow_recording_clip_boundary(const SnowRecordingClip* clip, uint64_t frame);
uint64_t snow_recording_clip_seek(SnowRecordingClip* clip, uint64_t frame, uint64_t end_frame,
                                  uint8_t play);
/* Speed is one of 25, 50, 75, 100, 125, 150, 175, 200, or 300 percent.
 * Preserves the current source position and play/pause state; returns the new revision.
 * Subsequent seeks retain this speed. Invalid input returns zero and sets last error. */
uint64_t snow_recording_clip_set_speed(SnowRecordingClip* clip, uint32_t speed_percent);
/* Present video, silent animation or audio only at the current playhead. Volume is 0..200.
 * A presentation that requires missing video returns zero and sets last error. */
uint64_t snow_recording_clip_set_presentation(SnowRecordingClip* clip, uint32_t format,
                                              uint32_t volume_percent);
SnowRecordingClipFrame* snow_recording_clip_acquire(const SnowRecordingClip* clip,
                                                    SnowRecordingClipPreview* preview);
void snow_recording_clip_frame_destroy(SnowRecordingClipFrame* frame);
size_t snow_recording_clip_error(const SnowRecordingClip* clip, char* buffer, size_t capacity);
/* Preparation snapshots the effective output settings and retains the source. Plans can be
 * compared and destroyed on the UI thread. A started worker owns its snapshot. */
SnowRecordingClipExportPlan*
snow_recording_clip_prepare_export(const SnowRecordingClip* clip, uint64_t first, uint64_t end,
                                   const SnowRecordingClipExportOptions* options);
uint8_t snow_recording_clip_export_plan_reuses_source(const SnowRecordingClipExportPlan* plan);
uint8_t snow_recording_clip_export_plan_is_preset_upgrade(const SnowRecordingClipExportPlan* plan);
uint8_t snow_recording_clip_export_plan_matches(const SnowRecordingClipExportPlan* a,
                                                const SnowRecordingClipExportPlan* b);
/* Deliver a rendered file atomically, or report that the original can be reused.
 * When replace is 0, a concurrent writer at the destination wins. */
SnowRecordingClipExport*
snow_recording_clip_export_plan_deliver(const SnowRecordingClipExportPlan* plan,
                                        const char* destination, uint8_t replace);
/* Verify a preset upgrade's original. Null destination checks the source for Copy;
 * otherwise Save atomically publishes a copy of the verified file. */
SnowRecordingClipExport*
snow_recording_clip_export_plan_deliver_original(const SnowRecordingClipExportPlan* plan,
                                                 const char* destination);
void snow_recording_clip_export_plan_destroy(SnowRecordingClipExportPlan* plan);
uint32_t snow_recording_clip_export_poll(const SnowRecordingClipExport* task, float* percent);
/* A successful task returns an owned result that may outlive the task. */
SnowRecordingClipExportResult*
snow_recording_clip_export_result(const SnowRecordingClipExport* task);
uint8_t
snow_recording_clip_export_result_reuses_source(const SnowRecordingClipExportResult* result);
uint8_t snow_recording_clip_export_result_matches(const SnowRecordingClipExportResult* result,
                                                  const SnowRecordingClipExportPlan* plan);
void snow_recording_clip_export_result_destroy(SnowRecordingClipExportResult* result);
size_t snow_recording_clip_export_error(const SnowRecordingClipExport* task, char* buffer,
                                        size_t capacity);
/* Nonzero when the source changed or disappeared during an export. */
uint8_t snow_recording_clip_export_source_changed(const SnowRecordingClipExport* task);
void snow_recording_clip_export_cancel(SnowRecordingClipExport* task);
void snow_recording_clip_export_destroy(SnowRecordingClipExport* task);
typedef enum SnowRecordingState {
    SNOW_RECORDING_STATE_CREATED = 0,
    SNOW_RECORDING_STATE_RUNNING = 1,
    SNOW_RECORDING_STATE_PAUSED = 2,
    SNOW_RECORDING_STATE_STOPPED = 3,
} SnowRecordingState;

typedef enum SnowRecordingResult {
    SNOW_RECORDING_RESULT_OK = 0,
    SNOW_RECORDING_RESULT_INVALID_ARGUMENT = 1,
    SNOW_RECORDING_RESULT_INVALID_STATE = 2,
    SNOW_RECORDING_RESULT_CAPTURE_ERROR = 3,
    SNOW_RECORDING_RESULT_ENCODER_ERROR = 4,
    SNOW_RECORDING_RESULT_IO_ERROR = 5,
    SNOW_RECORDING_RESULT_CANCELED = 6,
    SNOW_RECORDING_RESULT_PERMISSION_DENIED = 7,
    SNOW_RECORDING_RESULT_UNSUPPORTED = 8,
    SNOW_RECORDING_RESULT_TARGET_UNAVAILABLE = 9,
    SNOW_RECORDING_RESULT_INTERNAL_ERROR = 255,
} SnowRecordingResult;

typedef enum SnowRecordingOutputFormat {
    SNOW_RECORDING_OUTPUT_FORMAT_MP4 = 0,
    SNOW_RECORDING_OUTPUT_FORMAT_GIF = 1,
    SNOW_RECORDING_OUTPUT_FORMAT_APNG = 2,
    SNOW_RECORDING_OUTPUT_FORMAT_WEBP = 3,
    SNOW_RECORDING_OUTPUT_FORMAT_M4A = 4,
} SnowRecordingOutputFormat;

typedef enum SnowCaptureVideoCodec {
    SNOW_CAPTURE_VIDEO_CODEC_H264 = 0,
    SNOW_CAPTURE_VIDEO_CODEC_H265 = 1,
} SnowCaptureVideoCodec;

typedef enum SnowCaptureVideoEncodingPreset {
    SNOW_CAPTURE_VIDEO_ENCODING_PRESET_ULTRAFAST = 0,
    SNOW_CAPTURE_VIDEO_ENCODING_PRESET_VERYFAST = 1,
    SNOW_CAPTURE_VIDEO_ENCODING_PRESET_MEDIUM = 2,
    SNOW_CAPTURE_VIDEO_ENCODING_PRESET_VERYSLOW = 3,
    SNOW_CAPTURE_VIDEO_ENCODING_PRESET_PLACEBO = 4,
} SnowCaptureVideoEncodingPreset;

typedef enum SnowCaptureEncoderPreference {
    SNOW_CAPTURE_ENCODER_PREFERENCE_SOFTWARE = 0,
    /* Applies to the selected video codec (H.264 or H.265). */
    SNOW_CAPTURE_ENCODER_PREFERENCE_HARDWARE = 1,
} SnowCaptureEncoderPreference;

#ifndef SNOW_CAPTURE_EXCLUSIONS_DEFINED
#define SNOW_CAPTURE_EXCLUSIONS_DEFINED
/* macOS WindowServer IDs / process IDs. Nonempty lists require non-null pointers.
 * Each list is limited to 4096 entries, copied and deduplicated during creation. */
typedef struct SnowCaptureExclusions {
    const uint32_t* windows;
    size_t window_count;
    const int32_t* processes;
    size_t process_count;
} SnowCaptureExclusions;
#endif

#define SNOW_CAPTURE_DIRECT_RECORDING_CONFIG_VERSION 30u

/* Strings are bounded UTF-8 key names, copied during session creation. */
typedef struct SnowCaptureKeyboardLabel {
    uint32_t key_code;
    const uint8_t* utf8;
    uint32_t utf8_len;
} SnowCaptureKeyboardLabel;

/* Separate MP4 and M4A tracks use speaker audio as the default when both sources are enabled. */
typedef enum SnowCaptureRecordingAudioMode {
    SNOW_CAPTURE_RECORDING_AUDIO_MIXED = 0,
    SNOW_CAPTURE_RECORDING_AUDIO_SEPARATE = 1
} SnowCaptureRecordingAudioMode;

typedef enum SnowRecordingMicrophoneNoiseReduction {
    SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_DISABLED = 0,
    SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_LOW = 1,
    SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_MEDIUM = 2,
    SNOW_RECORDING_MICROPHONE_NOISE_REDUCTION_HIGH = 3
} SnowRecordingMicrophoneNoiseReduction;

/* RGBA values use 0xRRGGBBAA packing. A zero alpha disables the effect. */
typedef struct SnowCaptureDirectRecordingConfig {
    uint32_t version;
    uint32_t struct_size;
    /* Desktop points on macOS; physical desktop pixels on Windows. */
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    /* Windows recording preference: attempt this backend first, retaining automatic fallback. */
    uint32_t capture_backend;
    const char* output_file_utf8;
    uint32_t output_format;
    uint32_t capture_fps;
    uint32_t output_fps;
    uint32_t maximum_width;
    uint32_t maximum_height;
    uint32_t codec;
    uint32_t preset;
    uint32_t encoder_preference;
    uint8_t enable_microphone;
    uint8_t enable_system_audio;
    uint8_t show_cursor;
    /* Set to 1 for an MP4 that may be upgraded in place. Publishes exclusively
       and makes its identity available through snow_recording_session_take_capture. */
    uint8_t retain_capture_identity;
    uint32_t mouse_trail_rgba;
    uint32_t mouse_click_rgba;
    uint8_t reserved[64];
    uint32_t show_keyboard;
    uint32_t keyboard_background_rgba;
    uint32_t keyboard_text_rgba;
    uint32_t keyboard_border_rgba;
    const SnowCaptureKeyboardLabel* keyboard_labels;
    uint32_t keyboard_label_count;
    /* Mouse trail lifetime in milliseconds (100..2000). */
    uint32_t mouse_trail_duration_ms;
    /* Keycap height in pixels (32..128). */
    uint32_t keyboard_size;
    /* 0 plays once, 1 loops infinitely. */
    uint32_t loop_animated_images;
    /* Fixed exclusion filters for this recording, including pauses. */
    SnowCaptureExclusions exclusions;
    /* Multiply highlight and independent mouse input keycaps. */
    uint32_t mouse_highlight_rgba;
    uint32_t record_mouse_clicks;
    /* Optional application font; strings are copied during configuration.
       Null family selects the system UI font. Weight uses OpenType values (1..999). */
    const char* keyboard_font_family_utf8;
    const char* keyboard_cjk_font_family_utf8;
    uint32_t keyboard_font_weight;
    /* MP4 quality, 0..100. */
    uint32_t quality;
    /* SnowCaptureRecordingAudioMode. */
    uint32_t audio_mode;
    /* Independent source gain in decibels (-24..24). */
    int32_t system_audio_gain_db;
    int32_t microphone_gain_db;
    /* Highlight radius in output pixels (8..128). */
    uint32_t mouse_highlight_radius;
    /* Retained camera source; null disables webcam. Shape: 0 square, 1 circle. */
    const SnowWebcam* webcam_source;
    uint32_t webcam_size;
    uint32_t webcam_shape;
    /* Preferred pixel distances from the region's left and bottom edges. */
    uint32_t webcam_offset_left;
    uint32_t webcam_offset_bottom;
    /* Vertical scroll labels, independent of clicks and keyboard. */
    uint32_t record_mouse_scrolling;
    /* Clockwise quarter-turns in bits 0..1, horizontal reflection
       before rotation in bit 2 (0..7). */
    uint32_t webcam_orientation;
    /* Keystroke category filters. Each is 0 or 1.
       Shortcut preservation is effective only while record_control_keys is enabled. */
    uint32_t record_number_keys;
    uint32_t record_letters_and_symbols;
    uint32_t record_control_keys;
    uint32_t preserve_keyboard_shortcuts;
    /* Follow the mouse within its monitor. 0 disables, 1 enables.
       The nominal source extent and encoded output size remain fixed. */
    uint32_t follow_mouse;
    /* Follow motion options, each 0 or 1. */
    uint32_t follow_mouse_smooth_movement;
    uint32_t follow_mouse_reduce_jitter;
    /* AAC target per track. 0 selects 160 kbps. */
    uint32_t audio_bitrate_kbps;
    /* Requested mouse effects samples per second, capped at 120.
       0 selects 60. Video frame rates may raise the effective rate. */
    uint32_t mouse_effects_fps;
    /* Follow entire displays when the initial selection exactly matches one
       monitor. 0 retains region following. */
    uint32_t follow_mouse_optimize_full_screen;
    /* SnowRecordingPlaybackOverlay. Nonzero publishes an exclusive intermediate
       MP4. The playback timer also reserves space above the keycaps. */
    uint32_t playback_overlay;
    /* Preserve the logical canvas for MP4 captures that may become animations. */
    uint32_t animation_source;
    /* Group consecutive printable keystrokes in one keycap (0 or 1). */
    uint32_t merge_consecutive_text;
    /* SnowRecordingMicrophoneNoiseReduction, applied after metering and before mixing. */
    uint32_t microphone_noise_reduction;
    /* Optional UTF-8 input ID, copied during creation. NULL or empty follows the default.
       An unavailable preferred input falls back only at startup. */
    const char* microphone_device_id_utf8;
    /* UTF-8 directory used only by hardware encoder probes. Null selects the host temporary
       directory. An empty or unusable path fails the probe without redirecting its files. */
    const char* temporary_directory_utf8;
} SnowCaptureDirectRecordingConfig;

#define SNOW_RECORDING_RENDER_PROGRESS_VERSION 2u

typedef enum SnowRecordingPlaybackOverlay {
    SNOW_RECORDING_PLAYBACK_OVERLAY_NONE = 0,
    SNOW_RECORDING_PLAYBACK_OVERLAY_PROGRESS_BAR = 1,
    SNOW_RECORDING_PLAYBACK_OVERLAY_PLAYBACK_TIME = 2,
} SnowRecordingPlaybackOverlay;

typedef enum SnowRecordingRenderState {
    SNOW_RECORDING_RENDER_STATE_RUNNING = 0,
    SNOW_RECORDING_RENDER_STATE_SUCCEEDED = 1,
    SNOW_RECORDING_RENDER_STATE_CANCELED = 2,
    SNOW_RECORDING_RENDER_STATE_FAILED = 3,
} SnowRecordingRenderState;

typedef enum SnowRecordingRenderStage {
    SNOW_RECORDING_RENDER_STAGE_PREPARE = 0,
    SNOW_RECORDING_RENDER_STAGE_RENDER = 1,
    SNOW_RECORDING_RENDER_STAGE_FINALIZE = 2,
} SnowRecordingRenderStage;

typedef struct SnowRecordingRenderProgress {
    uint32_t version;
    uint32_t struct_size;
    uint32_t state;
    uint32_t stage;
    float percent;
    uint64_t duration_ms;
} SnowRecordingRenderProgress;

/* After a successful stop, take ownership of the published MP4's identity once
 * for playback or a preset upgrade. Destroying the handle leaves the file untouched. */
SnowRecordingCapture* snow_recording_session_take_capture(SnowRecordingSession* session);
void snow_recording_capture_destroy(SnowRecordingCapture* capture);
/* These operations borrow the handle for this call. Retry an IO_ERROR with
 * the same capture so a replacement file cannot become the original. */
SnowRecordingClip* snow_recording_capture_open_clip(const SnowRecordingCapture* capture,
                                                    const SnowRecordingClipOptions* options);
SnowRecordingResult snow_recording_capture_prepare_export(
    const SnowRecordingCapture* published, const SnowRecordingClipOptions* capture,
    const char* destination, const SnowRecordingClipExportOptions* options,
    SnowRecordingSource** out_source);
/* Worker-only, no preview. Returns a null source when the finalized MP4 can be delivered
 * immediately. A retained source supports serial render attempts and stays playable on failure. */
SnowRecordingResult snow_recording_capture_prepare_mp4_upgrade(
    const SnowRecordingCapture* published, const SnowRecordingClipOptions* capture,
    uint32_t export_preset, SnowRecordingSource** out_source);
/* Worker-only. Verify the original at the retained MP4 upgrade's path. */
SnowRecordingResult snow_recording_source_verify_original(const SnowRecordingSource* source);
SnowRecordingResult snow_recording_source_render_start(SnowRecordingSource* source,
                                                       SnowRecordingRenderTask** out_task);
/* String getters return required bytes INCLUDING the terminator. A null buffer
 * with capacity zero queries size; a short buffer is terminated and not overrun. */
size_t snow_recording_source_path(const SnowRecordingSource* source, char* buffer, size_t capacity);
SnowRecordingResult snow_recording_source_discard(SnowRecordingSource* source);
/* Destroy preserves files. Call discard only for an intermediate after its task
 * is destroyed, following a successful export or an explicit user request. */
void snow_recording_source_destroy(SnowRecordingSource* source);
/* Initialize version/struct_size before polling. Poll is nonblocking and returns
 * the latest snapshot, without building an unbounded telemetry queue. */
SnowRecordingResult snow_recording_render_task_poll(const SnowRecordingRenderTask* task,
                                                    SnowRecordingRenderProgress* progress);
/* Cancellation synchronizes with publication and can wait for filesystem work.
 * Request it on a worker thread; continue polling asynchronously for teardown. */
SnowRecordingResult snow_recording_render_task_cancel(SnowRecordingRenderTask* task);
size_t snow_recording_render_task_error(const SnowRecordingRenderTask* task, char* buffer,
                                        size_t capacity);
/* Nonzero when the source changed or disappeared during an export. */
uint8_t snow_recording_render_task_source_changed(const SnowRecordingRenderTask* task);
/* Cancels and joins any remaining worker: dispose on a worker thread, or only
 * after observing terminal state. The GUI thread must never wait for rendering. */
void snow_recording_render_task_destroy(SnowRecordingRenderTask* task);

/* Worker-thread query. macOS region coordinates are points; output is pixels.
 * Uses the native recording display transform. M4A returns 0 x 0 without querying displays. */
int32_t snow_recording_region_output_dimensions(int32_t x, int32_t y, uint32_t width,
                                                uint32_t height, uint32_t maximum_width,
                                                uint32_t maximum_height, uint32_t format,
                                                uint32_t* output_width, uint32_t* output_height);

/* Pure output sizing. Zero maximums mean uncapped. Audio-only output has zero dimensions. */
int32_t snow_recording_output_dimensions(uint32_t width, uint32_t height, uint32_t maximum_width,
                                         uint32_t maximum_height, uint32_t format,
                                         uint32_t* output_width, uint32_t* output_height);

/* Apply once to the capture quality when an MP4 will be re-encoded on export. */
uint32_t snow_recording_reencode_source_quality(uint32_t quality);

SnowRecordingResult
snow_recording_session_create_direct(const SnowCaptureDirectRecordingConfig* config,
                                     SnowRecordingSession** out_session);
void snow_recording_session_destroy(SnowRecordingSession* session);
/* Obtain before start. The independently owned token may cancel a blocked
 * start from another thread without accessing or destroying the session. */
typedef struct SnowRecordingCancellation SnowRecordingCancellation;
SnowRecordingCancellation* snow_recording_session_cancellation(const SnowRecordingSession*);
void snow_recording_cancellation_cancel(const SnowRecordingCancellation*);
void snow_recording_cancellation_destroy(SnowRecordingCancellation*);

uint8_t snow_recording_session_start(SnowRecordingSession* session);
uint8_t snow_recording_session_pause(SnowRecordingSession* session);
uint8_t snow_recording_session_resume(SnowRecordingSession* session);
uint8_t snow_recording_session_state(const SnowRecordingSession* session,
                                     SnowRecordingState* out_state);
/* Nonblocking Stop admission. Freeze the media endpoint on the caller thread,
 * then call stop on a worker to wait for teardown. Idempotent. */
SnowRecordingResult snow_recording_session_request_stop(SnowRecordingSession* session);
SnowRecordingResult snow_recording_session_stop(SnowRecordingSession* session);
/* Disposable one-second native-GPU diagnostic using the regular direct recording
 * path. Publishes to the supplied path without overwriting, and returns OK only
 * if the complete GPU pipeline produced video. Set recover to 1 to disconnect
 * GPU capture and require successful software recovery; otherwise use 0.
 * Existing config layouts are unchanged. */
SnowRecordingResult snow_recording_gpu_probe(const SnowCaptureDirectRecordingConfig* config,
                                             uint32_t recover);
typedef enum SnowRecordingAudioSource {
    SNOW_RECORDING_AUDIO_SYSTEM = 0,
    SNOW_RECORDING_AUDIO_MICROPHONE = 1
} SnowRecordingAudioSource;
typedef enum SnowRecordingAudioSourceStatus {
    SNOW_RECORDING_AUDIO_DISABLED = 0,
    SNOW_RECORDING_AUDIO_STARTING = 1,
    SNOW_RECORDING_AUDIO_READY = 2,
    SNOW_RECORDING_AUDIO_RECONNECTING = 3,
    SNOW_RECORDING_AUDIO_UNAVAILABLE = 4,
    SNOW_RECORDING_AUDIO_PERMISSION_DENIED = 5,
    SNOW_RECORDING_AUDIO_STOPPED = 6
} SnowRecordingAudioSourceStatus;
typedef struct SnowRecordingAudioLevel {
    float peak;
    uint32_t clipped;
    uint32_t status;
    uint64_t age_ms;
} SnowRecordingAudioLevel;
typedef struct SnowRecordingAudioLevels {
    SnowRecordingAudioLevel system_audio;
    SnowRecordingAudioLevel microphone;
} SnowRecordingAudioLevels;
uint8_t snow_recording_session_set_audio_gain(SnowRecordingSession* session, uint32_t source,
                                              int32_t gain_db);
/* Bit 0 enables the system meter; bit 1 enables the microphone meter. */
uint8_t snow_recording_session_set_audio_metering(SnowRecordingSession* session,
                                                  uint32_t source_mask);
uint8_t snow_recording_session_take_audio_levels(const SnowRecordingSession* session,
                                                 SnowRecordingAudioLevels* levels);

typedef struct SnowRecordingAudioMonitorImpl SnowRecordingAudioMonitor;
/* Visits active capture inputs synchronously, without starting capture. Both strings
   are borrowed for the callback only. Call on a worker thread. */
typedef void (*SnowRecordingMicrophoneCallback)(void* context, const char* id_utf8,
                                                const char* name_utf8);
SnowRecordingResult snow_recording_enumerate_microphones(SnowRecordingMicrophoneCallback callback,
                                                         void* context);
/* Same input preference as recording. Returns before native acquisition finishes.
   Inspect source status for startup errors. */
SnowRecordingResult snow_recording_audio_monitor_create(uint32_t source, int32_t gain_db,
                                                        const char* microphone_device_id_utf8,
                                                        SnowRecordingAudioMonitor** monitor);
void snow_recording_audio_monitor_cancel(SnowRecordingAudioMonitor* monitor);
/* Joins acquisition/teardown; call on a worker thread. */
void snow_recording_audio_monitor_destroy(SnowRecordingAudioMonitor* monitor);
uint8_t snow_recording_audio_monitor_set_gain(SnowRecordingAudioMonitor* monitor, int32_t gain_db);
uint8_t snow_recording_audio_monitor_set_metering(SnowRecordingAudioMonitor* monitor,
                                                  uint8_t enabled);
uint8_t snow_recording_audio_monitor_take_levels(const SnowRecordingAudioMonitor* monitor,
                                                 SnowRecordingAudioLevels* levels);

typedef struct SnowRecordingExclusionStatus {
    uint64_t requested_generation;
    uint64_t applied_generation;
    /* 0: ready; 1: pending; 2: failed. */
    uint32_t status;
} SnowRecordingExclusionStatus;

typedef struct SnowRecordingDesktopRect {
    double x;
    double y;
    double width;
    double height;
} SnowRecordingDesktopRect;

typedef struct SnowRecordingFollowSnapshot {
    uint64_t sequence;
    uint64_t sampled_at_us;
    uint64_t display_id;
    SnowRecordingDesktopRect display_bounds;
    SnowRecordingDesktopRect crop;
    double target_x;
    double target_y;
} SnowRecordingFollowSnapshot;
/* Last accepted follow frame, in desktop pixels on Windows and points on macOS.
 * display_id is the session's HMONITOR or CGDirectDisplayID. target is the latched
 * destination crop origin. Sample time is monotonic microseconds since session creation;
 * sequence orders accepted observations, including across asynchronous display handoffs.
 * Reusing a frame preserves its sample. Returns 0 without
 * modifying the output until a frame is available. Do not call concurrently with
 * session destruction, stop, or finalization. */
uint8_t snow_recording_session_follow_snapshot(const SnowRecordingSession* session,
                                               SnowRecordingFollowSnapshot* snapshot);

/* Copies all IDs immediately. Required windows must appear in the native content snapshot. */
uint8_t snow_recording_session_request_exclusions(SnowRecordingSession* session,
                                                  const SnowCaptureExclusions* exclusions,
                                                  const uint32_t* required_windows,
                                                  uint32_t required_count, uint64_t* generation);
uint8_t snow_recording_session_exclusion_status(const SnowRecordingSession* session,
                                                SnowRecordingExclusionStatus* status);

const char* snow_recording_last_error_message(void);
typedef enum SnowRecordingAudioInputIssue {
    SNOW_RECORDING_AUDIO_INPUT_OK = 0,
    SNOW_RECORDING_AUDIO_INPUT_PERMISSION_DENIED = 1,
    SNOW_RECORDING_AUDIO_INPUT_UNAVAILABLE = 2,
    SNOW_RECORDING_AUDIO_INPUT_TIMED_OUT = 3
} SnowRecordingAudioInputIssue;
typedef struct SnowRecordingAudioInputError {
    uint32_t system;
    uint32_t microphone;
    const char* saved_file_utf8;
} SnowRecordingAudioInputError;
/* Available for audio input failures on the calling thread. The saved path can be empty. */
uint8_t snow_recording_last_audio_input_error(SnowRecordingAudioInputError* out);
typedef enum SnowRecordingErrorStatus {
    SNOW_RECORDING_ERROR_OTHER = 0,
    SNOW_RECORDING_ERROR_FIRST_FRAME_TIMEOUT = 1,
    SNOW_RECORDING_ERROR_BLOCKING_FIRST_FRAME_TIMEOUT = 2
} SnowRecordingErrorStatus;
SnowRecordingErrorStatus snow_recording_last_error_status(void);
#ifdef __cplusplus
}
#endif
