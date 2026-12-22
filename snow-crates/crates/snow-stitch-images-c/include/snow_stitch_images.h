#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SnowStitchSessionImpl SnowStitchSession;
typedef struct SnowStitchSnapshotImpl SnowStitchSnapshot;
typedef struct SnowStitchOwnedImageImpl SnowStitchOwnedImage;

#if defined(SNOW_STITCH_PERF_INSTRUMENTATION)
typedef enum SnowStitchPerfStage {
    SNOW_STITCH_PERF_FRAME_FREEZE = 0,
    SNOW_STITCH_PERF_DUPLICATE_CHECK = 1,
    SNOW_STITCH_PERF_REFERENCE_PREPARATION = 2,
    SNOW_STITCH_PERF_GRAYSCALE = 3,
    SNOW_STITCH_PERF_SIMILARITY_MAPS = 4,
    SNOW_STITCH_PERF_FEATURE_EXTRACTION = 5,
    SNOW_STITCH_PERF_DESCRIPTOR_MATCHING = 6,
    SNOW_STITCH_PERF_CANDIDATE_SCORING = 7,
    SNOW_STITCH_PERF_REFINEMENT = 8,
    SNOW_STITCH_PERF_CANVAS_COMPOSITION = 9,
    SNOW_STITCH_PERF_PIXEL_REGISTRATION = 10,
    SNOW_STITCH_PERF_PREVIEW_SCALING = 11,
    SNOW_STITCH_PERF_PUSH_TOTAL = 12,
    SNOW_STITCH_PERF_INITIALIZATION = 13,
    SNOW_STITCH_PERF_STAGE_COUNT = 14,
} SnowStitchPerfStage;
typedef struct SnowStitchPerfSnapshot {
    uint64_t elapsed_ns[SNOW_STITCH_PERF_STAGE_COUNT];
    uint64_t calls[SNOW_STITCH_PERF_STAGE_COUNT];
} SnowStitchPerfSnapshot;
/* Reset/read the calling thread only. Read preserves the counters. */
void snow_stitch_perf_reset_thread(void);
uint8_t snow_stitch_perf_read_thread(SnowStitchPerfSnapshot* output, size_t output_size);
#endif

typedef enum SnowStitchFrameEvent {
    SNOW_STITCH_FRAME_EVENT_INITIAL = 0,
    SNOW_STITCH_FRAME_EVENT_EXTENDED_TOP = 1,
    SNOW_STITCH_FRAME_EVENT_EXTENDED_BOTTOM = 2,
    SNOW_STITCH_FRAME_EVENT_COVERED = 3,
    SNOW_STITCH_FRAME_EVENT_DUPLICATE = 4,
    SNOW_STITCH_FRAME_EVENT_UNMATCHED = 5,
    SNOW_STITCH_FRAME_EVENT_EXTENDED_LEFT = 6,
    SNOW_STITCH_FRAME_EVENT_EXTENDED_RIGHT = 7,
} SnowStitchFrameEvent;

typedef enum SnowStitchAxis {
    SNOW_STITCH_AXIS_VERTICAL = 0,
    SNOW_STITCH_AXIS_HORIZONTAL = 1,
} SnowStitchAxis;

typedef enum SnowStitchUnmatchedReason {
    SNOW_STITCH_UNMATCHED_REASON_NONE = 0,
    SNOW_STITCH_UNMATCHED_REASON_LOW_INFORMATION = 2,
    SNOW_STITCH_UNMATCHED_REASON_AMBIGUOUS = 3,
    SNOW_STITCH_UNMATCHED_REASON_VERIFICATION_FAILED = 5,
} SnowStitchUnmatchedReason;

typedef enum SnowStitchErrorKind {
    SNOW_STITCH_ERROR_OTHER = 0,
    SNOW_STITCH_ERROR_OUTPUT_TOO_LARGE = 1
} SnowStitchErrorKind;

typedef struct SnowStitchConfig {
    uint32_t struct_size;
    uint32_t axis;
    /* Inclusive limit on the total stitched pixel count. */
    uint64_t max_output_pixels;
} SnowStitchConfig;

/* Verified shifts report motion confidence and the covered fraction of the
 * verification grid. Only feature scoring populates second_score, inlier_ratio
 * and feature_support. Those fields are zero on both pixel verification paths. */
typedef struct SnowStitchMatchMetrics {
    float score;
    float second_score;
    float content_coverage;
    float inlier_ratio;
    uint32_t feature_support;
    uint32_t reference_count;
} SnowStitchMatchMetrics;

typedef struct SnowStitchFrameOutcome {
    SnowStitchFrameEvent event;
    SnowStitchUnmatchedReason unmatched_reason;
    SnowStitchMatchMetrics metrics;
    uint32_t added_rows;
    uint32_t output_width;
    uint32_t output_height;
    /* Full edge band rewritten by this frame, including splice overlap. */
    uint32_t delta_top;
    uint32_t delta_rows;
} SnowStitchFrameOutcome;

typedef struct SnowStitchImageInfo {
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    const uint8_t* rgba_bytes;
    size_t rgba_len;
} SnowStitchImageInfo;

uint8_t snow_stitch_config_default(SnowStitchConfig* out_config);
SnowStitchSession* snow_stitch_session_create(const SnowStitchConfig* config);
void snow_stitch_session_destroy(SnowStitchSession* session);
uint8_t snow_stitch_session_reset(SnowStitchSession* session);
/* Retains tightly packed immutable RGBA pixels without copying. A non-NULL
 * callback transfers context even on failure. It runs exactly once after the
 * last input lease, possibly on another thread. Pixels must remain immutable
 * until that call. A NULL callback rejects the call without taking context.
 * On success, out_viewport_start (when non-NULL) receives the last
 * verified viewport start in stitched-image pixels (y vertically, x horizontally).
 * A prepend rebases it to zero. Duplicate and unmatched frames retain the previous
 * position. The optional out_viewport_start is left untouched on failure. */
uint8_t snow_stitch_session_push_external_rgba_with_viewport(
    SnowStitchSession* session, uint32_t width, uint32_t height, const uint8_t* rgba_bytes,
    size_t rgba_len, void (*release)(void*), void* context, SnowStitchFrameOutcome* out_outcome,
    uint32_t* out_viewport_start);
SnowStitchOwnedImage* snow_stitch_session_materialize_axis(const SnowStitchSession* session,
                                                           uint32_t start, uint32_t end);
SnowStitchOwnedImage* snow_stitch_session_render_scaled_axis(const SnowStitchSession* session,
                                                             uint32_t start, uint32_t span,
                                                             uint32_t width, uint32_t height);
SnowStitchSnapshot* snow_stitch_session_snapshot_axis(const SnowStitchSession* session,
                                                      uint32_t start, uint32_t end);

/* Snapshots share immutable canvas tiles and outlive their session.
 * Only materialization copies the full raster. */
void snow_stitch_snapshot_destroy(SnowStitchSnapshot* snapshot);
uint8_t snow_stitch_snapshot_info(const SnowStitchSnapshot* snapshot,
                                  SnowStitchImageInfo* out_info);
/* Copies tightly packed RGBA rows into a caller-owned strided destination. */
uint8_t snow_stitch_snapshot_copy_rows(const SnowStitchSnapshot* snapshot, uint32_t top,
                                       uint32_t rows, size_t destination_stride,
                                       uint8_t* destination, size_t destination_len);
/* On success, writes 1 if every selected alpha byte is 255, otherwise 0.
 * A failed query returns 0 and leaves out_opaque unchanged. */
uint8_t snow_stitch_snapshot_rows_opaque(const SnowStitchSnapshot* snapshot, uint32_t top,
                                         uint32_t rows, uint8_t* out_opaque);
SnowStitchOwnedImage* snow_stitch_snapshot_materialize(const SnowStitchSnapshot* snapshot);

uint8_t snow_stitch_owned_image_info(const SnowStitchOwnedImage* image,
                                     SnowStitchImageInfo* out_info);
/* Invalidates the pixel pointer returned by snow_stitch_owned_image_info. */
void snow_stitch_owned_image_destroy(SnowStitchOwnedImage* image);

const char* snow_stitch_last_error_message(void);
/* Read on the same thread immediately after a failed call. */
SnowStitchErrorKind snow_stitch_last_error_kind(void);

#ifdef __cplusplus
}
#endif
