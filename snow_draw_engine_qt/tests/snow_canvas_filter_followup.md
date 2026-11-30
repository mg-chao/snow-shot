# Snow Shot canvas filter performance follow-up

The starting point is `9d46a9b2f`, which already contains the changes from the
[first filter study](snow_canvas_filter_optimization.md). All measurements in
this follow-up use the repository's `snow-shot-macos-arm64-performance` preset
with Apple M4, 16 GiB of RAM, macOS 27.2.1, Xcode 27.2, Apple Clang 21.0.0,
shared Qt 6.12.0, and Qt's offscreen raster backend. Times cover rendering
through the specified entry point. The host window compositor and image
encoding are outside the benchmark timing.

## Filter paths

The overlay toolbar, pinned-image editor, and Image Editing canvas all set
tools and styles on `SnowCanvasWidget` and its runtime. Rectangle and pen
styles have independent defaults. The selected-element style controller sends
preview and commit actions. The widget maps pointer and tablet input to the
viewport's command ABI. The Rust editor converts it to canvas coordinates and
publishes rectangle drag geometry or incremental pen points. Release commits a
document edit. Auto Filter asynchronously detects regions in the original
source, checks the source generation, then gives Rust those regions. Its pen
and eraser gestures add or remove region-backed Rectangle Filters with their
own normalized source-pass order. [Toolbar](../../snow_shot/src/presentation/tools/screenshottoolpalette.cpp),
[styles](../../snow_shot/src/presentation/core/screenshotcanvastoolstyles.cpp),
[widget](../src/widget/snow_canvas_widget.cpp),
[viewport commands](../src/core/snow_canvas_commands.cpp),
[rectangle workflow](../crates/snow-draw-engine-editor/src/creation_workflow.rs),
[pen workflow](../crates/snow-draw-engine-editor/src/pen_filter_workflow.rs),
[auto detection](../../snow_shot/src/presentation/tools/screenshotautofiltercontroller.cpp),
[auto filter gestures](../crates/snow-draw-engine-editor/src/auto_filter_workflow.rs).

Scene conversion publishes ordered draw and preview items, source-pass runs,
damage rectangles, and pen geometry replacement or append patches. The Qt
display cache consumes them through the C ABI. Paint coalescing and damage
propagation select affected tiles and inflate sampling coverage by each
effect's halo. Each source pass reads the agreed lower-z backdrop. Compatible
items in one pass can share filter dispatch, with raster coverage from
rectangles or cached pen masks. The widget draws editing outlines after scene
content. [Scene conversion](../crates/snow-draw-engine-scene/src/item_conversions.rs),
[patch builder](../crates/snow-draw-engine-scene/src/lib.rs),
[ABI](../crates/snow-draw-engine-c/src/abi/patch.rs),
[display cache](../src/rendering/snow_canvas_display_cache.cpp),
[scene renderer](../src/rendering/snow_canvas_renderer.cpp),
[pen mask atlas](../src/rendering/snow_canvas_pen_mask_atlas.cpp).

| Filter | Scene behavior |
| --- | --- |
| Mosaic | Samples canvas-origin-aligned physical blocks and fills or blends their covered pixels. |
| Gaussian Blur | Resolves a radius and reduction factor from scale and strength, applies separable boxes, and reconstructs the covered pixels with bilinear interpolation. |
| Grayscale | Computes fixed-point premultiplied luminance and blends by coverage. |
| Inversion | Subtracts each premultiplied color channel from alpha and blends by coverage. |
| Emboss | Uses diagonal samples around each target pixel and preserves its alpha. |
| Smart Erase | Uses rectangle or pen geometry to request asynchronous reconstruction from pristine donors. The live scene can render active, pending, or finished states. Later filters can sample the finished patch. Export captures or prepares the applicable result. |
| Brightness | Moves the premultiplied channels toward black or white using fixed-point strength. The midpoint is identity. |
| Restore Background | Rectangle and Brush Eraser replace or blend pixels from the pristine backdrop at their document position, including transparent pixels. Later filters can sample the restored pixels. |

[Filter ABI](../crates/snow-draw-engine-c/include/snow_draw_engine.h),
[ordinary kernels](../src/rendering/snow_canvas_filter_render.cpp),
[Smart Erase jobs](../src/rendering/snow_canvas_smart_erase.cpp),
[Smart Erase reconstruction](../src/rendering/snow_canvas_smart_erase_algorithm.cpp),
[pristine restoration](../src/rendering/snow_canvas_background_restore.cpp).
Spotlight contributes a backdrop, Magnifier is a separate sampling item, and
OCR blur and frosted-glass selection effects are host effects. Their shared
kernel behavior is covered by the targeted renderer tests where applicable.
[Spotlight](../src/rendering/snow_canvas_spotlight_renderer.cpp),
[Magnifier](../src/rendering/snow_canvas_magnifier_renderer.cpp),
[region filter API](../src/rendering/snow_canvas_region_filter.cpp).

Materialized pinned images and Image Editing supply a reference canvas rect
and source pixel density. `SnowCanvasReferenceScene` keeps the scene on that
fixed grid, recompositing damage when the document or backdrop changes.
Presentation uses exact source pixels at 1:1 device scale, and linear sampling
during zoom. The regular viewport remains available when a pin lacks a fixed
reference. [Pinned host renderer](../../snow_shot/src/presentation/overlay/screenshotcanvasrenderer.cpp),
[Image Editing renderer](../../snow_shot/src/presentation/imageediting/imageeditingcanvas.cpp),
[reference scene](../src/rendering/snow_canvas_reference_scene.cpp).

Selection export supplies selection and coverage coordinates, including sparse
tiles with halos across gaps. Pinned export takes the session, appearance,
source transforms, and Smart Erase state. The export runtime restores the
document, resolves an output projection and backdrop, and uses the same scene
compositor. Snow Shot adds document and result decorations and publishes the
requested image or clipboard encoding. [Selection export](../../snow_shot/src/presentation/services/screenshotexportservice.cpp),
[pinned export](../../snow_shot/src/presentation/services/screenshotexportpinnedsource.cpp),
[export raster](../src/rendering/snow_canvas_export.cpp).

## Measurement method

Each round compares one candidate to the last accepted build for that
benchmark. Each process uses the same input, warmup and measured iteration
count, and captures p50, p95, peak RSS, and retained RSS and physical
footprint with output and applicable caches still alive. Runs use adjacent
before/after pairs and reverse the order every other pair. Summary columns are
medians across processes. Speedup percentages use the median relative
change across pairs. Raw samples are in
`build/filter-followup`. The filter suite reports coverage, copies, scene and
kernel work, and the retained bytes reported by the renderer. RSS includes Qt,
fixtures, and the test harness, so compare it within one scenario. The Smart
Erase suite captures patch-stage time and memory as well as composed output.

Filter comparisons check the complete premultiplied image hash and the saved
PNG for each variant and scenario. Alternating drag and zoom scenes also check
both frame states independently. Smart Erase comparisons check the patch hash
and the full composed `-result.png`. This follow-up accepts only pixel-exact
changes in the measured fixtures.

Build and archive the paired executables using the same preset on each
revision. The commands below run from the repository root with the macOS build
prerequisites installed. The baseline checkout needs its own configured
build. Use the comparison scripts from this follow-up with both binaries.

```sh
preset=snow-shot-macos-arm64-performance
output="$PWD/build/filter-followup"
baseline_tree="$output/baseline-src"
mkdir -p "$output/bin"
git worktree add --detach "$baseline_tree" 9d46a9b2f
build_benchmarks() (
  set -e
  cd "$1"
  git submodule update --init --recursive
  scripts/bootstrap-macos.sh "$preset"
  cmake --build --preset "build-$preset" --target \
    snow-canvas-filter-benchmark snow-canvas-smart-erase-benchmark
  cp "build/$preset/snow_draw_engine_qt/snow-canvas-filter-benchmark" "$output/bin/filter-$2"
  cp "build/$preset/snow_draw_engine_qt/snow-canvas-smart-erase-benchmark" "$output/bin/smart-$2"
)
build_benchmarks "$baseline_tree" baseline
build_benchmarks "$PWD" final
python3 snow_draw_engine_qt/scripts/compare_filter_rounds.py \
  build/filter-followup/bin/filter-baseline --candidate build/filter-followup/bin/filter-final \
  --output build/filter-followup/final-filter --warmup 8 --iterations 45 \
  --repetitions 5 --images
python3 snow_draw_engine_qt/scripts/compare_smart_erase_rounds.py \
  build/filter-followup/bin/smart-baseline --candidate build/filter-followup/bin/smart-final \
  --output build/filter-followup/final-smart --warmup 2 --iterations 3 --repetitions 5 \
  texture 4k-text 8k-text large-region long-pen nonrepeating-texture nonrepeat-medium \
  nonrepeat-large nonrepeat-long-pen diagonal-pen source-edge fractional-scale double-scale
```

Each numbered round directory includes the candidate's cumulative patch against
`9d46a9b2f`, the raw samples, the saved PNGs and the targeted test log. The
comparison log names all cases and the number of faster process pairs.
The two fixtures added during the follow-up use the same benchmark sources on
both sides and have a separate comparison against the round-17 starting build.


## Rounds

| Round | Bottleneck and experiment | p50 ms before → after | Peak / retained RSS MiB before → after | Decision and validation |
| --- | --- | --- | --- | --- |
| 1 | Smart Erase spent 142 ms in search on the medium texture. Let the compiler specialize the common 7×7 interior scoring loop. | Medium texture 201.404 → 215.413 | 80.66 / 50.00 → 80.52 / 49.83 | Rejected. All three textured cases slowed down in every pair. Four patch and PNG checks and two Smart Erase suites passed. Keeping the compact rejection loop mattered more than removing loop overhead. |
| 2 | Reused Smart Erase's distance raster for patch costs once only the donor labels are needed. | Diagonal pen 46.947 → 46.750 | 93.28 / 46.09 → 90.84 / 45.50 | Kept for memory. Medium texture peak also fell by 1.54 MiB. Textured timings moved by less than 1% on paired medians. Four patch and PNG comparisons and both Smart Erase suites passed. |
| 3 | Skipped the per-donor penalty calculation when the donor usage count was zero. | Textured long pen 180.012 → 184.230 | 162.89 / 83.66 → 162.69 / 83.66 | Rejected. No textured fixture consistently improved, and memory stayed flat. Four patch and PNG comparisons and both Smart Erase suites passed. Avoiding these calls alone did not reduce search time. |
| 4 | The 4K Emboss kernel copied the source while detaching its destination. Allocated new output and wrote it directly. | 4K Emboss 4.153 → 2.770 | 149.67 / 118.03 → 173.16 / 118.06 | Rejected. The time gain repeated in every pair, but peak increased by 23.49 MiB and scene timings stayed flat. Nine image comparisons and three filter suites passed. The next round limits the preserved input to rows. |
| 5 | Preserved the neighboring rows needed by one-pixel Emboss and used independent 64-row bands for parallel work. | 4K Emboss 4.184 → 1.608 | 149.67 / 118.03 → 120.05 / 118.08 | Kept. The ownership test caught the first version preserving a borrowed workspace view. The corrected version keeps the detached path there. Its five image comparisons and three suites passed. The 1080p kernel gained 64%, with retained RSS up 0.50 MiB. |
| 6 | Four pen append cases spent time rebuilding single-filter tile coverage already held by the atlas. Used cached alpha and clipped spans directly. | Pen inversion 0.056 → 0.030 | 87.69 / 87.69 → 87.66 / 87.66 | Kept. The four applicable pen effects were 18–46% faster in all pairs. Scaled export gained 2.1%, with flat memory. Nine image comparisons and five pen, reference and export suites passed. Gaussian still needed assembled coverage. |
| 7 | Gaussian still blended and rescanned alpha for a single pen. Copied the cached coverage runs into its cleared mask and emitted damage spans in the same pass. | Pen Gaussian 0.090 → 0.069 | 89.30 / 89.30 → 89.28 / 89.28 | Kept. All five pairs improved. The grayscale append control varied by about 1 μs. All eight image comparisons and five targeted suites passed. |
| 8 | Restarting the painter after the last pixel filter added setup to small damage paints. Reopened it only when a later scene item needed painting. | Dirty mosaic 7.3 → 6.6 μs | 39.81 / 39.81 → 39.83 / 39.83 | Kept. Dirty mosaic gained 9.3% on paired medians, and small live drag and restoration paints gained about 1%. Pinned drag varied in the other direction by about 3 μs. Eight image comparisons and nine suites passed. |
| 9 | A copied or cached backdrop still opened a painter before the first filter. Deferred that setup until a draw needed it and scoped the background timing to background replay. | Dirty Gaussian 14.8 → 13.8 μs | 40.16 / 40.16 → 40.09 / 40.09 | Kept. Dirty Gaussian improved 6.7% and sparse Gaussian 7.3% on paired medians. The warm-source and live eraser fixtures improved about 1%. Eight image comparisons and nine suites passed. |
| 10 | Export wrote transparent pixels into newly mapped output and backdrop buffers. Used the existing zeroed allocator so pages can be initialized on first use. | Export Gaussian 0.487 → 0.407 | 40.58 / 38.08 → 40.58 / 38.05 | Kept. The ordinary 1:1 exports gained 10–16% and scaled mixed export gained 6.9%. Nine image comparisons and four targeted suites passed. RSS was stable. |
| 11 | Full export blended the complete composited scene over its transparent destination. Wrote those pixels with Source composition. | Scaled mixed export 3.086 → 2.995 | 52.98 / 41.73 → 52.92 / 41.67 | Kept. Scaled export gained 3.3% and Gaussian export 6.2%, both in every pair. Memory was stable. Ten image comparisons and five suites passed. |
| 12 | Pinned rebuilds allocated scratch on each pass. Tried borrowing the widget's persistent workspace. | Pinned Gaussian 0.614 → 0.466 | 40.55 / 38.05 → 40.45 / 40.45 | Rejected. Seven rebuild cases improved 10–24%, but each pin could retain extra full-frame scratch. Retained RSS rose 14.31 MiB in the large pinned drag case for a 1.3% time change. Eleven image comparisons and four suites passed. |
| 13 | Skipped transparent clears on newly mapped scratch without keeping it after a pinned rebuild. Limited the change after full export's peak rose by 3.33 MiB. | Pinned inversion 0.685 → 0.650 | 40.83 / 38.33 → 40.75 / 38.25 | Kept the limited version. Pinned Inversion and Brightness improved in every confirmation pair, with steady memory. Export peak returned to its previous range. The initial and confirmation image comparisons and all targeted suites passed. |
| 14 | Smart Erase voting used about 26 ms in medium texture. Clamped the vote bounds once per target, cached the guide and tolerance, and used row pointers. | Medium texture 202.970 → 195.056 | 79.19 / 49.69 → 79.23 / 49.70 | Kept. The three textured cases improved 3.8–6.4% in every pair, with steady memory. Four patch and PNG comparisons and both Smart Erase suites passed. |
| 15 | Released the preceding pyramid level's image and matches after their last reads. | Medium texture 194.671 → 198.818 | 79.19 / 49.66 → 79.27 / 49.73 | Rejected. Diagonal pen saved 2.74 MiB of peak RSS, but medium texture slowed in every pair and the largest long-pen case stayed flat in memory. Three patch and PNG comparisons and both suites passed. |
| 16 | Reused the antialiased input mask as the binary hole map by thresholding it in place and passing OpenCV a view. | 8K long pen 42.872 → 40.800 | 270.30 / 167.17 → 270.41 / 167.27 | Kept. 8K long pen and 4K text improved 4.7–5.0% in every pair. Diagonal pen retained 0.88 MiB less. The faster 4K text case peaked and retained 1.31 MiB more. Four patch and PNG comparisons and both suites passed. |
| 17 | A full-resolution Gaussian scene measured 4.7 ms. Its reconstruction still expanded rows for bilinear filtering when the weight was zero. Composited directly from source rows where the sampled region contains the target. | Low Gaussian scene 4.730 → 4.247 | 63.97 / 63.97 → 63.53 / 63.53 | Kept. The low-strength case gained 10.6% in every pair and mixed strengths gained 4.3% on paired medians. Five image comparisons and five targeted suites passed. A dedicated fixture isolates the no-reduction scene path. |
| 18 | Repeated dirty Mosaic paints reran Qt's one-pixel opacity probe. Cached the last rasterized opacity per thread. | Dirty mosaic 6.7 → 5.4 μs | 39.84 / 39.84 → 39.80 / 39.80 | Kept. The dirty workload gained 19.6% in every pair across 100 measured frames per process. Larger paints changed little. Eight image comparisons and four suites passed. |
| 19 | The Mosaic kernel filled the same set of samples for every row in a block band. Each worker now fills its first row and copies it within the band. | Single-thread 1080p Mosaic 0.774 → 0.213 | 46.88 / 46.88 → 46.89 / 46.89 | Kept. All four kernel cases improved, including a 50% gain at 1080p with default execution. Scene and export controls stayed steady. Seven image comparisons and four suites passed. |
| 20 | Layered uniform-scale exports still drew a prepared backdrop before replaying it. Extended direct backdrop replay to clipped and multiple sources at exact output size. | Layered scaled export 3.509 → 3.111 | 62.48 / 42.34 → 53.55 / 42.30 | Kept. All five layered pairs were faster and peak RSS fell by 8.93 MiB. Five PNG comparisons and four suites passed, including prepared-raster equality for multiple translucent layers with fractional clip edges and mixed DPR. |
| 21 | Grouped alpha-mask paints used an antialiased path even for device-aligned rectangles. Used the raster rectangle operation for aligned members. | Grouped Gaussian 1.840 → 1.792 | 42.45 / 42.45 → 42.41 / 42.41 | Rejected during review. Grouped Gaussian and warm-source paints improved 2.4–2.6%, but an offscreen test at DPR 1.25 found that full and partial repaints can produce different mask coverage. |
| 22 | For a pen-only Gaussian mask, skipped opening the painter used by rectangle coverage. | Pen Gaussian append 0.068 → 0.067 | 89.27 / 89.27 → 89.20 / 89.20 | Rejected. The affected path gained 0.49% in only three pairs, and unrelated exports moved more than the target. Nine image comparisons and five suites passed. The remaining cost lies beyond painter setup. |
| 23 | A pinned rebuild applied SourceOver while copying the finished scene to its transparent reference raster. Used Source composition for transparent damage pixels. | Pinned Gaussian 0.594 → 0.439 | 40.45 / 37.95 → 40.52 / 38.02 | Kept. Six ordinary pinned rebuilds improved 17–26%, large pinned drag gained 3.1%, and memory stayed flat. Warm zoom and restoration were controls. Eleven image comparisons and five suites passed. |
| 24 | Smart Erase search repeatedly read and wrote a target's best cost and donor location. Held them locally during search and published them once per target. | Medium texture 194.670 → 192.651 | 79.16 / 49.66 → 79.12 / 49.62 | Rejected. Medium texture improved in three pairs and the largest texture slowed by 0.26% in confirmation. Memory was effectively flat. Eight patch and PNG comparisons and both suites passed. Search still dominates textured reconstruction. |

Sixteen rounds were retained. The saved before/after PNGs match across all
187 comparisons made during the rounds, including rejected candidates and
confirmation runs. The alternating workflow hashes also match across builds.

## Benchmark snapshot before review

The base and archived candidate executables were run in five interleaved process
pairs. The renderer results in this section were recorded with the round-21
rectangle shortcut enabled.
The render suite uses eight warmup and 45 timed frames per process. The Smart
Erase suite uses two warmups and three timed reconstructions per process.
The baseline matrix has 94 renderer and kernel cases and 13 Smart Erase
fixtures. The two added fixtures use the round-17 instrumented baseline.

Across 93 timed cases from the starting matrix, the geometric mean speedup
was 1.15×. The sub-microsecond identity Brightness case was excluded from the
aggregate. Forty-four cases were faster in every pair. All 94 original
rendering cases and both added cases matched their baseline hashes and PNGs.

| Rendering case | p50 ms before → after | p95 ms before → after | Peak RSS MiB before → after | Retained RSS MiB before → after |
| --- | --- | --- | --- | --- |
| 4K Emboss kernel | 4.126 → 1.618 | 4.300 → 1.799 | 149.67 → 120.03 | 118.03 → 118.06 |
| 1080p Mosaic kernel | 0.249 → 0.128 | 0.260 → 0.141 | 47.06 → 47.08 | 47.06 → 47.08 |
| 4K DPR 2 Pen Inversion append | 0.056 → 0.030 | 0.062 → 0.031 | 87.67 → 87.67 | 87.67 → 87.67 |
| 4K DPR 2 Pen Gaussian append | 0.089 → 0.068 | 0.092 → 0.077 | 89.23 → 89.25 | 89.23 → 89.25 |
| Mixed-strength Gaussian scene | 3.147 → 3.059 | 3.302 → 3.199 | 48.97 → 48.97 | 48.97 → 48.97 |
| Warm filter-source cache | 1.993 → 1.944 | 2.039 → 1.994 | 46.05 → 46.05 | 46.05 → 46.05 |
| Live Gaussian drag | 0.162 → 0.159 | 0.173 → 0.171 | 36.44 → 36.52 | 36.44 → 36.52 |
| Pinned Gaussian rebuild | 0.618 → 0.435 | 0.668 → 0.512 | 40.42 → 40.48 | 37.92 → 37.98 |
| Pinned Inversion rebuild | 0.682 → 0.488 | 0.792 → 0.624 | 40.61 → 40.75 | 38.11 → 38.25 |
| Warm pinned zoom | 0.298 → 0.287 | 0.499 → 0.496 | 44.58 → 44.59 | 43.95 → 43.95 |
| Gaussian export | 0.489 → 0.382 | 0.532 → 0.432 | 40.39 → 40.58 | 37.89 → 38.08 |
| Scaled mixed export | 3.388 → 2.936 | 3.574 → 3.089 | 52.77 → 52.86 | 41.52 → 41.61 |
| Full-resolution low Gaussian scene, added fixture | 4.724 → 4.239 | 4.998 → 4.493 | 63.89 → 63.61 | 63.89 → 63.61 |
| Layered scaled export, added fixture | 3.426 → 3.077 | 3.624 → 3.258 | 62.56 → 53.52 | 42.34 → 42.27 |

Smart Erase reconstruction improved 1.04× on the geometric mean. Nine of its
13 cases were faster in every pair. All patch hashes and composed PNGs matched.

| Smart Erase case | p50 ms before → after | p95 ms before → after | Peak RSS MiB before → after | Retained RSS MiB before → after |
| --- | --- | --- | --- | --- |
| Large nonrepeating texture | 714.578 → 675.318 | 723.684 → 697.991 | 134.14 → 131.22 | 58.91 → 58.81 |
| Medium nonrepeating texture | 203.561 → 194.376 | 204.709 → 195.293 | 80.61 → 79.17 | 49.97 → 49.67 |
| Textured long pen | 180.519 → 172.678 | 181.346 → 174.425 | 162.80 → 163.25 | 83.67 → 84.05 |
| Diagonal pen | 47.263 → 45.572 | 47.684 → 45.972 | 93.34 → 89.91 | 46.14 → 44.75 |
| 4K text | 2.309 → 2.239 | 2.411 → 2.284 | 63.48 → 64.66 | 57.58 → 58.75 |

The retained changes reduce whole-raster copies in Emboss, reuse mosaic rows
and pen-mask coverage, and shorten full-resolution Gaussian reconstruction.
Live and fixed-grid rendering open painters only where needed. Pinned rebuilds
and full exports can copy complete pixels over transparency. Export also
replays more eligible source layers directly, and Smart Erase reuses buffers
and reduces neighborhood work during voting.

Archived sample CSVs and PNGs are in `build/filter-followup/final-filter`,
`build/filter-followup/final-added`, and `build/filter-followup/final-smart`.
The 19 targeted canvas tests passed in the Release performance build. They
cover filter input and style, alpha, SIMD, worker and cache safety, retained
and sparse rendering, the pinned reference, restoration, Smart Erase quality,
Spotlight, and export.
All 12 targeted Snow Shot integration tests also passed in the arm64 debug
build. They cover the export service and selection workflow, effect selection
and preview, Auto Filter, pinned image scaling, and pinned alpha at DPR 1,
1.25, and 2.

## Review verification

After restoring path rasterization, grouped Gaussian, grouped Mosaic, and
retained-source rendering matched the original baseline hashes and PNGs across
five process pairs. The median relative timing change across pairs stayed within
0.3% of baseline. The DPR 1.25 regression test checks that a partial repaint preserves
the pixels from a full paint. Smart Erase's texture fixture also matched the
baseline patch hash and full composed PNG using the updated comparator.

## Remaining bottlenecks

- Textured Smart Erase spends about 518 ms of its 675 ms large-texture median
  searching donor patches. Large inputs still drive its process high-water
  mark. The voting and buffer changes preserve donor selection.
- The full Emboss kernel benefits from preserving adjacent rows. Scene masks
  and larger radii still use immutable source snapshots, so interactive
  Emboss can remain dominated by sampling and full-surface presentation.
- Warm pinned zoom reuses the fixed-grid image with zero filter dispatches.
  Qt still resamples that image at the target zoom and DPR.
- Overlapping and rotated masks still need path rasterization and separate
  coverage for distinct effects. Mixed-strength scenes also replay and sample
  separate effect passes. Export with nonuniform projections, prepared
  backgrounds, or Smart Erase and restoration still takes the general path.
