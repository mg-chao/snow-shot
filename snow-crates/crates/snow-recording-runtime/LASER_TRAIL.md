# Direct recording laser trail

Live preview, direct recording and editable playback share the laser renderer in
`snow-recording-effects/src/laser_trail.rs`. It keeps smoothed points in their
original coordinates and caches their output positions for drawing. Panning or
resizing reprojects the desktop path, including turns outside the old crop.

Editable recordings write the initial viewport and every geometry
change independently of mouse movement. This anchors click rings even before the
first pointer sample. Starting with input store version 6, fixed capture regions
write pointer positions inside the crop and the intersections of sampled trail
segments with the crop boundary. Each crossing keeps its interpolated observation
time. Follow-mouse recordings keep desktop positions so a later pan can reveal
the trail. Versions 1–4 keep their canvas coordinates, fixed gain per movement and
original sampling cadence.

The reference is Excalidraw's `packages/excalidraw/laser-trails.ts`,
`animated-trail.ts`, and `@excalidraw/laser-pointer` 1.3.1. Quality priorities are
visual fidelity, bounded rendering cost, then maintainability.

| Rule | Observable contract | Deterministic verification |
| --- | --- | --- |
| R1 | A first stationary observation produces no dot or animation requests. | `initial_and_repeated_stationary_observations_do_not_animate` |
| R2 | Desktop smoothing follows elapsed observation time. The radius reaches 2 output pixels and decays quadratically over the configured 100–2000 ms lifetime (default 500 ms). | `trail_head_tracks_the_same_motion_at_preview_and_recording_sample_rates`, `width_depends_only_on_observation_age`, `two_second_turn_survives_at_each_sample_and_frame_rate` |
| R3 | Raw duplicate observations do not refresh the trail, including cached frames after expiry. The last visible overlay receives a clean successor frame before scheduling stops. | `stationary_tail_shrinks_expires_and_emits_a_final_clean_frame`, `overlay_scheduler_stays_active_for_trail_and_click_decay` |
| R4 | Downscaling preserves distinct raw movements and fractional geometry. Missing samples and sampling overflow break the path. Crossing the crop edge preserves the sampled route and its age. | `downscaling_keeps_distinct_raw_movements_and_subpixel_streamlining`, `invisible_cursor_breaks_path_without_erasing_the_fading_tail`, `desktop_trail_retains_the_offscreen_turn_in_live_and_editable_frames` |
| R5 | Antialiased joins and crossings blend the chosen RGBA color once per pixel. Disabled color is a no-op. | `antialiased_crossings_blend_user_opacity_once_and_clear_scratch`, `coverage_union_is_invariant_under_repeated_spans`, `disabled_color_is_noop_and_clear_resets_observations` |
| R6 | History covers the observation window plus one predecessor. Each millisecond holds up to eight distinct movements. Overflow restarts the stroke at the latest raw position. Older timestamps are ignored once a newer observation arrives. | `overflowing_one_timestamp_preserves_older_geometry_and_breaks_the_gap`, `history_stays_ordered_and_bounded_under_repeated_and_regressing_timestamps`, `delayed_desktop_samples_render_the_same_after_an_intermediate_cleanup_frame` |

The renderer uses midpoint quadratic centerlines with rounded variable-radius spans.
Width scales by `1 - (age / lifetime)^2`. At the default lifetime, 75% of the
width remains at 250 ms, 36% at 400 ms, and zero at 500 ms. The predecessor
allows the zero-width endpoint to move between samples as the time window advances.
Only incoming observations prune history. Rendering selects the visible suffix,
so a late sample produces the same geometry after a skipped or a rendered frame.

Desktop smoothing uses the gain `dt / (dt + 2/3 ms)`. This preserves a gain of
0.6 at 1 ms and keeps the head close to the pointer when recording polls at 60 Hz.
Reports with the same millisecond timestamp share the preceding filter anchor.

Drawing checks the projected control points at their original timestamps. A run can
use one straight span when every control lies within 0.35 output pixels per axis of
its time-interpolated position. Each check covers up to 32 sample intervals and each
merged span covers at most one eighth of the lifetime to preserve the width gradient.
Turns, reversals and speed changes outside this tolerance keep their curve geometry.

Dense rendering uses one byte per output pixel (about 7.9 MiB at 4K),
plus an index per touched pixel. Sparse rendering allocates coverage in touched
128 × 128 tiles and reuses each tile’s local pixel indices. Only touched coverage is
cleared, and fully covered or uncovered pixels avoid a square root. At a stationary
cursor, animation scheduling ends after the final cleanup frame.

Run the trail tests from `snow-crates` with the repository toolchain and FFmpeg:

```sh
cargo test -p snow-recording-effects --lib laser_trail::tests
cargo test -p snow-recording-runtime --lib desktop_trail
```

Run the Release comparison from the Windows repository root:

```powershell
./scripts/run-recording-laser-perf.ps1 -PreviewDirectory build/windows-msvc-performance/perf/recording-laser
```

The benchmark reports p50/p95 dense overlay drawing time for 1080p and 4K desktop trajectories. It
compares the old 350 ms stamped-circle effect with the default 500 ms trail.
The `2s-60hz`, `2s-120hz`, and `2s-1000hz` rows measure the same two-second
path with different pointer sampling rates.
It excludes capture, frame resizing/copying, and encoding. PPM outputs cover fresh,
decaying, and expired geometry. Runtime acceptance beyond these synthetic checks
is inspection of a recorded clip on the target display/capture backend.
