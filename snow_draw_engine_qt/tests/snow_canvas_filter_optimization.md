# Snow Shot canvas filter performance

The product baseline is `1b46de82a`. Measurements use the repository's
`snow-shot-macos-arm64-performance` preset with Apple M4, 16 GiB RAM, macOS
27.2.1, Xcode 27.2, shared Qt 6.12.0, Release, ThinLTO, and the Qt offscreen
platform. The comparison covers software rasterization on this host.

## From input to pixels

The screenshot toolbar selects Rectangle Filter, Pen Filter, the erasers, or
Auto Filter. Its style controls supply type, strength, opacity, and pen width.
The overlay command workflow forwards changes to the canvas presenter. Pinned
editing and Image Editing drive the same widget and runtime, including
selected-element style previews and committed changes. Rectangle and pen family
defaults are kept separately. [Toolbar](../../snow_shot/src/presentation/tools/screenshottoolpalette.cpp),
[overlay commands](../../snow_shot/src/presentation/tools/screenshottoolcommandworkflow.cpp),
[pinned editing](../../snow_shot/src/presentation/pinned/screenshotpinnededitcontroller.cpp),
[defaults](../../snow_shot/src/presentation/core/screenshotcanvastoolstyles.cpp).

`SnowCanvasWidget` maps mouse/tablet input to viewport commands. The C ABI
enters the Rust editor, which converts view coordinates to canvas coordinates.
Rectangle tools publish drag geometry and commit a document transaction on
release. Pen tools stream simplified point tails, commit a final simplified
polyline, and share the same machinery with Brush Eraser. Auto Filter detects
regions against the captured source asynchronously, checks the canvas
generation, and publishes the region record. Its pen/eraser gesture fills or
removes eligible regions, producing ordinary rectangle filter items with a
separate normalized source order. [Widget](../src/widget/snow_canvas_widget.cpp),
[viewport commands](../src/core/snow_canvas_commands.cpp),
[rectangle creation](../crates/snow-draw-engine-editor/src/creation_workflow.rs),
[pen creation](../crates/snow-draw-engine-editor/src/pen_filter_workflow.rs),
[Auto Filter detection](../../snow_shot/src/presentation/tools/screenshotautofiltercontroller.cpp),
[Auto Filter gestures](../crates/snow-draw-engine-editor/src/auto_filter_workflow.rs),
[document ordering](../crates/snow-draw-engine-document/src/auto_filter.rs).

Rust turns committed and preview items into an ordered scene and emits dirty
rectangles, source-pass runs, and geometry changes. The C ABI transports those
changes, including replacement or append patches for a pen stroke. The Qt
display cache syncs them before the widget invalidates affected source tiles
and requests a coalesced repaint. The live renderer splits exposure into
physical tiles, expands work for sampling halos, replays lower-z content, and
builds rectangle coverage or retrieves pen-mask tiles. Consecutive equivalent
effects can share one source snapshot and dispatch. A drawing or source-pass
boundary can change the backdrop sampled by the next filter. Editor outlines
and handles are painted after document content. [Scene conversion](../crates/snow-draw-engine-scene/src/item_conversions.rs),
[scene patch builder](../crates/snow-draw-engine-scene/src/lib.rs),
[ABI payload](../crates/snow-draw-engine-c/src/abi/convert/patch_payloads.rs),
[display cache](../src/rendering/snow_canvas_display_cache.cpp),
[render plan and compositor](../src/rendering/snow_canvas_renderer.cpp),
[pen-mask atlas](../src/rendering/snow_canvas_pen_mask_atlas.cpp).

### Partial repaints

Scene patches describe changed output pixels. Rust propagates removed content
through the old render plan and added content through the new one. Filters in
one pass read the same input, so only later passes can spread a filter edit.
Both Qt viewports consume these rectangles directly. The engine uses a
[conservative sampling radius](../crates/snow-draw-engine-display/src/lib.rs)
because it does not know the device pixel ratio. The [reference scene tests](snow_canvas_reference_scene_tests.cpp)
check that radius against the Qt kernels at multiple zoom levels and device scales.

Host backdrops and Spotlight enter the scene before annotations. Qt propagates
these changes through the [active display's filter passes](../src/rendering/snow_canvas_damage.cpp).
Changes to original image pixels also affect magnifiers that sample them.
The renderer works backwards from the exposed area to find the input pixels
needed to redraw it. Those extra inputs do not enlarge the requested repaint.

### Filter semantics

| ABI type | Pixel operation and coverage |
| --- | --- |
| 0 Mosaic | Takes one pixel sample per grid-aligned physical block. Mask or opacity limits replacement. The grid follows the canvas origin across tiles. |
| 1 Gaussian Blur | Resolves a physical blur plan from sigma, zoom, and DPR. Higher strengths downsample, run separable box passes, then reconstruct bilinearly with coverage. Small strengths can run at full resolution. |
| 2 Grayscale | Computes fixed-point luminance from premultiplied RGB. The toolbar treats the color transform as full strength and uses item opacity for coverage. |
| 3 Inversion | Computes alpha minus each premultiplied color component, using opacity for coverage. |
| 4 Emboss | Compares diagonal neighbors at the resolved sampling radius and uses strength and source alpha to form the embossed grayscale result. |
| 5 Smart Erase | Rectangle or pen geometry produces an active/pending preview. A coordinator reconstructs a bounded patch from pristine donors and publishes it asynchronously. Later filters can read the completed patch. Export freezes the applicable Smart Erase snapshot or prepares it against the export donors. |
| 6 Brightness | Applies a fixed-point black/white adjustment relative to alpha. Midpoint strength is identity. The transform has scalar, AVX2 and NEON paths. |
| 7 Restore Background | Rectangle Eraser and Brush Eraser copy or blend pristine background pixels at their chronological position. They preserve transparency and use rectangle coverage or the pen-mask atlas. Later filters can sample the restored pixels. |

The effect table follows the [public enum](../include/snow_draw_engine_qt/snow_canvas_types.h)
and [ABI enum](../crates/snow-draw-engine-c/include/snow_draw_engine.h).
Implementation details are in the [ordinary kernels](../src/rendering/snow_canvas_filter_render.cpp),
[Smart Erase coordinator](../src/rendering/snow_canvas_smart_erase.cpp),
[reconstruction algorithm](../src/rendering/snow_canvas_smart_erase_algorithm.cpp),
and [background restoration](../src/rendering/snow_canvas_background_restore.cpp).
Spotlight is a scene backdrop with cutouts and can feed a later filter.
Magnifier is a separate sampling item. Snow Shot's selection frosted-glass
and OCR blur are host effects. The OCR and skin code can call shared region
kernels. [Spotlight](../src/rendering/snow_canvas_spotlight_renderer.cpp),
[Magnifier](../src/rendering/snow_canvas_magnifier_renderer.cpp),
[selection rendering](../../snow_shot/src/presentation/overlay/screenshotcanvasrenderer.cpp),
[OCR effects](../../snow_shot/src/presentation/ocr/screenshotocrvisuals.cpp),
[region API](../src/rendering/snow_canvas_region_filter.cpp).

### Pinned display and export

A materialized pinned image or Image Editing surface supplies a reference
canvas rectangle and source pixel density. `SnowCanvasReferenceScene` owns a
fixed-grid viewport and a composited image. Adding the first filter or removing
the last switches between direct painting and the reference image. The entire
displayed image can change, including distant background pixels. Between
switches the compositor maps changed source pixels to the view with a margin
for interpolation. Content revisions, backdrop changes, and grid changes drive rebuilds.
Pins without a materialized reference use the regular viewport path where
applicable. Selection, spotlight outside the image, and other live presentation
areas still use viewport coordinates. [Pinned reference provider](../../snow_shot/src/presentation/overlay/screenshotcanvasrenderer.cpp),
[Image Editing reference](../../snow_shot/src/presentation/imageediting/imageeditingcanvas.cpp),
[fixed-grid compositor](../src/rendering/snow_canvas_reference_scene.cpp).

Capture export uses the virtual selection and its source coverage. Sparse
selection tiles preserve sampling in full-frame coordinates across discarded
gaps. Pinned export captures the document session, transformed source,
appearance and Smart Erase state. The export runtime restores the document,
prepares the export viewport and background at the requested scale, and uses
the shared scene compositor. Decorations and Snow Shot's result composition
follow, then the requested image or clipboard encoding. [Selection export](../../snow_shot/src/presentation/services/screenshotexportservice.cpp),
[pinned snapshot](../../snow_shot/src/presentation/pinned/screenshotpinnedwindow.cpp),
[pinned export](../../snow_shot/src/presentation/services/screenshotexportpinnedsource.cpp),
[runtime export](../src/rendering/snow_canvas_export.cpp).

## Reproducing the measurements

Run these commands from the repository root after installing the macOS build
prerequisites. The patch is generated from the benchmark sources and their
target settings. The detached worktree builds those benchmarks against the
baseline product code.

```sh
baseline=1b46de82a
preset=snow-shot-macos-arm64-performance
round_dir="$PWD/build/filter-rounds"
baseline_tree="$round_dir/baseline-src"
benchmark="build/$preset/snow_draw_engine_qt/snow-canvas-filter-benchmark"
mkdir -p "$round_dir/bin"
git diff --binary "$baseline" -- \
  snow_draw_engine_qt/CMakeLists.txt \
  snow_draw_engine_qt/tests/snow_canvas_eraser_benchmark.cpp \
  snow_draw_engine_qt/tests/snow_canvas_filter_benchmark.cpp \
  snow_draw_engine_qt/tests/snow_canvas_pen_filter_pipeline_benchmark.cpp \
  snow_draw_engine_qt/tests/snow_canvas_smart_erase_benchmark.cpp \
  > "$round_dir/instrumentation.patch"
git worktree add --detach "$baseline_tree" "$baseline"
git -C "$baseline_tree" apply "$round_dir/instrumentation.patch"
(
  cd "$baseline_tree"
  git submodule update --init --recursive
  scripts/bootstrap-macos.sh "$preset"
  scripts/build.sh "$preset" --target snow-canvas-filter-benchmark
  cp "$benchmark" "$round_dir/bin/original"
)
scripts/bootstrap-macos.sh "$preset"
scripts/build.sh "$preset" --target snow-canvas-filter-benchmark
cp "$benchmark" "$round_dir/bin/candidate"
python3 snow_draw_engine_qt/scripts/compare_filter_rounds.py \
  "$round_dir/bin/original" --candidate "$round_dir/bin/candidate" \
  --output "$round_dir/comparison" --warmup 6 --iterations 25 --repetitions 5 --images
```

Use `--scenario '<glob>'` to select cases. The initial catalog has 94
scenarios. It includes isolated kernels and masked effects, sparse and dense
scene paints, cold and warm source caches, fractional DPR, pen appends, widget
pointer moves and paints, fixed-grid pinned rebuild and zoom, and runtime
export. Smart Erase workflow times measure completed-patch presentation, with
reconstruction timed separately using the dedicated benchmark.

The Smart Erase reconstruction runs used one process per fixture, with two
warmups and five measured iterations per process.

Each process reports p50 and p95 render time, the process RSS high-water mark,
RSS and physical footprint while the output and caches remain alive,
and renderer allocation/cache counters where available. Inputs and Qt also
contribute to RSS and footprint. Compare memory within a fixture and platform.
The script takes medians across processes and reports the median paired p50
improvement. It reverses comparison order every other pair and compares
hashes of the premultiplied output. Format 3 checks both frame states in the
alternating drag and zoom workflows. The optional PNG shows the final timed
frame. The archived executables, instrumentation patch, raw timing and
memory samples, test logs, and PNGs from this run are under
`build/filter-rounds`.

## Rounds

Each row reports an incremental comparison against the last retained build.
Times are p50 milliseconds, and memory is peak/retained process RSS in MiB.
The raw CSV includes p95, footprint, and individual repetitions.

| Round | Experiment and decision | Example time before → after | Peak/retained MiB before → after | Validation and finding |
| --- | --- | --- | --- | --- |
| 1 | Kept NEON vertical Gaussian box passes. Full-resolution low-strength blur was the slowest ordinary kernel. Widen 8-bit channels to rolling 16-bit sums within a bounded stack band, keeping the original reciprocal and rounding. | Very low 1080p Gaussian 8.008 → 4.662, mixed-strength scene 6.281 → 5.452 | Very low 61.42/47.34 → 60.91/46.84 | 5/5 faster for both, all 13 checksums exact. Gaussian, export, SIMD and worker-safety tests passed. Full-strength blur spends more time in reconstruction than in the reduced box passes. |
| 2 | Kept invalidation of a pin's pristine eraser cache when its original background changes. Old generations had accumulated up to the global cache limit. Document-only edits still reuse the cache. | Pinned erasers 1.195 → 1.181 | 108.59/101.09 → 46.14/41.14 | All five checksums exact. Reference and eraser tests passed, including successive source replacements. The gain is memory, with steady render timing. |
| 3 | Kept eight-byte coverage tests in Alpha8 mask scanning. The full mosaic trace spent about 2.13 ms finding runs across an almost fully covered mask. Kept exact spans, counts and occupied blocks for sparse dispatch. | Full 1080p mosaic 3.941 → 1.986, live mosaic 1.293 → 1.081, export mosaic 0.821 → 0.578 | Full mosaic 50.31/50.31 → 50.30/50.30 | 5/5 faster on all three. All 14 checksums exact. Six render, damage, outline, reference, eraser and export tests passed. Geometry creation and compositing account for more of the remaining mask time. |
| 4 | Kept clearing only the exposed area outside the pixels overwritten by pinned reference presentation. The image already replaces pixels inside its bounds, including transparent ones. | Pinned Gaussian 0.726 → 0.695, mixed zoom 0.311 → 0.278 | Mixed zoom 44.72/44.02 → 44.66/44.02 | Pinned Gaussian and five other ordinary pinned cases improved in 5/5 pairs. Zoom was noisier at 3/5. All 11 checksums exact, and the reference, eraser, and spotlight tests passed. |
| 5 | Kept packed-byte NEON Gaussian interpolation. Full 1080p Gaussian spent about 0.69 ms on reconstruction at baseline. The revised kernel uses two 16-bit widening multiplies per group and preserves endpoint and rounding behavior. | High 1080p Gaussian 0.419 → 0.267, one-thread Gaussian 1.356 → 0.535, full scene 1.530 → 1.389 | Full scene 48.06/48.06 → 48.06/48.06 | 5/5 faster for the three examples. Force-scalar was flat. All 11 checksums exact, and four filter, SIMD, reference and export tests passed. Opacity blending still has a separate cost. |
| 6 | Kept packed-byte NEON opacity blending. The previous path unpacked and repacked each channel as 32-bit lanes. The new path shares exact rounded 16-bit arithmetic between masked color and Gaussian. | Masked grayscale 0.494 → 0.309, masked inversion 0.384 → 0.217, full Gaussian scene 1.391 → 1.168 | Full Gaussian 48.09/48.09 → 48.11/48.11 | All 12 workloads were faster in 5/5 pairs and checksum-exact. Five filter, alpha, SIMD, reference and export tests passed. RSS was effectively flat. |
| 7 | Kept clamp-free Emboss sampling in the interior of a row, with the same clamped samples on its edges. Emboss was the slowest ordinary 4K kernel and still cost about 2.82 ms in the 1080p scene. | 4K kernel 4.784 → 4.336, one-thread 1080p 3.359 → 2.684, full scene 2.818 → 2.680 | 4K 149.62/117.98 → 149.61/117.97 | All 11 checksums exact and four filter, SIMD, reference and export tests passed. The small pen append was 1.6% slower, about 0.002 ms. The changes were confined to dense row loops. |
| 8 | Kept copying the first cached source once on a hit. The old path initialized the backdrop, copied the cached source, then copied that same source again at its pass boundary. Later source passes keep their own lookups. | Warm 1080p renderer 2.101 → 2.018, live Gaussian about 12% faster | Warm renderer 46.03/46.03 → 46.06/46.06 | All 12 checksums exact and six retained-render, sparse, reference, eraser and spotlight tests passed. Cache residency was stable. The Smart Erase paint control varied by about 0.0002 ms. |
| 9 | Kept replaying a single uniformly upscaled export source directly into the scene scratch at an integral viewport size. The standard path covers prepared, clipped, anisotropic and multiple sources, Smart Erase, and background restoration. | Scaled mixed export 4.103 → 3.467 | 58.52/41.64 → 52.83/41.58 | 5/5 faster, all 10 checksums exact, and five focused suites passed. A fractional-origin test compared transparent backdrops to a prepared raster at 1.25×, 1.5×, and 2×. |
| 10 | Kept moving the Smart Erase patch-search rejection threshold into sum units. The medium fixture spent about 143 ms in candidate search. This removes division from partial-candidate comparisons while preserving slack and the original final cost. | Medium texture 204.178 → 201.988, long pen 181.985 → 179.548, 4K text control 2.264 → 2.274 | Medium 80.72/50.09 → 80.63/50.02 | Textured cases were faster in 5/5, 5/5 and 4/5 pairs. All four patch hashes and composed PNGs matched byte for byte. Both Smart Erase suites passed, including exhaustive-versus-bounded scoring. Search remains the dominant stage. |
| 11 | Kept NEON horizontal Gaussian box passes. After round 1 the complementary scalar pass still carried much of the small-sigma cost. Each vector holds a pixel's four rolling channel sums. | Very low 1080p 4.665 → 2.193, low 1080p 0.881 → 0.652, mixed scene about 19% faster | Very low 60.97/46.88 → 61.48/46.91 | 5/5 faster on each example. All 14 checksums exact, and eight targeted suites passed. Force-scalar was flat. |
| 12 | Kept direct block rendering for a single device-aligned mosaic rectangle at integer DPR. A one-pixel Qt raster probe preserves translucent mask opacity. Rotated, grouped, fractional-DPR and pen scenes keep their existing coverage paths. | Full mosaic 1.906 → 1.354, local 4K 0.140 → 0.082, dirty 64 px 0.0123 → 0.0070 | Full mosaic 50.38/50.38 → 48.06/48.06 | 5/5 faster for each example. All 13 checksums exact. The dirty-region test now checks zero mask pixels and the same effect bounds. Filter, sparse, retained rendering, reference, eraser, and export coverage passed. |

## Final comparison

Five interleaved before/after process pairs per scenario used six warmups
and 25 measured frames each. All 94 final-frame checksums matched on every
run, and all 94 pairs of saved PNGs were byte-identical. The geometric mean
speedup across the 93 measurable cases was 1.40×. The identity Brightness
kernel takes less than 0.001 ms and was excluded from that calculation.
Seventy-five cases were faster in every pair.

| Scenario | p50 ms | p95 ms | Peak RSS MiB | Retained RSS MiB |
| --- | --- | --- | --- | --- |
| Very low 1080p Gaussian kernel | 7.995 → 2.172 | 8.121 → 2.341 | 61.45 → 61.47 | 47.38 → 46.88 |
| Full 1080p Gaussian scene | 1.559 → 1.163 | 1.621 → 1.224 | 48.17 → 48.09 | 48.17 → 48.09 |
| Eight mixed-strength Gaussian filters | 6.292 → 3.156 | 6.601 → 3.419 | 49.14 → 48.95 | 49.14 → 48.95 |
| Full 1080p mosaic scene | 3.873 → 1.366 | 4.026 → 1.409 | 50.42 → 48.05 | 50.42 → 48.05 |
| Warm 1080p scene with a retained source | 2.826 → 1.996 | 2.883 → 2.045 | 46.16 → 46.03 | 46.16 → 46.03 |
| Live Gaussian paint | 1.162 → 0.737 | 1.260 → 0.796 | 39.77 → 39.67 | 39.77 → 39.67 |
| Pinned Gaussian rebuild | 0.760 → 0.617 | 0.790 → 0.678 | 40.53 → 40.45 | 38.03 → 37.95 |
| Pinned erasers with source replacements | 1.173 → 0.885 | 1.263 → 0.984 | 108.63 → 46.02 | 101.13 → 41.02 |
| Scaled mixed-filter export | 4.076 → 3.369 | 4.241 → 3.553 | 58.52 → 52.80 | 41.64 → 41.55 |
| 4K Emboss kernel | 4.659 → 4.246 | 4.797 → 4.424 | 149.77 → 149.69 | 118.13 → 118.05 |

An 11-pair follow-up at 200 iterations per process measured changes within
0.02% for the 256×256 and 1080p in-place mosaic kernels. The separate
32,000-point pen benchmark still spent about 0.315 ms per render, with its
p95 moving from 0.539 to 0.516 ms. The warm pinned-reference benchmark
dispatched zero filters while scaling before and after the changes. Final
results and raw samples are
`build/filter-rounds/final/summary.csv` and `build/filter-rounds/final/samples.csv`.

### Verification

Eighteen focused canvas checks passed in the macOS arm64 performance build.
They cover input, painting, retained and sparse damage, export, restoration,
Smart Erase quality, SIMD equality, worker safety, and Spotlight. All nine
Snow Shot integration checks passed in the macOS arm64 debug build, including
pinned filter reference and scaling, selection effect editing and preview,
Auto Filter, selection export, and the export service.

The auxiliary Magnifier render suite failed its gradient opacity assertion.
The identical assertion failed after recompiling the original canvas source
with the same Release options and linking the same test fixture. Logs are
`build/filter-rounds/test-final.log`, `build/filter-rounds/test-app.log`, and
`build/filter-rounds/test-original-magnifier.log`.

## Remaining costs

- Textured Smart Erase spends about 141 of 202 ms in patch search for the
  medium fixture. Its long pen case still peaks at about 163 MiB of process
  RSS. The flat 4K text fixture usually takes the separate surface-fill path.
- Export still rasterizes and presents the resulting image. Multiple
  or clipped source layers, nonuniform projections, and prepared backdrops
  use the general path. Large source and scratch surfaces account for
  most remaining peak memory.
- Mixed filter passes still build distinct coverage and sample the immutable
  input for each effect group. Once the kernels are fast, scene replay,
  geometry rasterization, and presentation become a larger share of the
  frame.
- 4K Emboss still incurs a full-image source snapshot when the input and
  destination alias. The benchmark retains the input and output rasters while
  taking its final memory snapshot.
- An unchanged pinned reference presents by resampling its retained image.
  Warm zoom still pays for full-window sampling, especially on Retina
  displays or large pins.
